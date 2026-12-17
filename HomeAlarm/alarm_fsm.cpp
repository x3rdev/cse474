// =============================================================================
// alarm_fsm.cpp  -  AlarmFSM: the 50 Hz alarm state machine (core 1).
//
// Period  : 50 Hz (PeriodicTimer -> xTaskDelayUntil), the system's hub.
// Each run:
//   1. drain zoneEventQ (from core 0) and authQ without blocking
//   2. check the exit / entry delay timeouts
//   3. drive the outputs: siren tone (LEDC), ALARM LED, ARMED LED
//   4. publish the snapshot (g_stateMutex) and notifications (notifyQ -> BLE)
//
// States: DISARMED -> EXIT_DELAY -> ARMED -> ENTRY_DELAY -> ALARM
//   DISARMED    good card              -> EXIT_DELAY (refused if the beam is blocked)
//   EXIT_DELAY  good card              -> DISARMED (cancel); timeout -> ARMED
//   ARMED       door                   -> ENTRY_DELAY
//               beam / PIR             -> ALARM (instant zones)
//   ENTRY_DELAY timeout                -> ALARM;  beam/PIR ignored (follower)
//   any armed   good card              -> DISARMED
//               BLE "DISARM <pin>"     -> DISARMED (3 bad PINs -> ALARM)
//   any         heat                   -> ALARM (24-hour zone)
// All delays use millis() deadlines, so they stay correct if FSM_HZ changes;
// only the reaction latency (one period) changes.
// Overrun: xTaskDelayUntil reports a missed deadline -> counted by 't'.
// =============================================================================
#include "shared.h"
#include "stats.h"

static AlarmState s_state = ST_DISARMED;
static uint8_t  s_zoneMask = 0;          // zones currently tripped
static uint8_t  s_faultMask = 0;         // zones reporting a sensor fault
static uint8_t  s_alarmZone = ZONE_COUNT;
static uint32_t s_deadlineMs = 0;        // end of exit or entry delay
static uint8_t  s_badPins = 0;
static uint32_t s_alarmStartMs = 0;
static uint32_t s_chirpUntilMs = 0;
static uint32_t s_chirpHz = 0;
static uint32_t s_toneHz = 0;            // what the buzzer is playing now

static void chirp(uint32_t hz, uint32_t ms) {
  s_chirpHz = hz;
  s_chirpUntilMs = millis() + ms;
}

static void notify(uint8_t kind, uint8_t zone) {
  NotifyMsg m = { kind, (uint8_t)s_state, zone, esp_timer_get_time() };
  queueSendOverwriteOldest(notifyQ, &m, QI_NOTIFY);
}

static void enterState(AlarmState next, uint8_t zone = ZONE_COUNT) {
  if (next == s_state) return;
  uint32_t now = millis();
  s_state = next;
  switch (next) {
    case ST_DISARMED:
      g_armed = false;
      s_badPins = 0;
      s_alarmZone = ZONE_COUNT;
      logEvent("DISARMED");
      break;
    case ST_EXIT_DELAY:
      s_deadlineMs = now + EXIT_DELAY_S * 1000UL;
      logEvent("ARMING %ds", EXIT_DELAY_S);
      break;
    case ST_ARMED:
      g_armed = true;
      logEvent("ARMED");
      break;
    case ST_ENTRY_DELAY:
      s_deadlineMs = now + ENTRY_DELAY_S * 1000UL;
      logEvent("ENTRY %ds-TAP CARD", ENTRY_DELAY_S);
      break;
    case ST_ALARM:
      g_armed = true;
      s_alarmZone = zone;
      s_alarmStartMs = now;
      logEvent("ALARM %s", zone < ZONE_COUNT ? ZONE_NAMES[zone] : "BAD PIN");
      notify(NOTE_ALARM, zone);
      break;
  }
  notify(NOTE_STATE, zone);
}

// ---------------------------------------------------------------------------
static void handleZone(const ZoneEvent &e) {
  if (e.zone >= ZONE_COUNT) return;
  uint8_t bit = 1 << e.zone;
  if (e.type == ZEVT_FAULT) {
    s_faultMask |= bit;
    logEvent("%s FAULT", ZONE_NAMES[e.zone]);
    return;
  }
  if (e.type == ZEVT_CLEAR) {
    s_zoneMask &= ~bit;
    if (s_faultMask & bit) { s_faultMask &= ~bit; logEvent("%s OK", ZONE_NAMES[e.zone]); }
    return;
  }

  // TRIP
  s_zoneMask |= bit;
  if (e.zone == ZONE_HEAT) logEvent("HEAT %.1fC", e.value / 10.0f);
  else                     logEvent("%s TRIP", ZONE_NAMES[e.zone]);

  if (e.zone == ZONE_HEAT) {                      // 24-hour zone
    if (s_state != ST_ALARM) enterState(ST_ALARM, ZONE_HEAT);
    return;
  }
  if (s_state == ST_ARMED) {
    if (e.zone == ZONE_DOOR) enterState(ST_ENTRY_DELAY, ZONE_DOOR);
    else                     enterState(ST_ALARM, e.zone);     // beam, PIR: instant
  }
}

static void badPin() {
  s_badPins++;
  logEvent("BAD PIN %d/%d", s_badPins, MAX_BAD_PINS);
  chirp(300, 400);
  if (s_badPins >= MAX_BAD_PINS && (s_state == ST_ARMED || s_state == ST_ENTRY_DELAY))
    enterState(ST_ALARM, ZONE_COUNT);
}

static bool beamBlocksArming() {
#if ARM_REQUIRES_CLEAR_BEAM
  return (s_zoneMask | s_faultMask) & (1 << ZONE_BEAM);
#else
  return false;
#endif
}

static void handleAuth(const AuthMsg &a) {
  switch (a.kind) {
    case AUTH_CARD_BAD:
      logEvent("CARD BAD %s", a.data);
      chirp(300, 300);
      break;

    case AUTH_CARD_OK:
      chirp(2000, 80);
      if (s_state == ST_DISARMED) {
        if (beamBlocksArming()) { logEvent("BEAM BLOCKED-NO ARM"); chirp(300, 300); break; }
        enterState(ST_EXIT_DELAY);
      } else if (s_state == ST_EXIT_DELAY) {
        logEvent("ARM CANCELLED");
        enterState(ST_DISARMED);
      } else {                               // armed / entry / alarm: the card disarms
        enterState(ST_DISARMED);
      }
      break;

    case AUTH_BLE_ARM:
      logEvent("BLE ARM");
      if (s_state != ST_DISARMED) break;
      if (beamBlocksArming()) { logEvent("BEAM BLOCKED-NO ARM"); break; }
      enterState(ST_EXIT_DELAY);
      break;

    case AUTH_BLE_DISARM:
      if (s_state == ST_DISARMED) break;
      // The phone is the "something you have"; the PIN is still required.
      if (strcmp(a.data, ALARM_PIN) == 0) { logEvent("BLE DISARM"); enterState(ST_DISARMED); }
      else badPin();
      break;
  }
}

// ---------------------------------------------------------------------------
static void setTone(uint32_t hz) {
  if (hz == s_toneHz) return;      // only touch LEDC when the pitch changes
  s_toneHz = hz;
  ledcWriteTone(PIN_BUZZER, hz);   // 0 = silent
}

static void driveOutputs(uint32_t now) {
  // --- siren / beeps ---
  uint32_t hz = 0;
  if (s_state == ST_ALARM && now - s_alarmStartMs < SIREN_MAX_S * 1000UL) {
    // rising/falling sweep 700 -> 1600 -> 700 Hz once per second (50 steps/s)
    float ph = (now % 1000) / 1000.0f;
    float tri = ph < 0.5f ? ph * 2 : (1 - ph) * 2;
    hz = 700 + (uint32_t)(900 * tri);
    hz -= hz % 10;
  } else if (s_state == ST_ENTRY_DELAY) {
    hz = (now % 500) < 120 ? 2500 : 0;      // fast warning beeps
  } else if (s_state == ST_EXIT_DELAY) {
    hz = (now % 1000) < 60 ? 2000 : 0;      // one chirp per second
  }
  if (now < s_chirpUntilMs) hz = s_chirpHz; // card feedback wins
  setTone(hz);

  // --- ALARM LED: 4 Hz blink = ALARM, steady = some zone tripped, 1 Hz blink = sensor fault ---
  bool blink1 = (now % 1000) < 500, blink2 = (now % 500) < 250, blink4 = (now % 250) < 125;
  bool alarmLed = false;
  if (s_state == ST_ALARM)  alarmLed = blink4;
  else if (s_zoneMask)      alarmLed = true;
  else if (s_faultMask)     alarmLed = blink1;
  digitalWrite(PIN_LED_ALARM, alarmLed);

  // --- armed LED ---
  bool armedLed = false;
  switch (s_state) {
    case ST_DISARMED:    armedLed = false; break;
    case ST_EXIT_DELAY:  armedLed = blink2; break;
    case ST_ARMED:       armedLed = true; break;
    case ST_ENTRY_DELAY: armedLed = blink4; break;
    case ST_ALARM:       armedLed = true; break;
  }
  digitalWrite(PIN_LED_ARMED, armedLed);
  // (the exit / entry countdown is shown on the LCD by UiTask, from g_snapshot)
}

// ---------------------------------------------------------------------------
void alarmFsmTask(void *) {
  pinMode(PIN_LED_ALARM, OUTPUT);
  pinMode(PIN_LED_ARMED, OUTPUT);
  // (buzzer LEDC channel is attached in setup(), before any task starts)

  timingInit(g_timingFsm, "AlarmFSM", FSM_HZ);
  PeriodicTimer period;
  period.begin(FSM_HZ);

  for (;;) {
    if (!period.wait()) timingAddOverrun(g_timingFsm);   // deadline already passed
    timingBegin(g_timingFsm);
    uint32_t now = millis();

    // 1. inputs (bounded so one burst cannot stretch a run)
    ZoneEvent ze;
    for (int i = 0; i < 16 && xQueueReceive(zoneEventQ, &ze, 0) == pdTRUE; i++) handleZone(ze);
    AuthMsg am;
    for (int i = 0; i < 8 && xQueueReceive(authQ, &am, 0) == pdTRUE; i++) handleAuth(am);

    // 2. timeouts
    if (s_state == ST_EXIT_DELAY && (int32_t)(now - s_deadlineMs) >= 0) enterState(ST_ARMED);
    if (s_state == ST_ENTRY_DELAY && (int32_t)(now - s_deadlineMs) >= 0) enterState(ST_ALARM, ZONE_DOOR);

    // 3. outputs
    driveOutputs(now);

    // 4. snapshot for UiTask / BleTask; never block the 50 Hz loop on it
    if (xSemaphoreTake(g_stateMutex, 0) == pdTRUE) {
      g_snapshot.state = s_state;
      g_snapshot.zoneMask = s_zoneMask;
      g_snapshot.alarmZone = s_alarmZone;
      g_snapshot.countdown = (s_state == ST_EXIT_DELAY || s_state == ST_ENTRY_DELAY) && s_deadlineMs > now
                               ? (s_deadlineMs - now + 999) / 1000 : 0;
      xSemaphoreGive(g_stateMutex);
    }
    
    timingEnd(g_timingFsm);
  }
}
