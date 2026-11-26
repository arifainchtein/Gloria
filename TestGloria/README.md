# TestGloria

Hardware test for the **Gloria shield** (`HardwareDesign/Gloria`) on a **Valentino Build 3** base board.

It is `ValentinoTest` (Projects/ValentinoTest) with the base-board code unchanged, plus the Gloria code in the three shield hooks (`shieldSetup`, `shieldLoop`, `shieldReport`). The base-board part keeps the TPL5010 watchdog fed, reads the RTC, both INA219s, the charger status and the thermistor, and can send LoRa packets; see the ValentinoTest README for those commands.

Status: **compiles** (esp32:esp32:esp32da, core 3.3.7, 390 KB flash, 8 % RAM). **Not yet run on hardware**: the Gloria PCB has not been built, and the Valentino base code has not been run on a Build 3 board either.

## What the shield part does

| Function | Hardware | How |
|---|---|---|
| Shield 5 V rail | TPS2051 U4, ~EN on GPIO19 (LOW = on) | `Power#on` / `Power#off`. On at boot so everything can be read. |
| OLED | OLED1 1.54", SSD1309 128x64, I2C 0x3C | Adafruit_SSD1306, set up like Annabelle and Paula. Start-up screen (name large, build time, 2 s), then a status page with an RTC-time header: relay, mode, START, emergency. `OledAddr#3C` / `#3D` if the DC pad is high. |
| Sensor ADC | ADS1115 U2 at 0x49, gain +-6.144 V | Reads AIN0-AIN3 in the report |
| Config DIP + emergency | ADS1115 U1 at 0x4A (ADDR to SDA as built; the sketch also accepts 0x4B if ADDR is reworked to SCL) | AIN2 = DIP ladder raw value and volts; AIN3 = emergency sense |
| Digital inputs | Level shifters on GPIO 33, 18, 32, 23 | Levels printed in the report |
| Relay | Q3 on GPIO17 | `Relay#on` / `Relay#off`. Closes only if the emergency switch SW1 is closed. |
| Emergency switch SW1 | Coil node through R20 200k / R21 100k into U1 AIN3 | Coil node above 3 V = SW1 closed; a change is printed within 250 ms |
| START button S2 | GPIO27, R11 47k pull-up | Press and release are printed (30 ms debounce) |
| AUTO/MANUAL SW2 | GPIO5, R3 47k pull-up | Changes are printed. Which position is AUTO is decided later. |
| 1-wire probe | J6 pin 1 / GPIO23 | JP2 closed, JP4 open. Pull-up is R8 10k to V50_SW (terminal side) plus R6 4.7k to V33 (GPIO side). Probe VCC and GND from J7. `OneWire` command. |
| LEDs | 9 x WS2812B on GPIO16 | `Led#R#G#B`, `Led#off`. Brightness is capped at 128 (about 270 mA worst case; the TPS2051 is 500 mA continuous). |

## Pin and address map (shield)

| Signal | GPIO | Header | | Device | I2C address |
|---|---|---|---|---|---|
| Digital, terminal J6 pin 2 (Q1) | 32 | J1.1 | | ADS1115 U2 (sensors) | 0x49 |
| Digital, terminal J3 pin 2 (Q6) | 33 | J1.2 | | ADS1115 U1 (config, emergency) | 0x4A (or 0x4B) |
| WS2812B data | 16 | J1.3 | | OLED1 | 0x3C (0x3D if DC high) |
| Relay (Q3) | 17 | J1.4 | | | |
| START (S2) | 27 | J1.6 | | Valentino: 0x18, 0x40, 0x41, 0x48, 0x51 | |
| AUTO/MANUAL (SW2) | 5 | J4.1 | | | |
| Digital, terminal J3 pin 1 (Q7) | 18 | J4.2 | | | |
| Digital, terminal J6 pin 1 (Q2) | 23 | J4.3 | | | |
| 5 V switch ~EN | 19 | J4.4 | | | |

Analog channels on U2: J3 pin 2 = AIN0, J3 pin 1 = AIN1, J6 pin 2 = AIN2, J6 pin 1 = AIN3. GPIO33 with AIN0 and GPIO18 with AIN1 match Daffodil.

## Serial commands

115200 baud, newline terminated. All the ValentinoTest commands work (`Help`, `Status`, `Scan`, `SetTime`, `WdtStop`, `LoraTest`, `LoraEvery`); LoRa packets are sent as device "TestGloria" / "GTST". Added for the shield:

| Command | Action |
|---|---|
| `Power#on` or `Power#off` | V50_SW through the TPS2051. Off also blanks the LEDs and drives GPIO16 low first, so the data line cannot back-power the first LED. |
| `Relay#on` or `Relay#off` | GPIO17. Prints a warning if SW1 is open. |
| `Led#R#G#B` or `Led#off` | All nine LEDs, 0-255 each. |
| `OledAddr#3C` or `OledAddr#3D` | Set the OLED address and re-initialise it |
| `OledTest` | Redraw the OLED |
| `OneWire` | Scan GPIO23 (J6 pin 1) for 1-wire probes (DS18B20) and print each address and temperature. Needs `Power#on`. |

`Scan` should show 0x18, 0x40, 0x41, 0x48, 0x49, 0x4A, 0x51 and the OLED at 0x3C or 0x3D.

## What to check first on the bench

1. Power the Valentino with the shield off: nothing on the shield should be warm.
2. `Scan`: all seven addresses plus the OLED. 0x3D instead of 0x3C means the DC pad is tied high; use `OledAddr#3D`.
3. `Status`: with SW1 closed the coil node should read about 5 V (U1 AIN3 about 1.67 V); open SW1 and the line `Emergency switch SW1: OPEN` appears.
4. `Relay#on` with SW1 closed: the relay clicks. Open SW1: it drops, and the report warns that GPIO17 is high but the relay is not closed.
5. `Power#off`: measure the shield's current from V50. With V50_SW off it should be close to nothing (the emergency divider draws about 17 uA).
6. Config DIP: set each position and write down `config raw`. The ladder pull-up is now 5 V (V50_SW), so Daffodil's thresholds do not apply. Build the table from these readings.
7. Sensors: with a jumper on the digital side the level should follow the input; on the analog side the U2 volts should follow it, up to the supply (5 V).
8. 1-wire: probe on J6 pin 1, VCC and GND on J7, JP2 closed, JP4 open; `OneWire` should list the probe and a sensible temperature.
9. LEDs: `Led#40#0#0` with 9 LEDs; check the supply current stays well under 500 mA.

## Requirements

Everything in the ValentinoTest README, plus:

| Library | Source |
|---|---|
| Adafruit SSD1306, Adafruit GFX | Library Manager (already in the sketchbook, used by Annabelle) |
| FastLED | Library Manager (already in the sketchbook, used by Daffodil and Langley). The sketchbook's Adafruit_NeoPixel has no ESP32 support. |
| OneWire, DallasTemperature | Library Manager (for the `OneWire` command) |

`DigitalStablesEsp32Lib` compiles every `.cpp` it contains, so a build needs all of its own dependencies (ESPAsyncWebServer, AsyncTCP, ArduinoJson, DallasTemperature, OneWire, TM1637 and a `totp.h` library) in the sketchbook, even though this sketch only uses its clock, battery and solar classes.

Build (sketch folder must be named `TestGloria`):

```
ARDUINO_DIRECTORIES_USER=/path/to/sketchbook \
  arduino-cli compile --fqbn esp32:esp32:esp32da TestGloria
```

The compile check was done on Linux in a temporary sketchbook with a reduced copy of `DigitalStablesEsp32Lib` (only the clock, battery, solar and time classes) and with `Dusk2Dawn` patched for Linux (`Math.h` -> `math.h`, two `static` qualifiers removed). Those patches are not in your libraries.

## Known limitations

- Not run on hardware. The start-up state of the shield rail, the OLED address and the config DIP values are all untested.
- The sketch cannot tell which AUTO/MANUAL position is which; it prints the pin level.
- The TPS2051 `~OC` flag is not connected, so overload is not detected.
- No deep sleep or WiFi yet. Deep sleep on this shield means `Power#off` first, GPIO16 low, and START (GPIO27) as the ext0 wake source.
