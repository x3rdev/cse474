// =============================================================================
// beam.cpp  -  BeamTask: 128 Hz IR tripwire (core 0).
//
// Trigger : Timer1 "sample strobe" ISR task notification, 128 Hz.
// Input   : one sample per slot from the ISR's ring buffer (most are empty):
//             BEAM_S_BURST  burst check, once per frame (62.5 ms)
//             BEAM_S_REF    reference check in the silent part of the frame
//             BEAM_S_SEEN   the receiver output was active (low)
//
// Synchronous detection: the beam is "seen" only if the receiver is active
// during the bursts AND quiet in the silent reference slots.
//   - room light, sunlight, lamps: the receiver ignores anything not at 38 kHz
//   - a constant 38 kHz source (or a TV remote) shows up in the reference slots
//     too -> reported as interference, never mistaken for a clear beam
//   - blocking the beam: the burst slots go quiet -> TRIP
// Every block of 32 slots (0.25 s, 4 bursts) gives hit% = bursts seen / sent.
//   hit% < 25 for 2 blocks -> TRIP,  hit% >= 70 for 2 blocks -> CLEAR
//
// Sends   : ZONE_BEAM TRIP / CLEAR / FAULT on zoneEventQ (to AlarmFSM, core 1).
// Overrun : samples wait in the 64-slot ring buffer, so a late run loses
//           nothing; a notification count > 1 means we were late, and is
//           counted as "missed" by 't'. Ring overflow is counted separately.
// =============================================================================
#include "shared.h"
#include "stats.h"

static void sendBeam(uint8_t type, int16_t value, bool &pending) {
  ZoneEvent e = { ZONE_BEAM, type, value, millis() };
  // If zoneEventQ is full the event is dropped and counted; 'pending' makes us
  // re-send the current beam state on the next block, so it is never lost.
  pending = !queueSendCounted(zoneEventQ, &e, QI_ZONE);
}

void beamTask(void *) {
  timingInit(g_timingBeam, "Beam", BEAM_SAMPLE_HZ);

  int k = 0, bursts = 0, hits = 0, refs = 0, noise = 0;
  uint32_t blocks = 0;

  bool everSeen = false, notSeenReported = false;
  bool jammed = false;
  bool broken = false;
  int  below = 0, above = 0;
  bool pending = false;
  uint8_t pendingType = ZEVT_CLEAR;

  for (;;) {
    // Block until the Timer1 strobe ISR gives a notification.
    uint32_t n = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
    if (n == 0) continue;                      // timers not running yet
    if (n > 1) timingAddMissed(g_timingBeam, n - 1);

    timingBegin(g_timingBeam);

    uint8_t s;
    while (beamPopSample(s)) {
      if (s & BEAM_S_BURST) { bursts++; if (s & BEAM_S_SEEN) hits++; }
      else if (s & BEAM_S_REF) { refs++; if (s & BEAM_S_SEEN) noise++; }
      if (++k < BEAM_BLOCK_TICKS) continue;

      // ---- end of a 0.25 s block: decide ----
      int hitPct   = bursts ? 100 * hits / bursts : 0;
      int noisePct = refs ? 100 * noise / refs : 0;
      g_beamHitPct = hitPct;
      g_beamNoisePct = noisePct;
      k = bursts = hits = refs = noise = 0;
      blocks++;

      // 1) another 38 kHz source is active: can't judge the beam this block
      if (noisePct > BEAM_NOISE_FAULT_PCT) {
        if (!jammed) { jammed = true; logEvent("IR INTERFERENCE"); sendBeam(ZEVT_FAULT, noisePct, pending); pendingType = ZEVT_FAULT; }
        below = above = 0;
        continue;
      }
      if (jammed) {                // interference gone: start fresh
        jammed = false;
        broken = false;
        below = above = 0;
        sendBeam(ZEVT_CLEAR, hitPct, pending);
        pendingType = ZEVT_CLEAR;
      }

      // 2) start-up: has the receiver ever seen the LED?
      if (!everSeen) {
        if (hitPct > 0) {
          everSeen = true;
          if (notSeenReported) { notSeenReported = false; sendBeam(ZEVT_CLEAR, hitPct, pending); pendingType = ZEVT_CLEAR; }
          logEvent("BEAM OK %d%%", hitPct);
        } else {
          if (blocks >= BEAM_STARTUP_BLOCKS && !notSeenReported) {
            notSeenReported = true;
            logEvent("BEAM NOT SEEN");
            sendBeam(ZEVT_FAULT, 0, pending);
            pendingType = ZEVT_FAULT;
          }
          continue;
        }
      }

      // 3) normal detection with hysteresis + confirmation
      if (hitPct < BEAM_TRIP_PCT)       { below++; above = 0; }
      else if (hitPct >= BEAM_CLEAR_PCT) { above++; below = 0; }
      else                              { below = above = 0; }

      if (!broken && below >= BEAM_CONFIRM_BLOCKS) {
        broken = true;
        pendingType = ZEVT_TRIP;
        sendBeam(ZEVT_TRIP, hitPct, pending);
      } else if (broken && above >= BEAM_CONFIRM_BLOCKS) {
        broken = false;
        pendingType = ZEVT_CLEAR;
        sendBeam(ZEVT_CLEAR, hitPct, pending);
      } else if (pending) {
        sendBeam(pendingType, hitPct, pending);   // retry a dropped report
      }
    }

    timingEnd(g_timingBeam);
  }
}
