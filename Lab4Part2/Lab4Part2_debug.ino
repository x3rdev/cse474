/**
 * Lab 4 Part 2 — Dual-Core Light Sensor and Anomaly Detection (FreeRTOS)
 * Core 0: Light Detector (SMA) + LCD Display
 * Core 1: Anomaly Alarm (LED flash) + Prime Calculation
 * Binary semaphore protects the shared light data.
 */
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

#define LDR_PIN           4
#define LED_PIN           5

#define LEDC_FREQ_HZ      5000
#define LEDC_RES_BITS     8
#define LED_ON_DUTY       255

#define WINDOW_SIZE       5
#define SMA_HIGH_THRESH   3800     // raw ADC counts (0-4095)
#define SMA_LOW_THRESH    300      // raw ADC counts
#define SAMPLE_PERIOD_MS  100

#define FLASH_COUNT       3
#define FLASH_ON_MS       200
#define FLASH_PAUSE_MS    2000
#define TIMER_FREQ_HZ     1000000  // [FIX 2] 1 MHz -> 1 tick = 1 us, so alarm value is in microseconds

#define PRIME_LIMIT       5000

LiquidCrystal_I2C lcd(0x27, 16, 2);

SemaphoreHandle_t lightSemaphore = NULL;
hw_timer_t *flashTimer = NULL;

volatile int lightLevel = 0;
volatile int smaValue   = 0;
volatile bool dataValid = false;

TaskHandle_t lightDetectorHandle = NULL;
TaskHandle_t lcdTaskHandle       = NULL;
TaskHandle_t anomalyAlarmHandle  = NULL;
TaskHandle_t primeTaskHandle     = NULL;

void lightDetectorTask(void *pvParameters);
void lcdTask(void *pvParameters);
void anomalyAlarmTask(void *pvParameters);
void primeCalculationTask(void *pvParameters);
bool isPrime(int n);

void ARDUINO_ISR_ATTR onFlashTimer() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(anomalyAlarmHandle, &higherPriorityTaskWoken);
  portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

void setup() {
  Serial.begin(115200);
  delay(500);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Light Monitor");

  analogSetPinAttenuation(LDR_PIN, ADC_11db);   // full input range for analogRead()

  ledcAttach(LED_PIN, LEDC_FREQ_HZ, LEDC_RES_BITS);
  ledcWrite(LED_PIN, 0);

  lightSemaphore = xSemaphoreCreateBinary();
  if (lightSemaphore == NULL) {
    Serial.println("Failed to create semaphore!");
    while (true) { delay(1000); }
  }
  xSemaphoreGive(lightSemaphore);   // give once so the first take succeeds

  flashTimer = timerBegin(TIMER_FREQ_HZ);
  timerAttachInterrupt(flashTimer, &onFlashTimer);
  timerAlarm(flashTimer, (uint64_t)FLASH_PAUSE_MS * 1000, true, 0);  // 2000 ms -> 2,000,000 us
  timerStop(flashTimer);

  // Core 0
  xTaskCreatePinnedToCore(lightDetectorTask, "LightDetector", 4096, NULL, 3,
                          &lightDetectorHandle, 0);
  xTaskCreatePinnedToCore(lcdTask, "LCDTask", 4096, NULL, 1,
                          &lcdTaskHandle, 0);
  // Core 1
  xTaskCreatePinnedToCore(anomalyAlarmTask, "AnomalyAlarm", 4096, NULL, 2,
                          &anomalyAlarmHandle, 1);
  xTaskCreatePinnedToCore(primeCalculationTask, "PrimeCalc", 4096, NULL, 1,
                          &primeTaskHandle, 1);
}

void loop() {}

void lightDetectorTask(void *pvParameters) {
  int readings[WINDOW_SIZE] = {0};
  int readIndex = 0;
  int sampleCount = 0;
  long total = 0;

  for (;;) {
    // [FIX 1] raw ADC counts (0-4095) so the 3800/300 thresholds are meaningful
    int reading = analogRead(LDR_PIN);

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      total -= readings[readIndex];
      readings[readIndex] = reading;
      total += reading;
      readIndex = (readIndex + 1) % WINDOW_SIZE;
      if (sampleCount < WINDOW_SIZE) sampleCount++;

      lightLevel = reading;
      smaValue = total / sampleCount;
      dataValid = true;

      xSemaphoreGive(lightSemaphore);
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

void lcdTask(void *pvParameters) {
  int prevLight = -1;
  int prevSMA = -1;
  char line[17];

  for (;;) {
    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      int light = lightLevel;
      int sma = smaValue;
      xSemaphoreGive(lightSemaphore);

      if (light != prevLight || sma != prevSMA) {
        snprintf(line, sizeof(line), "Light: %-9d", light);
        lcd.setCursor(0, 0);
        lcd.print(line);
        snprintf(line, sizeof(line), "SMA:   %-9d", sma);
        lcd.setCursor(0, 1);
        lcd.print(line);

        Serial.printf("[LCD] Light=%d SMA=%d\n", light, sma);
        prevLight = light;
        prevSMA = sma;
      }
    }
    // [FIX 3] poll on a fixed interval; the mutex does NOT pace this task,
    // and without a delay it busy-spins core 0 and can trip the watchdog
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

static void runFlashSequence() {
  ulTaskNotifyTake(pdTRUE, 0);
  timerRestart(flashTimer);
  timerStart(flashTimer);

  for (int i = 0; i < FLASH_COUNT; i++) {
    ledcWrite(LED_PIN, LED_ON_DUTY);
    vTaskDelay(pdMS_TO_TICKS(FLASH_ON_MS));
    ledcWrite(LED_PIN, 0);

    if (i < FLASH_COUNT - 1) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
  }
  timerStop(flashTimer);
}

void anomalyAlarmTask(void *pvParameters) {
  for (;;) {
    int sma = 0;
    bool valid = false;

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      sma = smaValue;
      valid = dataValid;
      xSemaphoreGive(lightSemaphore);
    }

    if (valid && (sma > SMA_HIGH_THRESH || sma < SMA_LOW_THRESH)) {
      Serial.printf("[ALARM] Anomaly detected! SMA=%d\n", sma);
      runFlashSequence();
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

void primeCalculationTask(void *pvParameters) {
  int count = 0;
  for (int n = 2; n <= PRIME_LIMIT; n++) {
    if (isPrime(n)) {
      Serial.printf("[PRIME] %d\n", n);
      count++;
    }
  }
  Serial.printf("[PRIME] Done: %d primes found.\n", count);
  vTaskDelete(NULL);
}

bool isPrime(int n) {
  if (n < 2) return false;
  if (n % 2 == 0) return n == 2;
  for (int i = 3; i * i <= n; i += 2) {
    if (n % i == 0) return false;
  }
  return true;
}