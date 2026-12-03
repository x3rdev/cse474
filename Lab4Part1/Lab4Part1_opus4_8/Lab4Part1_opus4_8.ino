#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ---------------- Hardware configuration ----------------
#define LED_PIN   4        // external LED through a 220 Ohm resistor
#define I2C_SDA   8        // LCD data line
#define I2C_SCL   9        // LCD clock line
#define LCD_ADDR  0x27     // try 0x3F if the LCD stays blank

LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);

// ---------------- Scheduling bookkeeping ----------------
// Total execution time each task "needs" to finish its work
const TickType_t ledTaskExecutionTime      = 500   / portTICK_PERIOD_MS; // 500 ms
const TickType_t counterTaskExecutionTime  = 2000  / portTICK_PERIOD_MS; // 2 s
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS; // 13 s

// Remaining execution time, decremented as each task actually runs
volatile TickType_t remainingLedTime      = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime  = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

// Length of one "unit" of work for each task. Chosen so that
// (units * step) == total execution time, keeping remaining-time
// decrements in sync with the visible work:
//   LED:      5 toggles  x 100 ms = 500 ms
//   Counter: 20 counts   x 100 ms = 2000 ms
//   Alphabet: 26 letters x 500 ms = 13000 ms
const TickType_t ledStep      = 100 / portTICK_PERIOD_MS;
const TickType_t counterStep  = 100 / portTICK_PERIOD_MS;
const TickType_t alphabetStep = 500 / portTICK_PERIOD_MS;

// Handles let the scheduler suspend/resume each worker
TaskHandle_t ledHandle      = NULL;
TaskHandle_t counterHandle  = NULL;
TaskHandle_t alphabetHandle = NULL;

// "Finished its workload for this cycle" flags
volatile bool ledDone      = false;
volatile bool counterDone  = false;
volatile bool alphabetDone = false;

// ======================================================================
//  WORKER TASKS  (these are the "use AI to generate" parts)
// ======================================================================

// LED Blinker: toggle the LED, decrement its remaining time.
void ledTask(void *arg) {
  bool on = false;
  while (true) {
    on = !on;
    digitalWrite(LED_PIN, on ? HIGH : LOW);   // one unit of work

    remainingLedTime -= ledStep;              // "spend" one unit of time

    if (remainingLedTime <= 0) {              // finished 500 ms of blinking
      digitalWrite(LED_PIN, LOW);             // leave it off
      remainingLedTime = ledTaskExecutionTime;// reset for next cycle
      ledDone = true;                         // tell the scheduler we're done
    }
    vTaskDelay(ledStep);                      // yield one unit of time
  }
}

// Counter: print an incrementing count (1..20) to the LCD.
void counterTask(void *arg) {
  int count = 1;
  while (true) {
    lcd.setCursor(0, 1);
    lcd.print("Count: ");
    lcd.print(count);
    lcd.print("    ");                        // pad to clear old digits

    count++;
    remainingCounterTime -= counterStep;

    if (count > 20 || remainingCounterTime <= 0) {
      count = 1;                              // restart count next cycle
      remainingCounterTime = counterTaskExecutionTime;
      counterDone = true;
    }
    vTaskDelay(counterStep);
  }
}

// Alphabet Printer: print A..Z to the Serial monitor.
void alphabetTask(void *arg) {
  char letter = 'A';
  while (true) {
    Serial.print(letter);                     // one unit of work
    Serial.print(' ');

    letter++;
    remainingAlphabetTime -= alphabetStep;

    if (letter > 'Z' || remainingAlphabetTime <= 0) {
      Serial.println();                       // newline after Z
      letter = 'A';
      remainingAlphabetTime = alphabetTaskExecutionTime;
      alphabetDone = true;
    }
    vTaskDelay(alphabetStep);
  }
}

// ======================================================================
//  SCHEDULER  (Task 2b -- WRITE THIS YOURSELF BY HAND)
//  Reference implementation below; understand it, then rewrite it.
// ======================================================================
void scheduleTasks(void *arg) {
  // Start with every worker suspended -- the scheduler decides who runs.
  vTaskSuspend(ledHandle);
  vTaskSuspend(counterHandle);
  vTaskSuspend(alphabetHandle);

  const TickType_t schedulerTick = 10 / portTICK_PERIOD_MS;

  while (true) {
    // When all three have finished this cycle, start a fresh round.
    if (ledDone && counterDone && alphabetDone) {
      ledDone = counterDone = alphabetDone = false;
    }

    // ---- Find the READY task with the Shortest Remaining Time ----
    TaskHandle_t shortest = NULL;
    TickType_t   best     = portMAX_DELAY;

    if (!ledDone      && remainingLedTime      < best) { best = remainingLedTime;      shortest = ledHandle; }
    if (!counterDone  && remainingCounterTime  < best) { best = remainingCounterTime;  shortest = counterHandle; }
    if (!alphabetDone && remainingAlphabetTime < best) { best = remainingAlphabetTime; shortest = alphabetHandle; }

    // ---- Resume the shortest, suspend the two longer ones ----
    // (priorities are never changed -- control is purely suspend/resume)
    if (shortest != NULL) {
      (shortest == ledHandle)      ? vTaskResume(ledHandle)      : vTaskSuspend(ledHandle);
      (shortest == counterHandle)  ? vTaskResume(counterHandle)  : vTaskSuspend(counterHandle);
      (shortest == alphabetHandle) ? vTaskResume(alphabetHandle) : vTaskSuspend(alphabetHandle);
    }

    vTaskDelay(schedulerTick);   // let the chosen worker run, then re-evaluate
  }
}

// ======================================================================
//  SETUP
// ======================================================================
void setup() {
  Serial.begin(115200);

  Wire.begin(I2C_SDA, I2C_SCL);
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("SRTF Scheduler");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Three workers at EQUAL priority (1), pinned to core 0
  xTaskCreatePinnedToCore(ledTask,      "LED",      2048, NULL, 1, &ledHandle,      0);
  xTaskCreatePinnedToCore(counterTask,  "Counter",  2048, NULL, 1, &counterHandle,  0);
  xTaskCreatePinnedToCore(alphabetTask, "Alphabet", 2048, NULL, 1, &alphabetHandle, 0);

  // Suspend them immediately so they don't run before the scheduler exists,
  // then reset bookkeeping to a clean starting state.
  vTaskSuspend(ledHandle);
  vTaskSuspend(counterHandle);
  vTaskSuspend(alphabetHandle);
  remainingLedTime      = ledTaskExecutionTime;
  remainingCounterTime  = counterTaskExecutionTime;
  remainingAlphabetTime = alphabetTaskExecutionTime;
  ledDone = counterDone = alphabetDone = false;

  // Scheduler at HIGHER priority (2), pinned to core 0
  xTaskCreatePinnedToCore(scheduleTasks, "Scheduler", 2048, NULL, 2, NULL, 0);
}

void loop() {}   // everything runs in FreeRTOS tasks