// =============================================================================
// thermal.cpp  -  AM2320 driver + ThermalTask: heat zone (core 0).
//
// Period  : 2 s (the AM2320 must not be read faster).
// Does    : reads temperature over I2C (holding g_i2cMutex, the bus is shared
//           with the LCD), keeps the last HEAT_SLOPE_SAMPLES readings and fits a
//           least-squares line -> rate of rise in C/min.
// Trips   : temperature >= HEAT_ABS_C, or rate >= the rate limit. The limit is
//           tighter while armed (g_armed, written by AlarmFSM on core 1).
//           The heat zone is a 24-hour zone: AlarmFSM alarms on it in any state.
// Sends   : ZONE_HEAT TRIP / CLEAR / FAULT on zoneEventQ.
// =============================================================================
#include "shared.h"
#include <Wire.h>

static constexpr uint8_t AM2320_ADDR = 0x5C;

// Modbus CRC16 used by the AM2320
static uint16_t crc16(const uint8_t *b, int len) {
  uint16_t crc = 0xFFFF;
  while (len--) {
    crc ^= *b++;
    for (int i = 0; i < 8; i++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

// Raw AM2320 read. Caller must hold g_i2cMutex. Returns false on any error.
static bool am2320Read(float &tempC, float &hum) {
  // 1) wake-up: the sensor sleeps and NACKs this; that is expected
  Wire.beginTransmission(AM2320_ADDR);
  Wire.endTransmission();
  vTaskDelay(pdMS_TO_TICKS(2));
  // 2) "read 4 registers starting at 0x00"
  Wire.beginTransmission(AM2320_ADDR);
  Wire.write(0x03);
  Wire.write(0x00);
  Wire.write(0x04);
  if (Wire.endTransmission() != 0) return false;
  vTaskDelay(pdMS_TO_TICKS(2));
  // 3) response: func, len, humH, humL, tH, tL, crcL, crcH
  uint8_t buf[8];
  if (Wire.requestFrom(AM2320_ADDR, (uint8_t)8) != 8) return false;
  for (int i = 0; i < 8; i++) buf[i] = Wire.read();
  if (buf[0] != 0x03 || buf[1] != 0x04) return false;
  if (crc16(buf, 6) != (uint16_t)(buf[6] | (buf[7] << 8))) return false;
  hum = ((buf[2] << 8) | buf[3]) / 10.0f;
  int16_t t = ((buf[4] & 0x7F) << 8) | buf[5];
  if (buf[4] & 0x80) t = -t;
  tempC = t / 10.0f;
  return true;
}

void thermalInit() {
  // Wire.begin() is done once in setup() (shared with the LCD)
}

void thermalTask(void *) {
  float hist[HEAT_SLOPE_SAMPLES];
  int   count = 0, head = 0;
  bool  tripped = false;
  int   errors = 0;
  bool  faulted = false;
  TickType_t last = xTaskGetTickCount();

  for (;;) {
    xTaskDelayUntil(&last, pdMS_TO_TICKS(THERMAL_PERIOD_MS));

    float t = NAN, h = NAN;
    bool ok = false;
    if (xSemaphoreTake(g_i2cMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      ok = am2320Read(t, h);
      xSemaphoreGive(g_i2cMutex);
    }
    if (!ok) {
      if (++errors == 3 && !faulted) {
        faulted = true;
        ZoneEvent e = { ZONE_HEAT, ZEVT_FAULT, 0, millis() };
        queueSendCounted(zoneEventQ, &e, QI_ZONE);
      }
      continue;
    }
    errors = 0;
    if (faulted) {
      faulted = false;
      ZoneEvent e = { ZONE_HEAT, ZEVT_CLEAR, (int16_t)(t * 10), millis() };
      queueSendCounted(zoneEventQ, &e, QI_ZONE);
    }

    // ring buffer of the last HEAT_SLOPE_SAMPLES readings
    hist[head] = t;
    head = (head + 1) % HEAT_SLOPE_SAMPLES;
    if (count < HEAT_SLOPE_SAMPLES) count++;

    // least-squares slope over the buffer (x = sample index, oldest first)
    float rate = 0;
    if (count >= 4) {
      float sx = 0, sy = 0, sxx = 0, sxy = 0;
      int start = (head - count + HEAT_SLOPE_SAMPLES) % HEAT_SLOPE_SAMPLES;
      for (int i = 0; i < count; i++) {
        float y = hist[(start + i) % HEAT_SLOPE_SAMPLES];
        sx += i; sy += y; sxx += (float)i * i; sxy += i * y;
      }
      float denom = count * sxx - sx * sx;
      float perSample = denom != 0 ? (count * sxy - sx * sy) / denom : 0;
      rate = perSample * (60000.0f / THERMAL_PERIOD_MS);   // C per minute
    }
    g_tempC = t;
    g_tempRate = rate;

    float rateLimit = g_armed ? HEAT_RATE_ARMED : HEAT_RATE_DISARMED;
    bool hot = (t >= HEAT_ABS_C) || (rate >= rateLimit);
    bool cool = (t < HEAT_ABS_C - 2.0f) && (rate < rateLimit * 0.5f);   // hysteresis

    if (!tripped && hot) {
      tripped = true;
      ZoneEvent e = { ZONE_HEAT, ZEVT_TRIP, (int16_t)(t * 10), millis() };
      queueSendCounted(zoneEventQ, &e, QI_ZONE);
    } else if (tripped && cool) {
      tripped = false;
      ZoneEvent e = { ZONE_HEAT, ZEVT_CLEAR, (int16_t)(t * 10), millis() };
      queueSendCounted(zoneEventQ, &e, QI_ZONE);
    }
  }
}
