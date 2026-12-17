// =============================================================================
// hw_timers.cpp  -  the three ESP32 general-purpose hardware timers and ISRs.
//
//   Timer0  128 Hz : beam slot start. At slot 0 of every BEAM_FRAME_SLOTS-slot
//                    frame it switches the IR LED's 38 kHz carrier on.
//   Timer1  128 Hz : sample strobe, phase-locked BEAM_STROBE_US after Timer0.
//                    Reads the IR receiver; in slot 1 it ends the burst (so a
//                    burst lasts one slot + 0.6 ms = 8.4 ms, like a TV remote's
//                    9 ms leader). Stores one sample per slot in a ring buffer
//                    and wakes BeamTask.
//   Frame of 8 slots (62.5 ms):
//     slot 0  carrier on ........ strobe: early sample
//     slot 1  .................... strobe: late sample, carrier off -> BURST sample
//     slot 4  (silent) ........... strobe: REFERENCE sample
//   The receiver's gain control suppresses steady trains of short bursts, but
//   it passes a remote-like long burst followed by a long silence.
//   Timer2    1 kHz: debounces the door button and the PIR output (a change is
//                    accepted only after DEBOUNCE_MS identical samples), then
//                    notifies ZoneTask with the bits that changed
//
// All three count the same 128 kHz tick (80 MHz / 625). Timer1's counter is
// preloaded so it always fires a fixed 76 ticks (~0.6 ms) after Timer0; both
// run from one clock, so that offset never drifts.
// ISRs stay short: no printing, no blocking calls.
// =============================================================================
#include "shared.h"

static hw_timer_t *s_tBurst  = nullptr;
static hw_timer_t *s_tStrobe = nullptr;
static hw_timer_t *s_tDeb    = nullptr;

// ---------------------------------------------------------------------------
// Beam sample ring buffer: single producer (Timer1 ISR), single consumer
// (BeamTask). Index counters only ever increase; 32-bit writes are atomic.
// ---------------------------------------------------------------------------
static constexpr uint32_t RING = 64;
static volatile uint8_t  s_ring[RING];
static volatile uint32_t s_head = 0;       // written by the ISR
static volatile uint32_t s_tail = 0;       // written by BeamTask
static volatile uint32_t s_ringOverflows = 0;
static volatile uint32_t s_slot = 0;       // Timer0 -> Timer1: position in the frame

bool beamPopSample(uint8_t &sample) {
  uint32_t t = s_tail;
  if (t == s_head) return false;
  sample = s_ring[t % RING];
  s_tail = t + 1;
  return true;
}
uint32_t beamRingOverflows() { return s_ringOverflows; }

// ---------------------------------------------------------------------------
// Debounced inputs (written only by the Timer2 ISR)
// ---------------------------------------------------------------------------
static volatile uint8_t s_debounced = 0;      // bit0 door open, bit1 PIR motion
uint8_t debouncedInputs() { return s_debounced; }

// ---------------------------------------------------------------------------
// Timer0: start of a beam slot
// ---------------------------------------------------------------------------
static void ARDUINO_ISR_ATTR onBurstTimer() {
  uint32_t slot = (s_slot + 1) % BEAM_FRAME_SLOTS;
  if (slot == 0) ledcWrite(PIN_IR_LED, IR_DUTY);   // 38 kHz carrier on: start of the burst
  s_slot = slot;
}

// ---------------------------------------------------------------------------
// Timer1: sample strobe, BEAM_STROBE_US after Timer0
// ---------------------------------------------------------------------------
static void ARDUINO_ISR_ATTR onStrobeTimer() {
  static bool early = false;
  uint32_t slot = s_slot;
  bool seen = digitalRead(PIN_IR_RX) == LOW;      // receiver output is active low
  uint8_t sample = 0;
  if (slot == 0) {
    early = seen;                                  // 0.6 ms into the burst
  } else if (slot == 1) {
    ledcWrite(PIN_IR_LED, 0);                      // end the burst (8.4 ms long)
    sample = BEAM_S_BURST | ((early || seen) ? BEAM_S_SEEN : 0);
  } else if (slot == BEAM_FRAME_SLOTS / 2) {
    sample = BEAM_S_REF | (seen ? BEAM_S_SEEN : 0); // silent: should be inactive
  }
  uint32_t h = s_head;
  if (h - s_tail < RING) {
    s_ring[h % RING] = sample;
    s_head = h + 1;
  } else {
    s_ringOverflows = s_ringOverflows + 1;        // BeamTask fell 64 slots behind (only this ISR writes it)
  }
  BaseType_t woke = pdFALSE;
  if (g_beamTask) vTaskNotifyGiveFromISR(g_beamTask, &woke);
  portYIELD_FROM_ISR(woke);
}

// ---------------------------------------------------------------------------
// Timer2: integrator debounce for the door button and PIR
// ---------------------------------------------------------------------------
static void ARDUINO_ISR_ATTR onDebounceTimer() {
  static uint8_t count[2] = { 0, 0 };
  const uint8_t need = DEBOUNCE_MS * DEBOUNCE_HZ / 1000;   // samples that must agree

  uint8_t raw = 0;
  if (digitalRead(PIN_DOOR_BTN) == LOW) raw |= 0x01;   // pressed = door open
  if (digitalRead(PIN_PIR) == HIGH)     raw |= 0x02;   // PIR high = motion

  uint8_t stable = s_debounced;
  uint8_t changed = 0;
  for (int i = 0; i < 2; i++) {
    uint8_t bit = 1 << i;
    if ((raw & bit) == (stable & bit)) {
      count[i] = 0;                       // agrees with stable state: reset integrator
    } else if (++count[i] >= need) {      // disagreed for DEBOUNCE_MS in a row: accept
      count[i] = 0;
      stable ^= bit;
      changed |= bit;
    }
  }
  if (changed) {
    s_debounced = stable;
    BaseType_t woke = pdFALSE;
    if (g_zoneTask) xTaskNotifyFromISR(g_zoneTask, changed, eSetBits, &woke);
    portYIELD_FROM_ISR(woke);
  }
}

// ---------------------------------------------------------------------------
static hw_timer_t *makeTimer(void (*isr)(), uint32_t hz, const char *name) {
  hw_timer_t *t = timerBegin(TIMER_BASE_HZ);
  if (!t) {
    Serial.printf("FATAL: timerBegin failed for %s\n", name);
    return nullptr;
  }
  timerAttachInterrupt(t, isr);
  timerAlarm(t, TIMER_BASE_HZ / hz, true, 0);   // auto-reload, run forever
  return t;
}

void hwTimersInit() {
  // IR LED: LEDC channel at 38 kHz, 8-bit duty, starts off
  ledcAttach(PIN_IR_LED, IR_CARRIER_HZ, 8);
  ledcWrite(PIN_IR_LED, 0);
  pinMode(PIN_IR_RX, INPUT_PULLUP);

  pinMode(PIN_DOOR_BTN, INPUT_PULLUP);
  pinMode(PIN_PIR, INPUT_PULLDOWN);

  // Seed the debounced state with the current levels so boot is not an "event".
  uint8_t raw = 0;
  if (digitalRead(PIN_DOOR_BTN) == LOW) raw |= 0x01;
  if (digitalRead(PIN_PIR) == HIGH)     raw |= 0x02;
  s_debounced = raw;

  // Timer0 + Timer1: same period, Timer1 phase-shifted BEAM_STROBE_US later.
  const uint32_t period = TIMER_BASE_HZ / BEAM_SAMPLE_HZ;                    // 1000 ticks
  const uint32_t offset = (uint32_t)((uint64_t)BEAM_STROBE_US * TIMER_BASE_HZ / 1000000);  // 76 ticks
  s_tBurst  = makeTimer(onBurstTimer, BEAM_SAMPLE_HZ, "Timer0 beam burst");
  s_tStrobe = makeTimer(onStrobeTimer, BEAM_SAMPLE_HZ, "Timer1 beam strobe");
  if (s_tBurst && s_tStrobe) {
    timerStop(s_tBurst);
    timerStop(s_tStrobe);
    timerWrite(s_tBurst, 0);
    timerWrite(s_tStrobe, period - offset);   // Timer1 reaches its alarm `offset` ticks after Timer0
    timerStart(s_tBurst);
    timerStart(s_tStrobe);
  }

  s_tDeb = makeTimer(onDebounceTimer, DEBOUNCE_HZ, "Timer2 debounce");
}
