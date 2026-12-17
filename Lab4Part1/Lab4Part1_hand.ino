/*
 * File: LabScheduler.ino
 * Author(s): Ryan Kim, Nicolae Ungur
 * Date: 2026-12-04
 * Version: 1.0
 *
 * Description:
 *   Runs three FreeRTOS work tasks (LED blink, LCD counter, Serial alphabet)
 *   under a custom SRTF scheduler task.
 *   Each work task is given a total execution budget per round. The scheduler
 *   repeatedly picks the unfinished task with the least remaining time, lets it
 *   run for one time interval, then suspends it and charges that interval
 *   against its budget. When every task has used up its budget, all budgets are
 *   reset and a new round begins.
 *
 */

/* ======================================================================== */
/*                                 INCLUDES                                 */
/* ======================================================================== */

#include <LiquidCrystal_I2C.h>

/* ======================================================================== */
/*                                  MACROS                                  */
/* ======================================================================== */

#define LED_PIN 2 // GPIO pin for LED
#define NUM_TASKS 3 // number of work tasks managed by the scheduler

/* ======================================================================== */
/*                       GLOBAL VARIABLES / CONSTANTS                       */
/* ======================================================================== */

// 16x2 I2C LCD at address 0x27. Adjust the address and size to match your LCD.
LiquidCrystal_I2C lcd(0x27, 16, 2);

// Total execution budget for each task per scheduling round.
// Dividing milliseconds by portTICK_PERIOD_MS converts them to RTOS ticks.
const TickType_t ledTaskExecutionTime = 500   / portTICK_PERIOD_MS;
const TickType_t counterTaskExecutionTime = 2000 / portTICK_PERIOD_MS;
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS;

// Budget left for each task in the current round. Marked volatile because
// they are shared between tasks and modified by the scheduler.
volatile TickType_t remainingLedTime = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime  = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

// Scheduler time quantum: how long a task runs before the scheduler
// re-evaluates which task should go next (100 ms).
const TickType_t SLICE = 100 / portTICK_PERIOD_MS;

// Lookup tables so the scheduler can treat all tasks uniformly by index.
// Index 0 = LED, 1 = Counter, 2 = Alphabet.
TaskHandle_t handles[NUM_TASKS];
volatile TickType_t *remaining[NUM_TASKS] = {
  &remainingLedTime, &remainingCounterTime, &remainingAlphabetTime
};
const TickType_t totals[NUM_TASKS] = {
  ledTaskExecutionTime, counterTaskExecutionTime, alphabetTaskExecutionTime
};

/* ======================================================================== */
/*                           FUNCTION PROTOTYPES                            */
/* ======================================================================== */

void ledTask(void *arg);
void counterTask(void *arg);
void alphabetTask(void *arg);
void scheduleTasks(void *arg);

/* ======================================================================== */
/*                         FUNCTION IMPLEMENTATIONS                         */
/* ======================================================================== */

/*
 * setup
 *   initializes Serial, the LED pin, and the LCD, then creates the three work
 *   tasks and the scheduler task. All tasks are pinned to core 0 so the 
 *    scheduler fully controls which work task runs.
 */
void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  lcd.init();
  lcd.backlight();

  // Work tasks share priority 1. The scheduler gets priority 2 so it always
  // preempts them, which lets it suspend them before they run on their own.
  xTaskCreatePinnedToCore(ledTask,       "LED",       2048, NULL, 1, &handles[0], 0);
  xTaskCreatePinnedToCore(counterTask,   "Counter",   2048, NULL, 1, &handles[1], 0);
  xTaskCreatePinnedToCore(alphabetTask,  "Alphabet",  2048, NULL, 1, &handles[2], 0);
  xTaskCreatePinnedToCore(scheduleTasks, "Scheduler", 2048, NULL, 2, NULL,        0);
}

/*
 * loop
 *   Unused. All work is done by the FreeRTOS tasks created in setup().
 */
void loop() {}

/*
 * ledTask
 *   Toggles the LED once per time slice, producing a blink while this task
 *   is allowed to run. Timing and suspension are handled by the scheduler.
 *
 *   Parameters:
 *     arg - unused FreeRTOS task parameter (NULL)
 *
 *   Returns:
 *     Nothing. Runs forever, as FreeRTOS tasks must never return.
 */
void ledTask(void *arg) {
  bool on = false;
  while (true) {
    on = !on;
    digitalWrite(LED_PIN, on);
    vTaskDelay(SLICE);  // block for one slice so each resume does one toggle
  }
}

/*
 * counterTask
 *   Displays a counter on the first LCD row that counts from 1 to 20 and
 *   then wraps back to 1. Advances by one each time slice it is allowed to run.
 *
 *   Parameters:
 *     arg - unused FreeRTOS task parameter (NULL)
 *
 *   Returns:
 *     Nothing. Runs forever, as FreeRTOS tasks must never return.
 */
void counterTask(void *arg) {
  int count = 1;
  while (true) {
    lcd.setCursor(0, 0);
    lcd.print("Count: ");
    lcd.print(count);
    // Trailing spaces overwrite leftover digits when the count shrinks
    // (e.g. going from "20" back to "1" would otherwise show "10").
    lcd.print("   ");
    if (++count > 20) count = 1;
    vTaskDelay(SLICE);
  }
}

/*
 * alphabetTask
 *   Prints the alphabet A through Z to Serial, one letter at a time, starting
 *   a new line after Z. A letter is printed every 5 slices it runs (500 ms).
 *
 *   Parameters:
 *     arg - unused FreeRTOS task parameter (NULL)
 *
 *   Returns:
 *     Nothing. Runs forever, as FreeRTOS tasks must never return.
 */
void alphabetTask(void *arg) {
  char letter = 'A';
  int tick = 0;  // number of slices this task has run, used to pace output
  while (true) {
    if (tick % 5 == 0) {
      Serial.print(letter);
      Serial.print(' ');
      if (letter == 'Z') {
        Serial.println();
        letter = 'A';
      } else {
        letter++;
      }
    }
    tick++;
    vTaskDelay(SLICE);
  }
}

/*
 * scheduleTasks
 *   Custom Shortest Remaining Time First scheduler. Each iteration it selects
 *   the unfinished work task with the smallest remaining budget, resumes it
 *   for one SLICE, suspends it again, and subtracts the slice from its budget.
 *   When all budgets reach zero, they are reset to their totals and the next
 *   round starts.
 *
 *   Parameters:
 *     arg - unused FreeRTOS task parameter (NULL)
 *
 *   Returns:
 *     Nothing. Runs forever, as FreeRTOS tasks must never return.
 */
void scheduleTasks(void *arg) {
  // Suspend all work tasks first so only the scheduler decides who runs.
  for (int i = 0; i < NUM_TASKS; i++) vTaskSuspend(handles[i]);

  while (true) {
    // Find the unfinished task (remaining > 0) with the shortest remaining
    // time. next stays -1 if every task has finished this round.
    int next = -1;
    for (int i = 0; i < NUM_TASKS; i++) {
      if (*remaining[i] > 0 && (next < 0 || *remaining[i] < *remaining[next])) {
        next = i;
      }
    }

    // If every task has finished, reset all budgets and start a new round.
    if (next < 0) {
      for (int i = 0; i < NUM_TASKS; i++) *remaining[i] = totals[i];
      continue;
    }

    // Let the chosen task run for one slice. The scheduler blocks in
    // vTaskDelay, which frees the CPU for the resumed (lower priority) task.
    // When the delay ends, the scheduler preempts it and suspends it again.
    vTaskResume(handles[next]);
    vTaskDelay(SLICE);
    vTaskSuspend(handles[next]);

    // Charge the slice against the task's budget. min() prevents unsigned
    // underflow if less than a full slice was left.
    *remaining[next] -= min(SLICE, *remaining[next]);
  }
}