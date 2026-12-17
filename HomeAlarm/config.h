// =============================================================================
// config.h  -  every tunable of the Home Alarm in one place.
//
// LIVE-DEMO NOTE: every task period, priority and core is a #define below, so a
// TA request ("50 -> 64 Hz", "swap priorities", "move to other core") is a
// one-line edit here, then re-flash and type 't' / 's' in the Serial Monitor.
// =============================================================================
#pragma once
#include <Arduino.h>

// ----------------------------------------------------------------------------
// Pin map  (ESP32-S3-DevKitC-1).  See PINMAP.md for wiring notes.
// Avoided: 0 (BOOT), 19/20 (USB), 26-32 (flash), 33-37 (octal PSRAM),
//          43/44 (UART0 = Serial over the "UART" USB port).
// Also left alone: strapping pins 3, 45, 46.
// ----------------------------------------------------------------------------
#define PIN_IR_LED       2    // IR LED of the tripwire (38 kHz LEDC carrier, burst-gated)
#define PIN_IR_RX        4    // IR receiver OUT of the tripwire (active low while it sees 38 kHz)
#define PIN_PIR          5    // PIR OUT (high = motion)
#define PIN_DOOR_BTN     6    // door switch button to GND (pressed = door open)
#define PIN_BUZZER       7    // passive piezo (LEDC tone)
#define PIN_I2C_SDA      8    // LCD backpack + AM2320
#define PIN_I2C_SCL      9
#define PIN_RFID_SS      10   // RC522 "SDA" pin
#define PIN_RFID_MOSI    11
#define PIN_RFID_SCK     12
#define PIN_RFID_MISO    13
#define PIN_RFID_RST     14

// Status LEDs, wired GPIO -> 220R -> LED anode, LED cathode -> GND
#define PIN_LED_ALARM    42   // fast blink = ALARM, steady = a zone is tripped, slow blink = sensor fault
#define PIN_LED_ARMED    47   // off = disarmed, blink = exit/entry delay, on = armed

// ----------------------------------------------------------------------------
// Hardware timers.  All three run from the same 128 kHz tick (80 MHz APB / 625).
//   Timer0  BEAM_SAMPLE_HZ : beam slot start; starts an IR burst once per frame
//   Timer1  BEAM_SAMPLE_HZ : fires BEAM_STROBE_US after Timer0 (phase-locked):
//                            samples the receiver, ends the burst, wakes BeamTask
//   Timer2  DEBOUNCE_HZ    : door button / PIR debounce
// ----------------------------------------------------------------------------
#define TIMER_BASE_HZ    128000
#define BEAM_SAMPLE_HZ   128      // beam slots per second (requirement: 32/64/128 Hz task)
#define DEBOUNCE_HZ      1000
#define DEBOUNCE_MS      20       // input must be stable this long (at 1 kHz = 20 samples)

// ----------------------------------------------------------------------------
// Tasks: rate, priority (higher = more urgent), core.
// ----------------------------------------------------------------------------
#define FSM_HZ           50       // AlarmFSM  (requirement: 50 Hz task)
#define RFID_HZ          10
#define UI_HZ            5
#define THERMAL_PERIOD_MS 2000    // AM2320 needs >= 2 s between reads
#define BLE_STATUS_MS    500

#define PRIO_BEAM        6
#define PRIO_FSM         5
#define PRIO_ZONE        4
#define PRIO_RFID        3
#define PRIO_UI          2
#define PRIO_THERMAL     2
#define PRIO_BLE         1

#define CORE_BEAM        0
#define CORE_ZONE        0
#define CORE_THERMAL     0
#define CORE_BLE         0
#define CORE_FSM         1
#define CORE_RFID        1
#define CORE_UI          1

// Deliberate overrun hooks for the demo (busy-wait added to every run, in us).
#define BUSY_WAIT_US_BEAM 0
#define BUSY_WAIT_US_FSM  0

// ----------------------------------------------------------------------------
// IR tripwire
// The receiver (VS1838B-type) only reacts to IR flickering at 38 kHz, so room
// light cannot trip or fool it. Its automatic gain control also suppresses
// steady, repetitive short bursts (it treats them like lamp noise), so the beam
// imitates a TV remote instead: one ~8.4 ms burst (like an NEC leader, 9 ms)
// per frame of BEAM_FRAME_SLOTS slots, then silence. One sample in the silent
// part of each frame is the reference.
// ----------------------------------------------------------------------------
#define IR_CARRIER_HZ        38000
#define IR_DUTY              128   // carrier duty while a burst is on (of 255). Lower = shorter range
#define BEAM_STROBE_US       600   // Timer1 fires this long after Timer0
#define BEAM_FRAME_SLOTS     8     // one burst per 8 slots = every 62.5 ms. Try 16 if hits stay low
#define BEAM_BLOCK_TICKS     32    // decision block: 32 slots = 0.25 s (4 bursts + 4 references)
#define BEAM_TRIP_PCT        25    // < 25% of bursts seen -> blocked
#define BEAM_CLEAR_PCT       70    // >= 70% of bursts seen -> clear (hysteresis)
#define BEAM_CONFIRM_BLOCKS  2     // consecutive blocks needed to change state (0.5 s)
#define BEAM_NOISE_FAULT_PCT 50    // receiver active in > 50% of reference slots -> interference fault
#define BEAM_STARTUP_BLOCKS  8     // no burst seen in the first 2 s -> "beam not seen" fault
#define ARM_REQUIRES_CLEAR_BEAM 1  // 1 = refuse to arm while the beam is blocked or faulted

// ----------------------------------------------------------------------------
// Heat zone (AM2320)
// ----------------------------------------------------------------------------
#define HEAT_ABS_C              40.0f // absolute limit, any state
#define HEAT_RATE_DISARMED      6.0f  // C per minute, rate-of-rise limit when disarmed
#define HEAT_RATE_ARMED         4.0f  // tighter while armed (house is empty)
#define HEAT_SLOPE_SAMPLES      8     // samples in the slope fit (8 x 2 s = 16 s)

// ----------------------------------------------------------------------------
// Alarm behaviour
// ----------------------------------------------------------------------------
#define EXIT_DELAY_S        10
#define ENTRY_DELAY_S       20
#define SIREN_MAX_S         60    // siren goes quiet after this (state stays ALARM)
#define ALARM_PIN           "1234" // required by the BLE "DISARM <pin>" command
#define MAX_BAD_PINS        3     // while armed/entry: this many bad BLE PINs -> ALARM
#define RFID_REPEAT_MS      1500  // same card ignored for this long (card debounce)

// Authorized card UIDs (uppercase hex, no spaces). Tap an unknown card: the
// serial log prints "CARD BAD <uid>" -> paste that UID here.
static const char *const AUTHORIZED_UIDS[] = {
  "DEADBEEF",
  "01020304",
  "5A6F8D02" //card
  "E3DDA22C" // fob 
  "04873912F218" // ryan home fob
  "04603C4A1C18" // nicolae husky
  "041F979A1875" // ryan husky
};

// ----------------------------------------------------------------------------
// LCD
// ----------------------------------------------------------------------------
#define LCD_I2C_ADDR     0x27     // try 0x3F if the screen stays blank
#define LCD_COLS         16
#define LCD_ROWS         2

// ----------------------------------------------------------------------------
// BLE (LightBlue)
// ----------------------------------------------------------------------------
#define BLE_DEVICE_NAME  "HomeAlarm"
#define BLE_SERVICE_UUID "6e1a0001-4b2c-4f6a-9a3e-0c1f00a1a1a1"
#define BLE_STATUS_UUID  "6e1a0002-4b2c-4f6a-9a3e-0c1f00a1a1a1"
#define BLE_ALERT_UUID   "6e1a0003-4b2c-4f6a-9a3e-0c1f00a1a1a1"
#define BLE_CMD_UUID     "6e1a0004-4b2c-4f6a-9a3e-0c1f00a1a1a1"

// ----------------------------------------------------------------------------
// Compile-time sanity checks (catch a bad live edit before flashing).
// ----------------------------------------------------------------------------
static_assert(TIMER_BASE_HZ % BEAM_SAMPLE_HZ == 0, "BEAM_SAMPLE_HZ must divide TIMER_BASE_HZ");
static_assert(TIMER_BASE_HZ % DEBOUNCE_HZ == 0, "DEBOUNCE_HZ must divide TIMER_BASE_HZ");
static_assert(BEAM_STROBE_US * 2 < 1000000 / BEAM_SAMPLE_HZ, "strobe must sit early in a beam slot");
static_assert(BEAM_FRAME_SLOTS >= 4, "a frame needs a burst (2 slots) plus silence");
static_assert(BEAM_BLOCK_TICKS % BEAM_FRAME_SLOTS == 0, "a block must hold whole frames");
