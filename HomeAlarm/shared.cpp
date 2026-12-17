// =============================================================================
// shared.cpp  -  definitions of the shared objects declared in shared.h
// =============================================================================
#include "shared.h"
#include <stdarg.h>

const char *const ZONE_NAMES[ZONE_COUNT] = { "DOOR", "BEAM", "PIR", "HEAT" };
const char *const STATE_NAMES[] = { "DISARMED", "EXIT DELAY", "ARMED", "ENTRY DELAY", "ALARM" };

QueueHandle_t zoneEventQ = nullptr;
QueueHandle_t authQ      = nullptr;
QueueHandle_t logQ       = nullptr;
QueueHandle_t notifyQ    = nullptr;

SemaphoreHandle_t g_i2cMutex   = nullptr;
SemaphoreHandle_t g_stateMutex = nullptr;

TaskHandle_t g_beamTask = nullptr;
TaskHandle_t g_zoneTask = nullptr;

AlarmSnapshot g_snapshot = { ST_DISARMED, 0, ZONE_COUNT, 0 };

uint32_t g_queueDrops[QI_COUNT] = { 0 };

volatile bool    g_armed         = false;
volatile int     g_beamHitPct    = 0;
volatile int     g_beamNoisePct  = 0;
volatile float   g_tempC         = NAN;
volatile float   g_tempRate      = 0;
volatile bool    g_bleConnected  = false;

bool queueSendCounted(QueueHandle_t q, const void *item, QueueIdx idx) {
  if (xQueueSend(q, item, 0) == pdTRUE) return true;   // timeout 0: never block the producer
  countDrop(idx);                                  // full -> drop newest, count it
  return false;
}

void queueSendOverwriteOldest(QueueHandle_t q, const void *item, QueueIdx idx) {
  if (xQueueSend(q, item, 0) == pdTRUE) return;
  // Full: throw away the oldest entry and retry once.
  uint8_t scratch[sizeof(NotifyMsg)];
  xQueueReceive(q, scratch, 0);
  countDrop(idx);
  xQueueSend(q, item, 0);
}

void logEvent(const char *fmt, ...) {
  LogMsg m;
  m.tMs = millis();
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m.text, sizeof(m.text), fmt, ap);
  va_end(ap);
  queueSendCounted(logQ, &m, QI_LOG);
}
