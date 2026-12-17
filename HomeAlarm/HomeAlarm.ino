// =============================================================================
// HomeAlarm.ino  -  CSE/ECE 474 final project
// RFID home alarm with a 38 kHz IR beam tripwire, PIR, door switch and AM2320
// heat zone, on an ESP32-S3 with FreeRTOS. BLE (LightBlue) bonus interface.
// Arm / disarm: tap an authorized card (or BLE "ARM" / "DISARM <pin>").
//
// Board: ESP32S3 Dev Module (esp32 core 3.x). Serial Monitor 115200 baud.
//
// Core 0 (sensing)          | Core 1 (decisions + UI)
//   BeamTask   128 Hz  P6   |   AlarmFSM  50 Hz   P5
//   ZoneTask   event   P4   |   RfidTask  10 Hz   P3
//   ThermalTask 0.5 Hz P2   |   UiTask    5 Hz    P2
//   BleTask    event   P1   |
//
// Queues: zoneEventQ (core0 -> core1), authQ, logQ, notifyQ (core1 -> core0)
// Mutexes: g_i2cMutex (LCD + AM2320), g_stateMutex (alarm snapshot)
// Timers: Timer0 128 Hz IR burst start, Timer1 128 Hz beam sample strobe
//         (phase-locked 0.6 ms after Timer0), Timer2 1 kHz debounce
// UI: LCD (state, countdown, log), ARMED + ALARM LEDs, passive buzzer,
//     RFID reader, door button; BLE to LightBlue
// =============================================================================
#include "shared.h"
#include "stats.h"
#include <Wire.h>

static void createTask(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio,
                       BaseType_t core, TaskHandle_t *handle = nullptr) {
  if (xTaskCreatePinnedToCore(fn, name, stack, nullptr, prio, handle, core) != pdPASS)
    Serial.printf("FATAL: could not create %s\n", name);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println(F("\n=== HomeAlarm booting ==="));

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 100000);   // shared by LCD + AM2320

  // ---- queues (length, item size) ----
  zoneEventQ = xQueueCreate(16, sizeof(ZoneEvent));
  authQ      = xQueueCreate(8,  sizeof(AuthMsg));
  logQ       = xQueueCreate(16, sizeof(LogMsg));
  notifyQ    = xQueueCreate(8,  sizeof(NotifyMsg));
  // ---- mutexes ----
  g_i2cMutex   = xSemaphoreCreateMutex();
  g_stateMutex = xSemaphoreCreateMutex();

  thermalInit();
  // Buzzer LEDC channel, attached here so no task races the LEDC driver setup
  ledcAttach(PIN_BUZZER, 2000, 10);
  ledcWriteTone(PIN_BUZZER, 0);

  // ---- tasks (function, name, stack bytes, priority, core) ----
  createTask(beamTask,     "BeamTask",    4096, PRIO_BEAM,    CORE_BEAM,    &g_beamTask);
  createTask(zoneTask,     "ZoneTask",    3072, PRIO_ZONE,    CORE_ZONE,    &g_zoneTask);
  createTask(thermalTask,  "ThermalTask", 4096, PRIO_THERMAL, CORE_THERMAL);
  createTask(bleTask,      "BleTask",     6144, PRIO_BLE,     CORE_BLE);
  createTask(alarmFsmTask, "AlarmFSM",    4096, PRIO_FSM,     CORE_FSM);
  createTask(rfidTask,     "RfidTask",    4096, PRIO_RFID,    CORE_RFID);
  createTask(uiTask,       "UiTask",      6144, PRIO_UI,      CORE_UI);

  // Timers last: their ISRs notify BeamTask / ZoneTask, so those must exist.
  // This also attaches the IR LED's 38 kHz LEDC channel.
  hwTimersInit();

  logEvent("READY");
}

void loop() {
  // Everything runs in FreeRTOS tasks; the Arduino loop task is not needed.
  vTaskDelete(nullptr);
}
