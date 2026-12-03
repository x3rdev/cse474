/*
 * ESP32 FreeRTOS Light Monitor
 * ----------------------------------------------------------------------
 * Implements the four tasks from the design spec:
 *   Core 0: Light Detector (producer)  +  Light Level Display
 *   Core 1: Anomaly Alarm              +  Prime Calculation (background)
 *
 * Synchronization
 *   A single binary semaphore (xLightSem) guards the shared light
 *   readings so the detector (writer) and the two consumers (display,
 *   alarm) never read a half-updated value. The spec's Synchronization
 *   note warns that a one-shot "signal" give wakes only ONE of two
 *   waiters; using the binary semaphore as a short mutex-style guard
 *   lets all three tasks share the one reading reliably. For a pure
 *   event-driven wake, swap in task notifications or one semaphore per
 *   consumer.
 *
 * Boards / libraries
 *   - Arduino-ESP32 core 3.x (uses ledcAttach/ledcWrite(pin,...)).
 *     On core 2.x, replace with ledcSetup()/ledcAttachPin(), or just
 *     use digitalWrite() in the alarm task (see the note there).
 *   - LiquidCrystal_I2C library for the LCD.
 */

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ----------------------- Configuration -----------------------
#define PHOTO_PIN          4     // photoresistor -> ADC1 (input-only pin)
#define LED_PIN            2       // alarm LED (onboard LED on many boards)

#define SMA_WINDOW         5       // moving-average window size
#define SMA_HIGH           3800    // anomaly if SMA above this (too bright)
#define SMA_LOW            300     // anomaly if SMA below this (too dark)

#define DETECT_PERIOD_MS   100     // sensor sample period
#define DISPLAY_PERIOD_MS  150     // display refresh check period
#define ALARM_PERIOD_MS    200     // alarm check period
#define PRIME_LIMIT        5000    // compute primes 2..5000

// LEDC (ESP32 hardware PWM) for the alarm LED
#define LEDC_FREQ          5000
#define LEDC_RES_BITS      8
#define LEDC_DUTY_ON       255

// LCD: adjust address (commonly 0x27 or 0x3F) and dimensions to your module
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ----------------------- Shared state ------------------------
volatile int lightLevel = 0;       // latest raw reading
volatile int lightSMA   = 0;       // latest moving average
SemaphoreHandle_t xLightSem;       // guards lightLevel / lightSMA

// ----------------------- Prototypes --------------------------
void TaskLightDetector(void *pv);
void TaskLightDisplay(void *pv);
void TaskAnomalyAlarm(void *pv);
void TaskPrimeCalc(void *pv);

// =============================================================
void setup() {
  Serial.begin(115200);

  // --- LCD ---
  Wire.begin();
  lcd.init();          // some library versions use lcd.begin()
  lcd.backlight();
  lcd.clear();

  // --- Alarm LED via LEDC (Arduino-ESP32 3.x API) ---
  ledcAttach(LED_PIN, LEDC_FREQ, LEDC_RES_BITS);
  ledcWrite(LED_PIN, 0);

  // --- Photoresistor ---
  analogReadResolution(12);        // 0..4095, matches the 300/3800 thresholds
  pinMode(PHOTO_PIN, INPUT);

  // --- Binary semaphore used as a guard ---
  // Created empty (taken); give once so the first take() succeeds,
  // i.e. the "lock" starts available.
  xLightSem = xSemaphoreCreateBinary();
  if (xLightSem == NULL) {
    Serial.println("ERROR: semaphore not created");
    while (true) { delay(1000); }
  }
  xSemaphoreGive(xLightSem);

  // --- Core 0: sensor + display ---
  xTaskCreatePinnedToCore(TaskLightDetector, "LightDetector", 2048, NULL, 3, NULL, 0);
  xTaskCreatePinnedToCore(TaskLightDisplay,  "LightDisplay",  2048, NULL, 2, NULL, 0);

  // --- Core 1: alarm + background prime calc ---
  xTaskCreatePinnedToCore(TaskAnomalyAlarm,  "AnomalyAlarm",  2048, NULL, 2, NULL, 1);
  xTaskCreatePinnedToCore(TaskPrimeCalc,     "PrimeCalc",     4096, NULL, 1, NULL, 1);
}

void loop() {
  // All work happens in tasks.
  vTaskDelay(portMAX_DELAY);
}

// =============================================================
// Light Detector Task (Core 0) -- producer
//   Read ADC -> ring buffer -> SMA(5) -> publish under the guard.
// =============================================================
void TaskLightDetector(void *pv) {
  int  buffer[SMA_WINDOW] = {0};
  int  index = 0;
  int  count = 0;                  // slots filled so far (for warm-up)

  for (;;) {
    // 1. Read the light level from the photoresistor.
    int raw = analogRead(PHOTO_PIN);

    // 2. Push the new reading into the 5-slot ring buffer.
    buffer[index] = raw;
    index = (index + 1) % SMA_WINDOW;
    if (count < SMA_WINDOW) count++;

    // 3. Calculate the simple moving average over the filled slots.
    long sum = 0;
    for (int i = 0; i < count; i++) sum += buffer[i];
    int sma = (int)(sum / count);

    // 4. Publish the new values under the guard; signal fresh data.
    if (xSemaphoreTake(xLightSem, portMAX_DELAY) == pdTRUE) {
      lightLevel = raw;
      lightSMA   = sma;
      xSemaphoreGive(xLightSem);
    }

    // 5. Wait for the next sample.
    vTaskDelay(DETECT_PERIOD_MS / portTICK_PERIOD_MS);
  }
}

// =============================================================
// Light Level Display Task (Core 0)
//   Copy shared values under the guard; update LCD/serial ONLY on change.
// =============================================================
void TaskLightDisplay(void *pv) {
  int lastLevel = -1;
  int lastSMA   = -1;

  for (;;) {
    int level = lastLevel, sma = lastSMA;

    // Copy the shared readings under the guard.
    if (xSemaphoreTake(xLightSem, portMAX_DELAY) == pdTRUE) {
      level = lightLevel;
      sma   = lightSMA;
      xSemaphoreGive(xLightSem);
    }

    // Update the screen only when something actually changed.
    if (level != lastLevel || sma != lastSMA) {
      lastLevel = level;
      lastSMA   = sma;

      lcd.clear();
      lcd.setCursor(0, 0);
      lcd.print("Light: ");
      lcd.print(level);
      lcd.setCursor(0, 1);
      lcd.print("SMA:   ");
      lcd.print(sma);

      Serial.print("Light=");
      Serial.print(level);
      Serial.print("  SMA=");
      Serial.println(sma);
    }

    vTaskDelay(DISPLAY_PERIOD_MS / portTICK_PERIOD_MS);
  }
}

// =============================================================
// Anomaly Alarm Task (Core 1)
//   On anomaly (SMA > 3800 or SMA < 300) flash the LED three times
//   with a 2-second pause between flashes.
// =============================================================
void TaskAnomalyAlarm(void *pv) {
  for (;;) {
    int sma = 0;

    // 1. Read the latest SMA under the guard.
    if (xSemaphoreTake(xLightSem, portMAX_DELAY) == pdTRUE) {
      sma = lightSMA;
      xSemaphoreGive(xLightSem);
    }

    // 2. Check against the anomaly thresholds.
    bool anomaly = (sma > SMA_HIGH) || (sma < SMA_LOW);

    // 3. If an anomaly, flash the LED three times (2 s pause between).
    if (anomaly) {
      Serial.print("ANOMALY: SMA=");
      Serial.println(sma);

      for (int i = 0; i < 3; i++) {
        ledcWrite(LED_PIN, LEDC_DUTY_ON);              // LED on
        vTaskDelay(200 / portTICK_PERIOD_MS);
        ledcWrite(LED_PIN, 0);                          // LED off
        vTaskDelay(2000 / portTICK_PERIOD_MS);          // 2 s pause
      }
      // --- digitalWrite alternative (no LEDC): ---
      //   digitalWrite(LED_PIN, HIGH); vTaskDelay(200/portTICK_PERIOD_MS);
      //   digitalWrite(LED_PIN, LOW);  vTaskDelay(2000/portTICK_PERIOD_MS);
    }

    // 4. Return to waiting for the next reading.
    vTaskDelay(ALARM_PERIOD_MS / portTICK_PERIOD_MS);
  }
}

// =============================================================
// Prime Calculation Task (Core 1) -- background computation
//   Loop 2..5000, print each prime to the serial monitor.
// =============================================================
void TaskPrimeCalc(void *pv) {
  // 1. Loop from 2 to PRIME_LIMIT.
  for (int n = 2; n <= PRIME_LIMIT; n++) {
    // 2. Check if the current number is prime (trial division).
    bool isPrime = true;
    for (int d = 2; (long)d * d <= n; d++) {
      if (n % d == 0) { isPrime = false; break; }
    }
    // 3. If prime, print it to the serial monitor.
    if (isPrime) {
      Serial.print("prime: ");
      Serial.println(n);
    }
    // Yield a tick so the Core 1 idle task / watchdog stays happy.
    vTaskDelay(1);
  }

  Serial.println("Prime calculation complete (2..5000).");

  // Nothing left to compute; sleep forever.
  for (;;) vTaskDelay(portMAX_DELAY);
}