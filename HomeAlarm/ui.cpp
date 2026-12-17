// =============================================================================
// ui.cpp  -  UiTask: LCD, serial event log and serial measurement commands
//            (core 1).
//
// Trigger : logQ (event-driven) plus a 5 Hz refresh tick.
// LCD     : line 1 = state (+ countdown / temperature)
//           line 2 = latest log message
//           Only rewritten when the text changes; holds g_i2cMutex while
//           writing because the AM2320 (ThermalTask, core 0) shares the bus.
// Serial  : every log message is echoed with a timestamp.
//           Commands (type in Serial Monitor, 115200 baud):
//             s  vTaskGetRunTimeStats()  - CPU time per task
//             l  vTaskList()             - state, priority, stack, core
//             t  timing of the 128 Hz and 50 Hz tasks (min/avg/max), resets window
//             q  queue fill levels and drop counters
//             b  toggle live sensor readout (beam hit %, interference %, temperature)
//             h  help
// =============================================================================
#include "shared.h"
#include "stats.h"
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

static LiquidCrystal_I2C *s_lcd = nullptr;
static char s_shown[2][LCD_COLS + 1] = { "", "" };
static char s_lastLog[LCD_COLS + 1] = "";
static bool s_beamStream = false;

static void printHelp() {
  Serial.println(F("Commands: s=run-time stats  l=task list  t=task timing  q=queues  b=sensor stream  h=help"));
}

static bool i2cProbe(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static void lcdInit() {
  xSemaphoreTake(g_i2cMutex, portMAX_DELAY);
  uint8_t addr = 0;
  if (i2cProbe(LCD_I2C_ADDR)) addr = LCD_I2C_ADDR;
  else if (i2cProbe(0x27))    addr = 0x27;
  else if (i2cProbe(0x3F))    addr = 0x3F;
  if (addr) {
    s_lcd = new LiquidCrystal_I2C(addr, LCD_COLS, LCD_ROWS);
    s_lcd->init();
    s_lcd->backlight();
    s_lcd->clear();
  }
  xSemaphoreGive(g_i2cMutex);
  if (addr) Serial.printf("LCD at 0x%02X\n", addr);
  else      Serial.println("LCD NOT FOUND (checked 0x27, 0x3F)");
}

static void lcdWriteLine(int row, const char *text) {
  char padded[LCD_COLS + 1];
  snprintf(padded, sizeof(padded), "%-*.*s", LCD_COLS, LCD_COLS, text);
  if (strcmp(padded, s_shown[row]) == 0) return;      // unchanged: skip the I2C traffic
  if (!s_lcd) return;
  if (xSemaphoreTake(g_i2cMutex, pdMS_TO_TICKS(20)) != pdTRUE) return;   // try next refresh
  s_lcd->setCursor(0, row);
  s_lcd->print(padded);
  xSemaphoreGive(g_i2cMutex);
  strcpy(s_shown[row], padded);
}

// The HD44780 is driven in 4-bit mode (two nibbles per byte). One glitched
// nibble on the bus leaves it out of step, and from then on every character is
// garbage. Re-initialising every LCD_RESYNC_MS puts it back in step and
// rewrites both lines; it costs a few ms and a barely visible flicker.
#define LCD_RESYNC_MS 10000
static void lcdResync() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (!s_lcd || now - last < LCD_RESYNC_MS) return;
  if (xSemaphoreTake(g_i2cMutex, pdMS_TO_TICKS(20)) != pdTRUE) return;
  last = now;
  s_lcd->init();
  s_lcd->backlight();
  xSemaphoreGive(g_i2cMutex);
  s_shown[0][0] = s_shown[1][0] = '\0';   // force both lines to be rewritten
}

static void refreshLcd() {
  lcdResync();
  AlarmSnapshot s;
  if (xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(5)) != pdTRUE) return;
  s = g_snapshot;
  xSemaphoreGive(g_stateMutex);

  char line[32];
  float t = g_tempC;

  switch (s.state) {
    case ST_DISARMED:
      if (isnan(t)) snprintf(line, sizeof(line), "DISARMED");
      else          snprintf(line, sizeof(line), "DISARMED  %4.1fC", t);
      break;
    case ST_EXIT_DELAY:
      snprintf(line, sizeof(line), "ARMING  %2ds", s.countdown);
      break;
    case ST_ARMED:
      if (isnan(t)) snprintf(line, sizeof(line), "ARMED");
      else          snprintf(line, sizeof(line), "ARMED     %4.1fC", t);
      break;
    case ST_ENTRY_DELAY:
      snprintf(line, sizeof(line), "ENTRY%2d TAP CARD", s.countdown);
      break;
    case ST_ALARM:
      snprintf(line, sizeof(line), "ALARM! %s", s.alarmZone < ZONE_COUNT ? ZONE_NAMES[s.alarmZone] : "BAD PIN");
      break;
    default:
      snprintf(line, sizeof(line), "?");
  }
  lcdWriteLine(0, line);
  lcdWriteLine(1, s_lastLog);
}

static void cmdRunTimeStats() {
#if (configGENERATE_RUN_TIME_STATS == 1) && (configUSE_STATS_FORMATTING_FUNCTIONS > 0)
  static char buf[2048];
  vTaskGetRunTimeStats(buf);
  Serial.println(F("Task            Abs time (us)   % time"));
  Serial.print(buf);
#else
  Serial.println(F("vTaskGetRunTimeStats not enabled in this core; use 't'"));
#endif
}

static void cmdTaskList() {
#if (configUSE_TRACE_FACILITY == 1) && (configUSE_STATS_FORMATTING_FUNCTIONS > 0)
  static char buf[2048];
  vTaskList(buf);
  Serial.println(F("Task            State Prio Stack# Num Core   (State: X run, B blocked, R ready, S suspended)"));
  Serial.print(buf);
#else
  Serial.println(F("vTaskList not enabled in this core"));
#endif
}

static void cmdQueues() {
  struct { const char *name; QueueHandle_t q; QueueIdx i; } qs[] = {
    { "zoneEventQ", zoneEventQ, QI_ZONE }, { "authQ", authQ, QI_AUTH }, { "logQ", logQ, QI_LOG },
    { "notifyQ", notifyQ, QI_NOTIFY },
  };
  for (auto &e : qs)
    Serial.printf("%-11s waiting %2u  free %2u  drops %lu\n", e.name, (unsigned)uxQueueMessagesWaiting(e.q),
                  (unsigned)uxQueueSpacesAvailable(e.q), (unsigned long)g_queueDrops[e.i]);
  Serial.printf("beam ring overflows %lu\n", (unsigned long)beamRingOverflows());
}

static void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    switch (c) {
      case 's': cmdRunTimeStats(); break;
      case 'l': cmdTaskList(); break;
      case 't':
        timingReport(g_timingBeam, Serial);
        timingReport(g_timingFsm, Serial);
        latencyReport(g_bleLatency, "BLE queue->notify", Serial);
        break;
      case 'q': cmdQueues(); break;
      case 'b': s_beamStream = !s_beamStream; break;
      case 'h': case '?': printHelp(); break;
      default: break;   // ignore newlines etc.
    }
  }
}

void uiTask(void *) {
  lcdInit();
  printHelp();
  const TickType_t period = pdMS_TO_TICKS(1000 / UI_HZ);
  TickType_t last = xTaskGetTickCount();

  for (;;) {
    TickType_t elapsed = xTaskGetTickCount() - last;
    TickType_t wait = elapsed >= period ? 0 : period - elapsed;

    // Block on logQ until a message arrives or the next refresh is due.
    LogMsg m;
    if (xQueueReceive(logQ, &m, wait) == pdTRUE) {
      Serial.printf("[%7.2f] %s\n", m.tMs / 1000.0f, m.text);
      strlcpy(s_lastLog, m.text, sizeof(s_lastLog));
      if (xTaskGetTickCount() - last < period) continue;
    }
    last = xTaskGetTickCount();

    handleSerial();
    refreshLcd();
    if (s_beamStream)
      Serial.printf("beam hits %3d%%  interference %3d%%  temp %.1fC  rate %+.1fC/min\n",
                    (int)g_beamHitPct, (int)g_beamNoisePct, (float)g_tempC, (float)g_tempRate);
  }
}
