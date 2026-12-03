#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
// [CHANGE 1] removed #include <FreeRTOS.h> -- wrong path on ESP32; Arduino.h already provides it

LiquidCrystal_I2C lcd(0x27, 16, 2); // Set the LCD address to 0x27 for a 16x2 display

// Total times for tasks
const TickType_t ledTaskExecutionTime = 500 / portTICK_PERIOD_MS;      // 500 ms
const TickType_t counterTaskExecutionTime = 2000 / portTICK_PERIOD_MS; // 2 seconds
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS; // 13 seconds
// Remaining Execution Times
volatile TickType_t remainingLedTime = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

// [CHANGE 2] moved task handles ABOVE the functions so scheduleTasks can see them
TaskHandle_t ledTaskHandle;
TaskHandle_t counterTaskHandle;
TaskHandle_t alphabetTaskHandle;
TaskHandle_t schedulerTaskHandle;

// [CHANGE 3] added work-unit step sizes and per-task "finished this cycle" flags
const TickType_t ledStep      = 100 / portTICK_PERIOD_MS; //  5 steps -> 500 ms
const TickType_t counterStep  = 100 / portTICK_PERIOD_MS; // 20 steps -> 2000 ms
const TickType_t alphabetStep = 500 / portTICK_PERIOD_MS; // 26 steps -> 13000 ms
volatile bool ledDone = false, counterDone = false, alphabetDone = false;

const int ledPin = 4; // Define the LED pin

// [CHANGE 4] tasks now loop forever, decrement remaining time in small steps,
//            and only reset + mark done + self-suspend when the work is finished
void ledTask(void *arg) {
  bool on = false;
  while (1) {
    on = !on;
    digitalWrite(ledPin, on ? HIGH : LOW);
    remainingLedTime -= ledStep;
    if (remainingLedTime <= 0) {
      digitalWrite(ledPin, LOW);
      remainingLedTime = ledTaskExecutionTime;
      ledDone = true;
      vTaskSuspend(NULL);          // park until the scheduler starts a new cycle
    }
    vTaskDelay(ledStep);
  }
}

void counterTask(void *arg) {
  int counter = 1;
  while (1) {
    lcd.setCursor(0, 0);
    lcd.print("Counter: ");
    lcd.print(counter);
    lcd.print("   ");              // pad to clear leftover digits (no flicker)
    counter++;
    remainingCounterTime -= counterStep;
    if (counter > 20 || remainingCounterTime <= 0) {
      counter = 1;
      remainingCounterTime = counterTaskExecutionTime;
      counterDone = true;
      vTaskSuspend(NULL);
    }
    vTaskDelay(counterStep);
  }
}

void alphabetTask(void *arg) {
  char c = 'A';
  while (1) {
    Serial.print(c);
    Serial.print(" ");
    c++;
    remainingAlphabetTime -= alphabetStep;
    if (c > 'Z' || remainingAlphabetTime <= 0) {
      Serial.println();
      c = 'A';
      remainingAlphabetTime = alphabetTaskExecutionTime;
      alphabetDone = true;
      vTaskSuspend(NULL);
    }
    vTaskDelay(alphabetStep);
  }
}

// [CHANGE 5] scheduler now: skips finished tasks, resumes the shortest AND
//            suspends the other two, and resets the cycle when all are done
void scheduleTasks(void *arg) {
  while (1) {
    if (ledDone && counterDone && alphabetDone) {
      ledDone = counterDone = alphabetDone = false;   // start a fresh cycle
    }

    TaskHandle_t shortest = NULL;
    TickType_t best = portMAX_DELAY;
    if (!ledDone      && remainingLedTime      < best) { best = remainingLedTime;      shortest = ledTaskHandle; }
    if (!counterDone  && remainingCounterTime  < best) { best = remainingCounterTime;  shortest = counterTaskHandle; }
    if (!alphabetDone && remainingAlphabetTime < best) { best = remainingAlphabetTime; shortest = alphabetTaskHandle; }

    if (shortest != NULL) {
      (shortest == ledTaskHandle)      ? vTaskResume(ledTaskHandle)      : vTaskSuspend(ledTaskHandle);
      (shortest == counterTaskHandle)  ? vTaskResume(counterTaskHandle)  : vTaskSuspend(counterTaskHandle);
      (shortest == alphabetTaskHandle) ? vTaskResume(alphabetTaskHandle) : vTaskSuspend(alphabetTaskHandle);
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

void setup() {
   Serial.begin(115200);
   lcd.init();
   lcd.backlight();
   pinMode(ledPin, OUTPUT);

   xTaskCreatePinnedToCore(
       ledTask,
       "LED Task",
       2048,
       NULL,
       1,
       &ledTaskHandle,
       0
   );

   xTaskCreatePinnedToCore(
       counterTask,
       "Counter Task",
       2048,
       NULL,
       1,
       &counterTaskHandle,
       0
   );

   xTaskCreatePinnedToCore(
       alphabetTask,
       "Alphabet Task",
       2048,
       NULL,
       1,
       &alphabetTaskHandle,
       0
   );

   xTaskCreatePinnedToCore(
       scheduleTasks,
       "Scheduler Task",
       2048,
       NULL,
       2,
       &schedulerTaskHandle,
       0
   );

   // Suspend all tasks initially
   vTaskSuspend(ledTaskHandle);
   vTaskSuspend(counterTaskHandle);
   vTaskSuspend(alphabetTaskHandle);
}

void loop() {
   // Empty loop
}