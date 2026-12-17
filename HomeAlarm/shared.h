// =============================================================================
// shared.h  -  types, queue/mutex handles and cross-task variables.
// Every object that more than one task touches is declared here, so this file
// doubles as the "shared resources" section of the design spec.
// =============================================================================
#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "config.h"

// ----------------------------------------------------------------------------
// Zones
// ----------------------------------------------------------------------------
enum ZoneId : uint8_t { ZONE_DOOR = 0, ZONE_BEAM, ZONE_PIR, ZONE_HEAT, ZONE_COUNT };
extern const char *const ZONE_NAMES[ZONE_COUNT];

enum ZoneEvtType : uint8_t { ZEVT_CLEAR = 0, ZEVT_TRIP, ZEVT_FAULT };

// zoneEventQ item: core 0 sensors -> AlarmFSM (core 1)
struct ZoneEvent {
  uint8_t  zone;     // ZoneId
  uint8_t  type;     // ZoneEvtType
  int16_t  value;    // beam hit %, temperature x10, ... (for the log)
  uint32_t tMs;      // millis() when detected
};

// ----------------------------------------------------------------------------
// Authentication  (authQ item: RfidTask / BLE -> AlarmFSM)
// ----------------------------------------------------------------------------
enum AuthKind : uint8_t {
  AUTH_CARD_OK = 0,   // whitelisted card tapped           data = uid
  AUTH_CARD_BAD,      // unknown card                      data = uid
  AUTH_BLE_ARM,       // phone wrote "ARM"
  AUTH_BLE_DISARM,    // phone wrote "DISARM <pin>"        data = digits
};
struct AuthMsg {
  uint8_t kind;       // AuthKind
  char    data[13];   // uid hex (we keep the first 6 bytes = 12 chars) or BLE PIN
};

// ----------------------------------------------------------------------------
// Log  (logQ item: any task -> UiTask, shown on LCD line 2 and Serial)
// ----------------------------------------------------------------------------
struct LogMsg {
  uint32_t tMs;
  char     text[28];
};

// ----------------------------------------------------------------------------
// Alarm state + notifications (notifyQ item: AlarmFSM -> BleTask on core 0)
// ----------------------------------------------------------------------------
enum AlarmState : uint8_t { ST_DISARMED = 0, ST_EXIT_DELAY, ST_ARMED, ST_ENTRY_DELAY, ST_ALARM };
extern const char *const STATE_NAMES[];

enum NotifyKind : uint8_t { NOTE_STATE = 0, NOTE_ALARM };
struct NotifyMsg {
  uint8_t  kind;      // NotifyKind
  uint8_t  state;     // AlarmState after the change
  uint8_t  zone;      // zone that caused an alarm (NOTE_ALARM)
  int64_t  tUs;       // esp_timer_get_time() when queued (latency measurement)
};

// Snapshot of the alarm, written by AlarmFSM, read by UiTask and BleTask.
// Protected by g_stateMutex.
struct AlarmSnapshot {
  uint8_t  state;         // AlarmState
  uint8_t  zoneMask;      // bit per zone: currently tripped
  uint8_t  alarmZone;     // zone that caused ALARM (ZONE_COUNT = none)
  uint8_t  countdown;     // seconds left in exit/entry delay
};

// ----------------------------------------------------------------------------
// Queues, mutexes, task handles (defined in shared.cpp, created in HomeAlarm.ino)
// ----------------------------------------------------------------------------
extern QueueHandle_t zoneEventQ;   // len 16, drop newest when full
extern QueueHandle_t authQ;        // len 8,  drop newest when full
extern QueueHandle_t logQ;         // len 16, drop newest when full
extern QueueHandle_t notifyQ;      // len 8,  drop OLDEST when full (latest matters)

extern SemaphoreHandle_t g_i2cMutex;    // LCD + AM2320 share the I2C bus
extern SemaphoreHandle_t g_stateMutex;  // guards g_snapshot

extern TaskHandle_t g_beamTask;    // notified by Timer1 (beam strobe) ISR
extern TaskHandle_t g_zoneTask;    // notified by Timer2 ISR

extern AlarmSnapshot g_snapshot;

// Drop counters, one per queue (index = QueueIdx)
enum QueueIdx : uint8_t { QI_ZONE = 0, QI_AUTH, QI_LOG, QI_NOTIFY, QI_COUNT };
extern uint32_t g_queueDrops[QI_COUNT];
// Drop counters are bumped from several tasks on both cores,
// so they use an atomic add instead of a plain ++.
static inline void countDrop(QueueIdx i) { __atomic_fetch_add(&g_queueDrops[i], 1, __ATOMIC_RELAXED); }

// Single-word values shared across cores (32-bit aligned writes are atomic on
// the ESP32, so these need no lock; each has exactly one writer).
extern volatile bool    g_armed;        // AlarmFSM -> ThermalTask (core 1 -> core 0)
extern volatile int     g_beamHitPct;   // BeamTask: % of IR bursts seen in the last 0.25 s
extern volatile int     g_beamNoisePct; // BeamTask: % of reference slots with IR present (interference)
extern volatile float   g_tempC;        // ThermalTask
extern volatile float   g_tempRate;     // ThermalTask: C per minute
extern volatile bool    g_bleConnected; // BleTask

// ----------------------------------------------------------------------------
// Helpers (shared.cpp)
// ----------------------------------------------------------------------------
// printf-style message to logQ; never blocks (drops + counts if full).
void logEvent(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Non-blocking send that counts drops.
bool queueSendCounted(QueueHandle_t q, const void *item, QueueIdx idx);
// Send that discards the oldest item when the queue is full.
void queueSendOverwriteOldest(QueueHandle_t q, const void *item, QueueIdx idx);

// Fractional-period helper: lets a task run at rates that are not a whole
// number of 1 ms ticks (e.g. 64 Hz = 15.625 ms) with an exact long-run average.
struct PeriodicTimer {
  TickType_t lastWake;
  uint32_t   periodUs;
  uint32_t   remainderUs;
  void begin(uint32_t hz) { lastWake = xTaskGetTickCount(); periodUs = 1000000UL / hz; remainderUs = 0; }
  // Returns false if the deadline had already passed (an overrun).
  bool wait() {
    remainderUs += periodUs;
    TickType_t inc = remainderUs / (1000000UL / configTICK_RATE_HZ);
    remainderUs -= inc * (1000000UL / configTICK_RATE_HZ);
    return xTaskDelayUntil(&lastWake, inc) == pdTRUE;
  }
};

// Busy-wait used by the deliberate-overrun hooks.
static inline void busyWaitUs(uint32_t us) {
  if (!us) return;
  int64_t end = esp_timer_get_time() + us;
  while (esp_timer_get_time() < end) { }
}

// ----------------------------------------------------------------------------
// Module entry points
// ----------------------------------------------------------------------------
void hwTimersInit();            // hw_timers.cpp
uint8_t debouncedInputs();      // bit0 = door open, bit1 = PIR motion
// Beam samples from the Timer1 strobe ISR (ring buffer). Bits:
constexpr uint8_t BEAM_S_BURST = 0x01;   // burst check: was the receiver active during the burst?
constexpr uint8_t BEAM_S_SEEN  = 0x02;   // receiver was active
constexpr uint8_t BEAM_S_REF   = 0x04;   // reference check in the silent part of the frame
bool beamPopSample(uint8_t &sample);
uint32_t beamRingOverflows();

void thermalInit();             // thermal.cpp

void beamTask(void *);          // beam.cpp
void zoneTask(void *);          // zones.cpp
void thermalTask(void *);       // thermal.cpp
void alarmFsmTask(void *);      // alarm_fsm.cpp
void rfidTask(void *);          // rfid.cpp
void uiTask(void *);            // ui.cpp
void bleTask(void *);           // ble_link.cpp
