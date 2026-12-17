// =============================================================================
// zones.cpp  -  ZoneTask: door switch and PIR motion (core 0).
//
// Trigger : task notification from the Timer2 debounce ISR, carrying a bit
//           mask of which inputs changed (event-driven, no polling).
// Sends   : ZONE_DOOR / ZONE_PIR TRIP or CLEAR on zoneEventQ.
// Full queue: the event is dropped and counted (g_queueDrops[QI_ZONE]).
// =============================================================================
#include "shared.h"

void zoneTask(void *) {
  for (;;) {
    uint32_t changed = 0;
    // Block until the debounce ISR reports a change (clear all bits on exit).
    xTaskNotifyWait(0, UINT32_MAX, &changed, portMAX_DELAY);

    uint8_t now = debouncedInputs();
    if (changed & 0x01) {
      ZoneEvent e = { ZONE_DOOR, (uint8_t)((now & 0x01) ? ZEVT_TRIP : ZEVT_CLEAR), 0, millis() };
      queueSendCounted(zoneEventQ, &e, QI_ZONE);
    }
    if (changed & 0x02) {
      ZoneEvent e = { ZONE_PIR, (uint8_t)((now & 0x02) ? ZEVT_TRIP : ZEVT_CLEAR), 0, millis() };
      queueSendCounted(zoneEventQ, &e, QI_ZONE);
    }
  }
}
