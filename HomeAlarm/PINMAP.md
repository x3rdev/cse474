# HomeAlarm pin map: ESP32-S3-DevKitC-1

The source of truth is `config.h`. If you move a wire, change the `#define` there too. The design uses 15 GPIOs (14 plus the GPIO 15 scope probe).

**Power rails:** 3V3 = the board's 3.3 V pin, 5V = the board's 5V pin (USB 5 V), GND = any G pin. Tie every GND together.

## Sensors and inputs

| Part | Part pin | ESP32-S3 | Notes |
|---|---|---|---|
| **IR LED (beam transmitter)** | anode (long leg) | **GPIO2** through **1 kΩ** | Cathode to GND. Start with 1 kΩ to limit range and reflections; use 220 Ω if the log says `BEAM NOT SEEN` |
| **IR receiver (beam receiver)** | S / OUT | **GPIO4** | Faces the IR LED across the gap, 5–20 cm away |
| | VCC (middle on most modules) | 3V3 | |
| | GND (–) | GND | |
| **PIR (HC-SR501)** | VCC | **5V** | Needs ≥ 4.5 V |
| | OUT | **GPIO5** | 3.3 V logic out, safe. Allow about 60 s warm-up after power-on |
| | GND | GND | |
| **Door button** | one side | **GPIO6** | |
| | other side | GND | Internal pull-up. Pressed = door open |
| **AM2320** (front facing you: 1 2 3 4, left to right) | 1 VDD | 3V3 | |
| | 2 SDA | **GPIO8** | Shared with the LCD |
| | 3 GND | GND | |
| | 4 SCL | **GPIO9** | Shared with the LCD |

**IR tripwire tips:**
- Slide both the IR LED and the receiver into short straws or black tubes, pointed at each other. Otherwise IR reflects off the desk and walls and leaks around a hand.
- The IR LED is invisible to your eye, but most phone cameras (often the front camera) show it as a faint purple flicker.
- Type `b` in Serial Monitor: "beam hits" should read 100% when clear and 0% when blocked.

## RFID (RC522), 3.3 V only (5 V will damage it)

| RC522 pin | ESP32-S3 |
|---|---|
| 3.3V | 3V3 |
| RST | **GPIO14** |
| GND | GND |
| IRQ | not connected |
| MISO | **GPIO13** |
| MOSI | **GPIO11** |
| SCK | **GPIO12** |
| SDA (= SS) | **GPIO10** |

## LCD 16×2 with I2C backpack

| Backpack pin | ESP32-S3 | Notes |
|---|---|---|
| GND | GND | |
| VCC | 3V3 (preferred) or 5V | See the I2C level note below |
| SDA | **GPIO8** | |
| SCL | **GPIO9** | |

**I2C level note:** most backpacks have 4.7 k pull-ups to their own VCC. With VCC = 5 V, SDA and SCL idle at 5 V, which is above the S3's rating. It usually works in practice, but the safe option is to power the backpack from **3V3** and turn the blue contrast pot until text appears. Use 5 V only if 3.3 V is unreadable. The firmware probes 0x27 and then 0x3F automatically.

The LCD also shows the exit and entry countdown (`ARMING 10s`, `ENTRY20 TAP CARD`).

## Outputs

| Part | ESP32-S3 | Wiring | Behaviour |
|---|---|---|---|
| Passive buzzer | **GPIO7** | buzzer + to GPIO7, buzzer – to GND | siren, beeps, key chirps |
| ALARM LED (red) | **GPIO42** | GPIO → 220 Ω → LED anode, cathode → GND | fast blink = alarm, steady = a zone is tripped, slow blink = sensor fault |
| ARMED LED (green) | **GPIO47** | same | off = disarmed, blink = exit/entry delay, on = armed |

## Pins not to use

- GPIO0: BOOT button.
- GPIO3, 45 and 46: strapping pins.
- GPIO19/20: native USB.
- GPIO26–37: flash and PSRAM.
- GPIO43/44: UART0. This is the serial port the firmware prints to.
- Spare GPIOs, if you need one: 1, 16–18, 21, 38–41, 48 (GPIO 15 is the AlarmFSM scope probe, `PIN_DBG_FSM`: toggles once per AlarmFSM run). The onboard RGB LED sits on GPIO48 (board v1.0) or GPIO38 (v1.1), so avoid those two.

## Arduino IDE settings

- Board: **ESP32S3 Dev Module** (esp32 core 3.3.x).
- Plug the USB cable into the port labelled **UART** (or COM). With the default *USB CDC On Boot: Disabled*, `Serial` comes out there.
- Serial Monitor: **115200** baud. Type `h` for the list of commands.
- Libraries: **MFRC522** 1.4.12 and **LiquidCrystal I2C** 1.1.2. BLE, Wire and SPI come with the core.
