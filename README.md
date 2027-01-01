# Gloria

The Gloria firmware (`Gloria.ino`, in this folder - the factory builds the repo from it) and test code for the **Gloria shield**, which plugs into a **Valentino Build 3** base board. The hardware design (KiCad 9) is in `HardwareDesign/Gloria`.

| Folder | What |
|---|---|
| `TestRain485/` | RS485 test: finds a Modbus sensor (rain, soil) through the Clipsall RS485 board and prints its registers. `Baud#4800` for sensors that are not 9600. |
| `TestGloria/` | Hardware test sketch: `ValentinoTest` plus the shield (OLED, LEDs, relay, sensors, switches). See `TestGloria/README.md`. |
| `Gloria.ino` (this folder) | The Gloria firmware. Langley.ino (v19) with the fence parts removed and the Gloria shield added, plus the pump: a user-written rule for AUTO (see `GloriaPumpRule.h`), set on the web page (P) or with `SetPumpRule`. Build like Langley: board ESP32 Dev Module (esp32da), Flash Size 8MB, the sketch's own `partitions.csv`. Edit the web page in `web/`; `build_web.py` packs it into one gzipped `data/index.html.gz` (as Daffodil), `uploadData.sh` builds and flashes it. A factory release runs `build_web.py` itself. |

## What the shield has

- 9 x WS2812B LEDs on GPIO16
- 1.54" SSD1309 OLED (I2C)
- Relay (Q3 on GPIO17) in series with an emergency slide switch SW1: the relay only closes when SW1 is closed and GPIO17 is high
- Relay contacts on the 3-pin terminal J5: pin 1 NO, pin 2 COM, pin 3 NC (silkscreen "NO  COM  NC"). It is a dry contact meant for the float-switch input of a solar pump controller; it carries only the controller's sense current. Use the pair that stops the pump when the relay is off (GPIO17 low, SW1 in the emergency position, or the shield unpowered):
  - Controller stops the pump when the float terminals are **joined** (for example the Sunpump tested on 2026-10-26: open = runs, joined = stops): use **NC + COM**.
  - Controller stops the pump when the float terminals are **open**: use **NO + COM**.
  - With either pair, GPIO17 high = relay on = pump allowed to run. A broken cable to the controller reads as "open", so with an NC-type controller like the Sunpump it lets the pump run.
- Four sensor channels on terminals J3 and J6. Each has a level-shifted digital input and a jumper-selected analog input through ADS1115 U2
- Config DIP switch and emergency-switch sense through ADS1115 U1
  - DIP scheme, as Daffodil: switches 1-4 pick the function, switch 5 = `usingSolarPower`. Written 12345, so `00001` = solar on. `0000x` = flow meter (GPIO23) + RS485 rain sensor (TX 32, DE 18, RX 33). Read once at boot.
  - Rev 1 reads the resistor ladder (U1 AIN2) and picks the closest of 32 reference values. To measure this board's values, send `SweepConfig`, set each position it asks for and send `Next` (`SweepConfig#back` redoes one, `#stop` abandons, `#clear` deletes the saved table). The table is saved on the unit and printed ready to paste into `CSW_DEFAULT_TABLE`. Sweep with the battery attached.
  - Rev 2 plan: replace the ladder with an MCP23008 at 0x20 (3V3, A0-A2 to GND). GP0-GP4 = switches 1-5 to GND (internal pull-ups, no resistors), GP5 = SW1 sense (coil node through a divider to about 3.3 V), GP6/GP7 spare. The firmware uses it when it answers at 0x20, and then U1 is not needed.
- START button S2 and AUTO/MANUAL slide switch SW2
- TPS2051 load switch (U4) that turns the OLED and LED rail (`V50_SW`) on and off from GPIO19. The sensor side stays on `V50`

## Header pins

Shield **J1** mates with Valentino **J3** (left). Shield **J4** mates with Valentino **J4** (right). The two headers are shown side by side, pin 1 at the top.

| Pin | J1 (Valentino J3) | Where it goes on the shield | | J4 (Valentino J4) | Where it goes on the shield |
|---|---|---|---|---|---|
| 1 | GPIO32 | Q1, digital input of terminal J6 pin 2 (analog is AIN2 on U2 through JP3) | | GPIO5 | SW2 AUTO/MANUAL switch (R3 47k pull-up) |
| 2 | GPIO33 | Q6, digital input of terminal J3 pin 2 (analog is AIN0 on U2 through JP8) | | GPIO18 | Q7, digital input of terminal J3 pin 1 (analog is AIN1 on U2 through JP7) |
| 3 | GPIO16 | WS2812B LED chain data, through R9 330 | | GPIO23 | Q2, digital input of terminal J6 pin 1 (analog is AIN3 on U2 through JP4). Can also be a 1-wire bus, see below |
| 4 | GPIO17 | Relay driver Q3, through R18 | | GPIO19 | U4 TPS2051 enable, active HIGH in practice although the symbol says ~EN (HIGH = OLED and LEDs on, R17 10k pull-up to V33) |
| 5 | V33 | 3.3 V from Valentino | | SDA | I2C SDA: ADS1115 U1 and U2, OLED |
| 6 | GPIO27 | START button S2 (R11 47k pull-up) | | SCL | I2C SCL: ADS1115 U1 and U2, OLED |
| 7 | NC | Not connected (VDD on Valentino J3) | | V33 | 3.3 V from Valentino |
| 8 | NC | Not connected (VDD on Valentino J3) | | V50 | 5 V from Valentino: U4 input, SW1 and the relay coil, sensor terminal J7, both ADS1115 |
| 9 | GND | Ground | | GND | Ground |
| 10 | GND | Ground | | GND | Ground |

All nine usable GPIOs are in use. GPIO25/26 (the TPL5010 watchdog) and GPIO21/22 (I2C) belong to the Valentino.

## Power rails

| Rail | Source | Feeds |
|---|---|---|
| `V50` | Valentino 5 V (J4 pin 8), always on | TPS2051 input and its 100 nF cap C2, emergency switch SW1, relay coil, sensor supply terminal J7, both ADS1115 (U1, U2, including U2 ADDR), the sensor pull-ups R4/R7/R8/R10, config ladder pull-up R12 |
| `V50_SW` | TPS2051 output, switched by GPIO19 | The 9 WS2812B LEDs and OLED1 only |
| `V33` | Valentino 3.3 V | Level-shifter gates, pull-ups on the ESP32 side |

GPIO19 only switches the display and LEDs, so the OLED can be turned off at night while the sensors keep working. The ADS1115 chips answer on I2C whatever GPIO19 is. The sensors on J7 are powered whenever the Valentino 5 V is, and firmware can't switch them off.

## I2C devices

Everything on the bus once the shield is fitted, in address order. Reference designators are from each board's own schematic, so U1, U2 and U3 on the shield are not the same parts as U3 on the Valentino.

| Address | Device | Board | What it does |
|---|---|---|---|
| 0x18 | MCP9808 (U11) | Valentino | Board temperature |
| 0x3C | SSD1309 OLED (OLED1) | Gloria | Display. 0x3D if the DC pad is high; not confirmed from the datasheet |
| 0x40 | INA219 (U8) | Valentino | Solar input current |
| 0x41 | INA219 (U9) | Valentino | Battery current |
| 0x48 | ADS1115 (U10) | Valentino | Analog inputs on the base board |
| 0x49 | ADS1115 (U2) | Gloria | Sensors AIN0-AIN3 (ADDR to VDD) |
| 0x4A | ADS1115 (U1) | Gloria | Config DIP on AIN2, emergency-switch sense on AIN3 (ADDR to SDA) |
| 0x51 | PCF8563 (U3) | Valentino | Real-time clock |

The Valentino rows come from the `ValentinoTest` / `TestGloria` sketch defines. Both Gloria ADS1115 chips are on the always-on `V50`. The OLED is on `V50_SW`, so it only answers when GPIO19 is HIGH. On board 2, U1 and U2 also did not answer at boot until `V50_SW` was on (2026-11-27), so the firmware switches the rail on before looking for them.

## Sensor terminals

| Terminal pin | GPIO | Digital path | Analog path |
|---|---|---|---|
| J3 pin 2 | 33 | JP5, Q6, R1 | JP8, U2 AIN0 |
| J3 pin 1 | 18 | JP6, Q7, R2 | JP7, U2 AIN1 |
| J6 pin 2 | 32 | JP1, Q1, R5 | JP3, U2 AIN2 |
| J6 pin 1 | 23 | JP2, Q2, R6 | JP4, U2 AIN3 |

Terminal J7 supplies the sensors: pin 1 is `V50` (always on), pin 2 is GND. J3 and J6 have no power pins. The digital jumper (JP5, JP6, JP1, JP2) connects the terminal to the level shifter, and the analog jumper (JP8, JP7, JP3, JP4) connects it to the ADS1115 input. The pull-up on the terminal side of each shifter is a 10k to `V50` (R4, R10, R7 and R8 for Q6, Q7, Q1 and Q2), and each GPIO side has a 4.7k to V33.

### Flow meter on GPIO23

The pump's flow meter goes on J6 pin 1 with JP2 closed (R8 is its pull-up) and JP4 open; red and black to J7. Without JP2 GPIO23 sees no pulses (DampPump, 2026-12-09). The cog on the web page's Flow card sets the meter: its q factor (pulses per second at 1 L/min; a meter size or typed in), a bucket calibration (Start, fill a bucket, enter the litres, Finish: q = pulses / (60 x litres), so a solar pump's changing flow does not matter), and whether the Flow card shows on the main screen and under which name. q is kept in the pump rule. The Volume card next to it shows the litres since its Reset button was last pressed (as Daffodil's Volume card on Pool and PipeSplit). Gloria keeps that total in Preferences every 10 minutes, at a Reset and before a COMMA sleep, so a restart loses at most 10 minutes of counting; the OLED and the LoRa packet carry the same total. If J6 pin 1 / JP2 does not work on a board, the meter can go on J6 pin 2 / GPIO32 instead (JP1 closed, JP3 open): pick it in the same cog or with `SetFlowPin#32` (`SetFlowPin#23` goes back). Gloria restarts to apply it, and the RS485 sensors are off while the meter has GPIO32, because GPIO32 is their TX. DampPump runs this way (2026-12-15): its J6 pin 1 stayed at 0 V with JP2 closed. Serial: `SetFlowQ#<q>`, `CalibrateFlowStart`, `CalibrateFlowStop#<litres>`, `CalibrateFlowCancel`, `ResetFlowTotal`.

### 1-wire probe on GPIO23

A DS18B20 can use J6 pin 1: close JP2, leave JP4 open, take the probe's VCC and GND from J7. R8 (10k to `V50`) is the pull-up. `TestGloria` has a `OneWire` command that scans and reads it. Not tested on hardware yet.

## Status LEDs

The nine LEDs sit in groups of 4, 4 and 1. In the firmware (`updateStatusLed()`) they are numbered 0-8. The Gloria card on deviceviews shows the same row, worked out from the latest reading (`gloriaLedRow` in `deviceviews-detail.js`). Keep the two in step.

| LED | Shows | Colours |
|---|---|---|
| 1 | WiFi | green = own access point, blue = router with internet, orange = router without internet, off = WiFi off |
| 2 | LoRa | green = active, blue = relay mode, red = LoRa failed |
| 3 | Annabelle | green = forecast heard in the last 31 min, red = not |
| 4 | RTC coin cell | green >= 2.7 V, orange >= 2.4 V, red below or no reading |
| 5 | Flow | blue while the flow meter counts |
| 6 | RS485 sensors | off = none, green = all answering, red = one missing |
| 7 | Main switch SW1 | yellow = OFF (pump will not run), green = on, off = cannot be read |
| 8 | Pump mode | green = AUTO, blue = MANUAL |
| 9 | Pump | off = not running, green = running, yellow = data stale, flashing red = stopped for no flow |

LED 9 yellow: AUTO could run, but a device the pump rule uses is not heard, so the pump is off; the other LEDs keep showing their own status (until 2026-12-07 all nine turned yellow). LED 9 flashing red: the pump ran with no flow and was stopped; the other LEDs keep showing their own status. Press START or clear the fault on the web page. The LEDs are off at night and on a low battery, and they flash on and off while CLOUDY.

## RS485 sensors (plug and play)

Wiring: J3 pin 2 / GPIO33 (JP5) <- Clipsall RX, J6 pin 2 / GPIO32 (JP1) -> Clipsall TX, J3 pin 1 / GPIO18 (JP6) -> Clipsall DE. J6 pin 1 / GPIO23 is the flow meter: close JP2 (digital path through Q2, R8 10k to `V50` is the pull-up an open-collector Hall meter needs) and leave JP4 open; the meter's power comes from J7. Do not wire anything RS485 to J6 pin 1. Sensor A/B go to the Clipsall's J4. Power the sensors as their label says (the soil probe runs on 3.3-24 V).

**Clipsall RS485 board: bridge R2.** Its RX output goes through a divider (R2 10k RO to RX, R3 20k RX to GND) meant for a 3.3 V pin wired straight to it. On Gloria that line meets the level shifter's 10k pull-up to `V50` (R4 on Q6), so RX only falls to about 2.4 V and GPIO33 never sees a low. Measured 2026-11-26 with A at GND and B at V50: RO 7 mV, RX 2.4 V. The symptom is `own echo on 0 of N requests` with 0 garbled replies. Short R2 so RX follows RO (0-5 V is fine on the shifter's terminal side). DE has a milder version of the same conflict: the Clipsall's R1 10k pull-down against the shield's 10k pull-up gives about 2.5 V high, above the MAX485's 2.0 V minimum. Remove R1 if DE proves marginal.

Gloria finds RS485 sensors by itself (`ModbusSensorBus` in DigitalStablesEsp32Lib, shared with Paula2):

- A quick scan checks Modbus addresses 1-12 at 9600 and 4800 baud. It runs at power-on and then every minute while awake. A full scan checks 1-247 and takes about 2 minutes.
- Each device that answers is checked against the known models in `ModbusSensorDrivers.cpp`. So far these are the 7-in-1 soil probe and the Renke DO probe. A device matches when its values are plausible and its address register reads back its own address.
- Found sensors are kept in Preferences `msbus` and read every 10 s. A wake from deep sleep reads them straight away and scans later.
- When the bus finds a known sensor on its factory address (the soil probe is on 2), it moves it to address 10 or higher. Plug in the next sensor of the same model after the first one shows up. You can turn this off on the S card.
- A device that answers but matches no driver shows as **unknown**, with registers 0-7 raw. Change what it measures, watch which register moves, then add a driver for it to the library and update the firmware. The rain sensor was added that way.
- Each sensor can be given a role on the S card: Rain, Soil reference (the buried rain-only probe), Soil test, or Other. The role is saved with the sensor and survives power-off. The OLED shows it as the line prefix (Rain#11, Ref#10, Test#12), and the firmware can ask for "the rain sensor" whatever model it is (`valueByRole`).
- **Change address** on the S card moves a sensor to a new address by hand. Use it for models with no driver yet, which auto-address leaves alone. First it checks that nothing answers on the new address. Then it writes the address register (for a known model, the model's own register; otherwise 0x07D0 with function 06 by default, which you can change) and checks the sensor answers on the new address. Some sensors only take the new address after a power cycle. If so, power the sensor off and on, press Scan now, and Forget the old entry. The rain sensor and the moisture/temperature probe may both come on address 1, so move the first one before plugging in the second.
- Shown on OLED screen 3, LED 5 (off = none, green = all answering, red = one missing) and the **S** card on the web page.

Serial commands: `GetSensors`, `ScanSensors` (or `ScanSensors#full`), `ForgetSensor#<n>`, `SensorAutoAddress#on` / `#off`, `SensorRole#<n>#<other|rain|soilref|soiltest>`, `SensorAddress#<n>#<new>[#<register>#<function>]` (for example `SensorAddress#0#11#0x07D0#6`).

**No pump or no flow meter (2027-01-01).** Settings (the cog), "What is connected": untick Pump and / or Flow meter on a Gloria that only reads RS485 sensors. They go from the page, the OLED and LEDs 4 and 6-8, and the relay stays off. Refused while the pump runs or has a start rule. Kept in `mainCards` as `pump` / `flow` `show:false`.

**Rain sensor (2027-01-01).** The infrared rain sensor (60 mm dome, 0.1 mm, driver `irrain`) needs 9-24 V: its red wire goes straight to the fused battery 12 V, never to a `V50` terminal. Yellow is A, blue is B. Its address cannot be changed, so it stays on 1. The ultrasonic also comes on address 1: plug that in first, without the rain sensor, and let Gloria move it. The sensor forgets its count at a power cut, so Gloria keeps today, yesterday and the total (`gloria`/`rain`). The main screen has a Rain Today card, the S card has the totals and Reset rain; both also show the rain in the last 10 minutes and hour and the rate in mm/h (the last 10 minutes x 6), which start from 0 after a restart. Annabelle gets a sample when rain starts, every 5 minutes while it lasts, when it is over (5 minutes without another 0.1 mm), and every 10 minutes as the other sensors. Serial: `GetRain`, `ResetRain`.

**Tank level from a pressure sensor (2026-12-29).** On the S card, a converter's pressure terminal takes the water depth when full and the sensor's height above the tank bottom (both cm). The page then shows cm and % full instead of kPa, on the S card and the main screen. A sensor output below 0.25 V or above about 4.7 V shows "check the pressure sensor" instead of a level. Kept in `mainCards` as `tank` and `offset` (mm); it is worked out in the page, so the OLED still shows kPa.

**What Annabelle gets (2027-01-01, v32).** Every 5 minutes, or as set on the cog panel (1 to 60, "Send sensors to Annabelle", v33), one `SensorSampleRecord` per RS485 sensor, converters included. A converter's flow and temperature terminals are sent unless their main-screen card is unticked; a pressure terminal is sent only when its card is ticked ("Show on main screen"), because an empty one reads like a sensor. With the tank depth set, the water level in cm and % full goes instead of kPa; the ultrasonic adds its water level once the empty distance is set. What each value is travels in the record's `layout` (`SensorSampleValues.h` in the library). Needs Annabelle 32.

To add a sensor model, add its value list, decode function and one line to `MODBUS_SENSOR_DRIVERS` in `ModbusSensorDrivers.cpp`. Never rename an existing driver id, because found sensors are remembered by it.

## WiFi at night

WiFi stays on by default, day and night (since 2027-01-01; before that it was off by default). With the switch off, WiFi only runs in FULL_MODE with enough sun, so it goes off at night (NO_LED) and when CLOUDY. In summer the battery is in float by 10 am, so there's no reason to cut it then. In winter there may be.

**At night** in the web page's WiFi Config panel (Off at night / On at night) changes this. On keeps WiFi up in FULL_MODE, CLOUDY and NO_LED as long as the battery (under load) is above the floor, which is the sleeping voltage + 0.2 V (the same floor as WiFi on demand). SLEEP and COMMA still drop WiFi, and a LoRa WiFi-off still holds it off for an hour. The switch saves as soon as it is flipped. The setting is kept in Preferences `gloria`/`wifiNight` and is on by default; a unit where the switch was ever saved keeps what was saved.

Serial commands: `GetWifiNight` (prints on/off), `SetWifiNight#1` / `SetWifiNight#0`. Web: `/GloriaServlet` GET `formName=GetWifiNight` returns `{"on":true|false}`, POST `formName=SetWifiNight` with `on=0|1`.

## Status

Schematic finished (ERC 0 errors). PCB in sync with the schematic and nearly routed (2026-10-26). Nothing has been run on hardware.
