// TestGloria - hardware test for the Gloria shield on a Valentino Build 3 base board.
// It is ValentinoTest (base board code, unchanged) plus the Gloria code in the shield hooks.
// Board: esp32:esp32:esp32da        Valentino: Build 3 (see Valentino_Board_Configuration_Guide.pdf)
// Shield: HardwareDesign/Gloria (schematic finished 2026-10-24, PCB not built yet)
// Serial: 115200 baud, send "Help" for the command list.

// ==== SECTION: includes ====
#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <LoRa.h>
#include <Adafruit_INA219.h>
#include "ADS1X15.h"
#include <PCF8563TimeManager.h>
#include <TimeUtils.h>
#include <GeneralFunctions.h>
#include <SolarInfo.h>
#include <BatteryPowerManager.h>
#include <LangleyData.h>
#include <esp_mac.h>
#include <Preferences.h>
#include <FastLED.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ==== SECTION: pins ====
#define SDA_PIN 21
#define SCL_PIN 22

#define RTC_CLK_OUT 34     // PCF8563 1 Hz output, input-only pin; R15 10k pull-up to 3V3 (Build 1 had none)
#define WATCHDOG_WAKE 25   // TPL5010 -> ESP32, pulse at the end of every watchdog interval
#define WATCHDOG_DONE 26   // ESP32 -> TPL5010, rising edge = "I am alive"
#define CHEMISTRY_PIN 39   // JP3 (SENSOR_VN): R16 10k pull-up to 3V3, jumper to GND

#define LORA_SCK 14        // RA-02 is on its own SPI pins, not the default VSPI pins
#define LORA_MISO 12
#define LORA_MOSI 13
#define LORA_SS 15
#define LORA_RESET 4
#define LORA_DIO0 35

// ==== SECTION: i2c addresses and ADS1115 channels ====
#define INA219_SOLAR_ADDR 0x40     // U8, solar input current (R9 2 mOhm)
#define INA219_BATTERY_ADDR 0x41   // U9, battery current (R10 2 mOhm)
#define ADS1115_ADDR 0x48          // U10, ADDR pin to GND
#define PCF8563_ADDR 0x51          // U3, real-time clock
#define MCP9808_ADDR 0x18          // U11, board temperature, A0-A2 to GND
#define MCP9808_REG_AMBIENT 0x05
#define MCP9808_REG_MANUFACTURER 0x06
#define MCP9808_MANUFACTURER_ID 0x0054

#define ADS_CH_THERMISTOR 0        // J5 NTC divider, also feeds the BQ24650 TS pin
#define ADS_CH_RTC_BATT 1          // CR1220 coin cell through the R41/R46 divider
#define ADS_CH_STAT1 2             // BQ24650 STAT1, LED D10 "IN PROGRESS"
#define ADS_CH_STAT2 3             // BQ24650 STAT2, LED D8 "COMPLETE"
#define ADS_GAIN_4V096 1           // full scale +-4.096 V; the default +-2.048 V would clip 3.3 V signals

// ==== SECTION: gloria shield pins, addresses and constants ====
#define SENSOR_J3P2_PIN 33         // digital path of terminal J3 pin 2 (JP5, Q6); analog path is U2 AIN0 (JP8), same pairing as Daffodil
#define SENSOR_J6P2_PIN 32         // J6 pin 2 (JP1, Q1); analog U2 AIN2 (JP3)
#define SENSOR_J3P1_PIN 18         // J3 pin 1 (JP6, Q7); analog U2 AIN1 (JP7)
#define SENSOR_J6P1_PIN 23         // J6 pin 1 (JP2, Q2); analog U2 AIN3 (JP4). Also the 1-wire bus: JP2 closed, JP4 open, pull-up R8 10k to V50_SW
#define LED_DATA_PIN 16            // WS2812B chain data through R9 330
#define RELAY_PIN 17               // Q3 gate through R18; relay only closes if SW1 (emergency) is closed
#define START_PIN 27               // S2 START, R11 47k pull-up, press = LOW, RTC GPIO
#define MODE_PIN 5                 // SW2 AUTO/MANUAL, R3 47k pull-up, LOW = switch to GND
#define POWER_EN_PIN 19            // TPS2051 EN, R17 pull-up to 3V3. Schematic says ~EN (LOW = on), but on the board HIGH turns V50_SW on (tested 2026-11-18)
#define POWER_ON_LEVEL HIGH
#define POWER_OFF_LEVEL LOW

#define ADS_SENSORS_ADDR 0x49      // U2, ADDR to VDD: AIN0-AIN3 analog sensors
#define ADS_CONFIG_ADDR 0x4A       // U1 as built: ADDR to SDA. AIN2 config DIP ladder, AIN3 emergency sense
#define ADS_CONFIG_ADDR_ALT 0x4B   // U1 if ADDR is reworked to SCL; the sketch uses whichever answers
#define I2C_CLOCK_HZ 100000        // 100 kHz for the whole bus (OLED included): more margin for U1's SDA-decoded address than 400 kHz
#define ADS_CH_CONFIG 2
#define ADS_CH_EMERGENCY 3
#define OLED_ADDR_DEFAULT 0x3C     // SSD1309 module; 0x3D if the DC pad is tied high (not in the datasheet)

#define EMERGENCY_DIVIDER_RATIO 3.0f   // R20 200k over R21 100k: coil node = pin volts x 3
#define COIL_LIVE_MIN_VOLTS 3.0f       // coil node above this means SW1 is closed (about 5 V)
#define NUM_LEDS 9                     // U3 and U5-U12
#define LED_BRIGHTNESS_MAX 128         // about 50 percent: keeps nine WS2812B near 270 mA, the TPS2051 is 500 mA continuous
#define SWITCH_DEBOUNCE_MS 30
#define SHIELD_POWER_SETTLE_MS 100

// ==== SECTION: calibration constants ====
#define SHUNT_OHMS 0.002f          // R9 and R10; mA = mV / ohms
#define SOLAR_SAMPLES 20           // the buck converter draws pulsed input current, average several samples

#define RAIL_3V3 3.3f
#define NTC_PULLUP_OHMS 5230.0f    // R26 from 3V3 to the thermistor node
#define NTC_PARALLEL_OHMS 30100.0f // R27 from the thermistor node to GND
#define NTC_NOMINAL_OHMS 10000.0f  // thermistor resistance at 25 C
#define NTC_BETA 3435.0f           // ASSUMED (103AT-2 type): take it from the datasheet of the thermistor you fit
#define NTC_MISSING_VOLTS 2.75f    // no thermistor in J5 reads about 2.81 V

#define RTC_BATT_R1 1000000.0f     // R41
#define RTC_BATT_R2 2000000.0f     // R46

#define STAT_UNPOWERED_MAX_VOLTS 0.5f   // VREF is off: the charger has no input power
#define STAT_ASSERTED_MAX_VOLTS 2.8f    // LED lit: LED forward voltage plus STAT low level; measure and tune

#define LIFEPO4_MAX_VOLTS 14.6f    // 4 cells at 3.65 V; JP7 and JP8 both closed charge to 14.9 V
#define LEAD_ACID_MAX_VOLTS 15.0f  // just above the highest JP7/JP8 setting (14.9 V)

#define BATTERY_CAPACITY_MAH 7000.0f   // PLACEHOLDER: usable capacity of the battery you fit
#define LATITUDE -37.8136          // PLACEHOLDER site position, only needed to construct SolarInfo
#define LONGITUDE 144.9631
#define ALTITUDE 30.0
#define DEFAULT_TIMEZONE "AEST-10AEDT,M10.1.0,M4.1.0/3"

#define REPORT_SECONDS 5

// ==== SECTION: types ====
enum StatLevel { STAT_UNPOWERED, STAT_ASSERTED, STAT_RELEASED };
enum ChargerState { CHARGER_NO_INPUT, CHARGER_CHARGING, CHARGER_COMPLETE, CHARGER_SUSPENDED, CHARGER_INVALID };


struct ValentinoReadings {
  float solarVolts;
  float solarMa;
  float batteryVolts;
  float batteryMa;
  float rtcBatteryVolts;
  bool thermistorPresent;
  float thermistorC;
  float stat1Volts;
  float stat2Volts;
  ChargerState charger;
  float boardC;
  uint8_t stateOfCharge;
  bool batteryOverVoltage;
};

// ==== SECTION: objects and state ====
PCF8563TimeManager timeManager(Serial);
Adafruit_INA219 solarMonitor(INA219_SOLAR_ADDR);
Adafruit_INA219 batteryMonitor(INA219_BATTERY_ADDR);
ADS1115 ads(ADS1115_ADDR);
SolarInfo solarInfo(Serial, LATITUDE, LONGITUDE, ALTITUDE);
BatteryPowerManager* batteryManager = nullptr;
BatteryChemistry currentChemistry = CHEM_LEAD_ACID;

bool foundSolar = false, foundBattery = false, foundAds = false, foundRtc = false, foundBoardTemp = false, loraActive = false;

volatile bool clockTicked = false;
volatile bool watchdogWake = false;
volatile uint32_t watchdogWakeCount = 0;
volatile uint32_t rtcTickCount = 0;
bool watchdogPetting = true;
uint32_t lastWakeMs = 0;
uint32_t watchdogIntervalMs = 0;
uint32_t lastTickMs = 0;
uint32_t seconds = 0;
uint32_t loraPacketCount = 0;
uint32_t loraEverySeconds = 0;   // 0 = off; saved in NVS so it survives a power cycle in the field
bool loraEveryStore = true;
Preferences valentinoPrefs;
String commandBuffer;

// ==== SECTION: interrupts and watchdog ====
void IRAM_ATTR clockTick() {
  clockTicked = true;
  rtcTickCount = rtcTickCount + 1;
}

void IRAM_ATTR onWatchdogWake() {
  watchdogWake = true;
  watchdogWakeCount = watchdogWakeCount + 1;
}

void petWatchdog() {
  digitalWrite(WATCHDOG_DONE, HIGH);
  delayMicroseconds(100);
  digitalWrite(WATCHDOG_DONE, LOW);
}

void serviceWatchdog() {
  if (!watchdogWake) return;
  watchdogWake = false;
  uint32_t now = millis();
  if (lastWakeMs != 0) watchdogIntervalMs = now - lastWakeMs;
  lastWakeMs = now;
  if (watchdogPetting) petWatchdog();
}

// ==== SECTION: i2c helpers ====
void resetI2CDevices() {
  Wire.beginTransmission(0x00);
  Wire.write(0x06);
  Wire.endTransmission();
  delay(10);
}

bool i2cPresent(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

void i2cScan() {
  Serial.println("I2C scan:");
  for (uint8_t address = 1; address < 127; address++) {
    if (!i2cPresent(address)) continue;
    Serial.printf("  0x%02X", address);
    if (address == INA219_SOLAR_ADDR) Serial.print("  INA219 solar input");
    else if (address == INA219_BATTERY_ADDR) Serial.print("  INA219 battery");
    else if (address == ADS1115_ADDR) Serial.print("  ADS1115");
    else if (address == PCF8563_ADDR) Serial.print("  PCF8563 RTC");
    else if (address == MCP9808_ADDR) Serial.print("  MCP9808 board temperature");
    else if (address == ADS_SENSORS_ADDR) Serial.print("  Gloria ADS1115 U2 (sensors)");
    else if (address == ADS_CONFIG_ADDR || address == ADS_CONFIG_ADDR_ALT) Serial.print("  Gloria ADS1115 U1 (config DIP, emergency)");
    else if (address == 0x3C || address == 0x3D) Serial.print("  Gloria OLED1 (SSD1309)");
    else Serial.print("  (unknown)");
    Serial.println();
  }
}

// ==== SECTION: mcp9808 board temperature ====
bool readMcp9808Register(uint8_t reg, uint16_t& value) {
  Wire.beginTransmission(MCP9808_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(MCP9808_ADDR, 2) != 2) return false;
  value = (Wire.read() << 8) | Wire.read();
  return true;
}

bool mcp9808Present() {
  uint16_t id;
  return readMcp9808Register(MCP9808_REG_MANUFACTURER, id) && id == MCP9808_MANUFACTURER_ID;
}

// 13-bit two's complement, 0.0625 C per bit; the top three bits are alert flags
float readBoardCelsius() {
  uint16_t raw;
  if (!readMcp9808Register(MCP9808_REG_AMBIENT, raw)) return NAN;
  int16_t counts = raw & 0x0FFF;
  if (raw & 0x1000) counts -= 4096;
  return counts * 0.0625f;
}

// ==== SECTION: ads1115 readings ====
float readAdsVolts(uint8_t channel) {
  return ads.toVoltage(ads.readADC(channel));
}

float thermistorCelsius(float nodeVolts, bool& present) {
  present = nodeVolts < NTC_MISSING_VOLTS;
  if (!present) return NAN;
  float parallelOhms = NTC_PULLUP_OHMS * nodeVolts / (RAIL_3V3 - nodeVolts);
  float ntcOhms = 1.0f / (1.0f / parallelOhms - 1.0f / NTC_PARALLEL_OHMS);
  return 1.0f / (1.0f / 298.15f + logf(ntcOhms / NTC_NOMINAL_OHMS) / NTC_BETA) - 273.15f;
}

float rtcBatteryVolts(float nodeVolts) {
  return nodeVolts * (RTC_BATT_R1 + RTC_BATT_R2) / RTC_BATT_R2;
}

StatLevel classifyStat(float volts) {
  if (volts < STAT_UNPOWERED_MAX_VOLTS) return STAT_UNPOWERED;
  if (volts < STAT_ASSERTED_MAX_VOLTS) return STAT_ASSERTED;
  return STAT_RELEASED;
}

ChargerState decodeCharger(StatLevel stat1, StatLevel stat2) {
  if (stat1 == STAT_UNPOWERED && stat2 == STAT_UNPOWERED) return CHARGER_NO_INPUT;
  if (stat1 == STAT_ASSERTED && stat2 == STAT_RELEASED) return CHARGER_CHARGING;
  if (stat1 == STAT_RELEASED && stat2 == STAT_ASSERTED) return CHARGER_COMPLETE;
  if (stat1 == STAT_RELEASED && stat2 == STAT_RELEASED) return CHARGER_SUSPENDED;
  return CHARGER_INVALID;
}

const char* chargerText(ChargerState state) {
  switch (state) {
    case CHARGER_NO_INPUT: return "no input power";
    case CHARGER_CHARGING: return "charging";
    case CHARGER_COMPLETE: return "charge complete";
    case CHARGER_SUSPENDED: return "suspended / fault / no battery";
    default: return "invalid";
  }
}

// ==== SECTION: battery chemistry ====
// Build 3 polarity: JP3 open = LiFePO4 (pin HIGH), JP3 fitted = lead-acid (pin LOW).
// Build 1 firmware used the opposite polarity (LOW = LiFePO4); do not reuse its test on Build 3.
// The same GPIO_VN net drives the BQ24650 TERM_EN pin through R18 (100R): HIGH enables charge
// termination (LiFePO4), LOW disables it so the charger holds float voltage (lead-acid).
// GPIO39 is input-only, so the firmware only reads the jumper; it cannot change the charger mode.
BatteryChemistry detectChemistry() {
  return digitalRead(CHEMISTRY_PIN) == HIGH ? CHEM_LIFEPO4 : CHEM_LEAD_ACID;
}

void refreshBatteryManager() {
  BatteryChemistry chemistry = detectChemistry();
  if (batteryManager != nullptr && chemistry == currentChemistry) return;
  delete batteryManager;
  batteryManager = new BatteryPowerManager(chemistry, BATTERY_CAPACITY_MAH, solarInfo);
  currentChemistry = chemistry;
}

// JP7 and JP8 cannot be read by the ESP32, so the only way to catch a wrong setting is to compare
// the battery voltage with the highest voltage the detected chemistry allows.
float batteryMaxVolts() {
  return currentChemistry == CHEM_LIFEPO4 ? LIFEPO4_MAX_VOLTS : LEAD_ACID_MAX_VOLTS;
}

// ==== SECTION: rtc ====
bool rtcClockIntegrity() {
  Wire.beginTransmission(PCF8563_ADDR);
  Wire.write(0x02);
  Wire.endTransmission();
  Wire.requestFrom(PCF8563_ADDR, 1);
  return (Wire.read() & 0x80) == 0;
}

// ==== SECTION: sensor readings ====
void readValentino(ValentinoReadings& r) {
  if (foundSolar) {
    float busSum = 0, shuntSum = 0;
    for (uint8_t i = 0; i < SOLAR_SAMPLES; i++) {
      busSum += solarMonitor.getBusVoltage_V();
      shuntSum += solarMonitor.getShuntVoltage_mV();
      delay(1);
    }
    r.solarVolts = busSum / SOLAR_SAMPLES;
    r.solarMa = (shuntSum / SOLAR_SAMPLES) / SHUNT_OHMS;
  }
  if (foundBattery) {
    r.batteryVolts = batteryMonitor.getBusVoltage_V();
    r.batteryMa = batteryMonitor.getShuntVoltage_mV() / SHUNT_OHMS;
  }
  if (foundAds) {
    r.thermistorC = thermistorCelsius(readAdsVolts(ADS_CH_THERMISTOR), r.thermistorPresent);
    r.rtcBatteryVolts = rtcBatteryVolts(readAdsVolts(ADS_CH_RTC_BATT));
    r.stat1Volts = readAdsVolts(ADS_CH_STAT1);
    r.stat2Volts = readAdsVolts(ADS_CH_STAT2);
    r.charger = decodeCharger(classifyStat(r.stat1Volts), classifyStat(r.stat2Volts));
  }
  r.boardC = foundBoardTemp ? readBoardCelsius() : NAN;
  refreshBatteryManager();
  r.stateOfCharge = batteryManager->stateOfCharge(r.batteryVolts);
  r.batteryOverVoltage = foundBattery && r.batteryVolts > batteryMaxVolts();
}

// ==== SECTION: lora ====
void initLoRa() {
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI);
  pinMode(LORA_SS, OUTPUT);
  pinMode(LORA_RESET, OUTPUT);
  pinMode(LORA_DIO0, INPUT);
  digitalWrite(LORA_SS, HIGH);
  LoRa.setPins(LORA_SS, LORA_RESET, LORA_DIO0);
  if (!LoRa.begin(433E6)) return;
  LoRa.setSPIFrequency(1000000);
  LoRa.setTxPower(5);
  LoRa.setSpreadingFactor(9);
  LoRa.setSignalBandwidth(125E3);
  LoRa.enableCrc();
  loraActive = true;
}

// XOR over every byte except the checksum member, the same as Langley.ino's calculateChecksum()
uint8_t langleyChecksum(const LangleyData& data) {
  const uint8_t* bytes = (const uint8_t*)&data;
  size_t checksumOffset = offsetof(LangleyData, checksum);
  uint8_t checksum = 0;
  for (size_t i = 0; i < sizeof(LangleyData); i++) {
    if (i != checksumOffset) checksum ^= bytes[i];
  }
  return checksum;
}

// Sends a LangleyData packet so an Annabelle receiver shows it on its Langley card. A valid
// checksum makes Annabelle store and forward it (a "TestGloria" device appears in Telepathon);
// "LoraTest#nostore" corrupts the checksum so Annabelle only shows it as a bad packet.
void loraTest(const ValentinoReadings& r, bool storeOnReceiver) {
  if (!loraActive) {
    Serial.println("LoRa not initialised");
    return;
  }
  LangleyData packet = {};
  strlcpy(packet.devicename, "TestGloria", sizeof(packet.devicename));
  strlcpy(packet.deviceshortname, "GTST", sizeof(packet.deviceshortname));
  esp_efuse_mac_get_default(packet.serialnumberarray);   // 6-byte MAC, the last two bytes stay 0
  packet.secondsTime = timeManager.now().epoch;
  packet.temperature = r.boardC;
  packet.solarVoltage = r.solarVolts;
  packet.solarCurrentMa = r.solarMa;
  packet.batteryVoltage = r.batteryVolts;
  packet.batteryCurrentMa = r.batteryMa;
  packet.externalBatteryVoltage = r.batteryVolts;
  packet.batteryChemistry = currentChemistry;
  packet.rtcBatVolt = r.rtcBatteryVolts;
  packet.latitude = LATITUDE;
  packet.longitude = LONGITUDE;
  packet.altitude = ALTITUDE;
  packet.checksum = langleyChecksum(packet);
  if (!storeOnReceiver) packet.checksum ^= 0xFF;

  LoRa.beginPacket();
  LoRa.write((uint8_t*)&packet, sizeof(packet));
  bool sent = LoRa.endPacket();
  loraPacketCount++;
  Serial.printf("LoRa packet %lu %s: LangleyData from TestGloria, %u bytes, checksum %s\n", (unsigned long)loraPacketCount,
                sent ? "sent" : "FAILED", (unsigned)sizeof(packet), storeOnReceiver ? "valid (Annabelle stores it)" : "corrupted (Annabelle shows it, does not store)");
}

// ==== SECTION: gloria shield ====
// FastLED, as in Daffodil and Langley (the sketchbook's Adafruit_NeoPixel has no ESP32 support)
CRGB leds[NUM_LEDS];

void ledsInit() {
  static bool added = false;
  if (!added) {
    FastLED.addLeds<WS2812, LED_DATA_PIN, GRB>(leds, NUM_LEDS);
    added = true;
  }
  FastLED.setBrightness(LED_BRIGHTNESS_MAX);
}

void ledStripOff() {
  fill_solid(leds, NUM_LEDS, CRGB::Black);
}
ADS1115 adsSensors(ADS_SENSORS_ADDR);
ADS1115 adsConfigAtSda(ADS_CONFIG_ADDR);
ADS1115 adsConfigAtScl(ADS_CONFIG_ADDR_ALT);
ADS1115* adsConfigPtr = &adsConfigAtSda;
uint8_t adsConfigAddr = ADS_CONFIG_ADDR;
#define adsConfig (*adsConfigPtr)
// OLED driven like Annabelle and Paula: Adafruit_SSD1306 on the SSD1309, 128x64, no reset pin.
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define FIRMWARE_BUILD_TIME __DATE__ " " __TIME__
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET, I2C_CLOCK_HZ, I2C_CLOCK_HZ);   // keep the bus at I2C_CLOCK_HZ during and after OLED transfers

bool foundAdsSensors = false, foundAdsConfig = false, foundOled = false;
bool shieldPowered = false;
bool relayOn = false;
uint8_t oledAddress = OLED_ADDR_DEFAULT;
bool startPressed = false, modeManual = false, coilLive = false;   // debounced states
bool startRaw = false, modeRaw = false;
uint32_t startChangedMs = 0, modeChangedMs = 0, lastCoilCheckMs = 0;

float readVolts(ADS1115& chip, uint8_t channel) {
  return chip.toVoltage(chip.readADC(channel));
}

// V50_SW feeds the LEDs, OLED, sensors, pull-ups and both ADS1115. Switch it on before reading them.
// Before switching off, the LEDs are sent black, which leaves the data line idle low so it cannot back-power the first LED.
void shieldPower(bool on) {
  if (!on) {
    ledStripOff();
    FastLED.show();
    digitalWrite(POWER_EN_PIN, POWER_OFF_LEVEL);
    shieldPowered = false;
    foundAdsSensors = foundAdsConfig = foundOled = false;
    return;
  }
  digitalWrite(POWER_EN_PIN, POWER_ON_LEVEL);
  delay(SHIELD_POWER_SETTLE_MS);
  shieldPowered = true;
  foundAdsSensors = adsSensors.begin();
  adsSensors.setGain(0);   // +-6.144 V: the sensors run from 5 V, the ADS1115 supply is 5 V
  bool atScl = i2cPresent(ADS_CONFIG_ADDR_ALT);
  adsConfigPtr = atScl ? &adsConfigAtScl : &adsConfigAtSda;
  adsConfigAddr = atScl ? ADS_CONFIG_ADDR_ALT : ADS_CONFIG_ADDR;
  foundAdsConfig = adsConfig.begin();
  adsConfig.setGain(0);
  foundOled = oledBegin();
  ledsInit();
  ledStripOff();
  FastLED.show();
}

void setRelay(bool on) {
  relayOn = on;
  digitalWrite(RELAY_PIN, on ? HIGH : LOW);
}

void setLeds(uint8_t red, uint8_t green, uint8_t blue) {
  fill_solid(leds, NUM_LEDS, CRGB(red, green, blue));
  FastLED.show();
}

float readCoilVolts() {
  return foundAdsConfig ? readVolts(adsConfig, ADS_CH_EMERGENCY) * EMERGENCY_DIVIDER_RATIO : NAN;
}

// Starts the display; safe to call again after V50_SW was off. periphBegin=false: Wire is already started on SDA/SCL.
bool oledBegin() {
  if (!i2cPresent(oledAddress)) return false;
  return display.begin(SSD1306_SWITCHCAPVCC, oledAddress, true, false);
}

// Same helpers as Annabelle: a centred size-1 line, and a header with the RTC time.
void centerText(String text, int y) {
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, y);
  display.print(text);
}

String titleWithTime(String name) {
  RTCInfoRecord t = timeManager.now();
  char hm[6];
  snprintf(hm, sizeof(hm), "%02d:%02d", t.hour, t.minute);
  if (name.length() > 15) name = name.substring(0, 15);
  return name + " " + hm;
}

// Start-up screen like Annabelle's: the name large, then the build time, held 2 s.
void oledSplash() {
  if (!foundOled) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(2);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds("Gloria", 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, 10);
  display.print("Gloria");
  centerText("TestGloria", 38);
  centerText(FIRMWARE_BUILD_TIME, 50);
  display.display();
  delay(2000);
}

void oledShow() {
  if (!foundOled) return;
  char line[22];
  display.clearDisplay();
  centerText(titleWithTime("Gloria"), 0);
  display.setTextSize(1);
  display.setCursor(0, 10);
  snprintf(line, sizeof(line), "Relay: %s", relayOn ? "ON" : "OFF");
  display.println(line);
  snprintf(line, sizeof(line), "Mode: %s", modeManual ? "MANUAL" : "AUTO");
  display.println(line);
  snprintf(line, sizeof(line), "Start: %s", startPressed ? "PRESSED" : "released");
  display.println(line);
  if (foundAdsConfig) snprintf(line, sizeof(line), "Emergency: %s", coilLive ? "ok" : "STOP");
  else snprintf(line, sizeof(line), "Emergency: n/a");
  display.println(line);
  display.display();
}

// Re-initialises the OLED (in case its power dropped and it restarted with the display off),
// shows all pixels on for 2 s, then the status screen.
void oledTest() {
  if (!shieldPowered) { Serial.println("OLED: shield power is off, send Power#on first"); return; }
  foundOled = oledBegin();
  Serial.printf("OLED at 0x%02X: %s\n", oledAddress, foundOled ? "init ok, all pixels on for 2 s" : "NOT answering");
  if (!foundOled) return;
  display.clearDisplay();
  display.fillRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SSD1306_WHITE);
  display.display();
  delay(2000);
  oledShow();
}

void shieldSetup() {
  pinMode(POWER_EN_PIN, OUTPUT);
  digitalWrite(POWER_EN_PIN, POWER_OFF_LEVEL);   // off until the rest is configured
  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false);
  pinMode(START_PIN, INPUT);          // the 47k pull-up is on the shield
  pinMode(MODE_PIN, INPUT);
  pinMode(SENSOR_J3P2_PIN, INPUT);
  pinMode(SENSOR_J6P2_PIN, INPUT);
  pinMode(SENSOR_J3P1_PIN, INPUT);
  pinMode(SENSOR_J6P1_PIN, INPUT);
  shieldPower(true);
  startRaw = startPressed = digitalRead(START_PIN) == LOW;
  modeRaw = modeManual = digitalRead(MODE_PIN) == LOW;   // SW2 to GND: pick which position is AUTO when the case is built
  float coilVolts = readCoilVolts();
  coilLive = coilVolts > COIL_LIVE_MIN_VOLTS;
  Serial.printf("Gloria: V50_SW %s, OLED %s (0x%02X), ADS1115 U2 0x%02X %s, U1 0x%02X %s\n", shieldPowered ? "on" : "off",
                foundOled ? "ok" : "MISSING", oledAddress, ADS_SENSORS_ADDR, foundAdsSensors ? "ok" : "MISSING", adsConfigAddr,
                foundAdsConfig ? "ok" : "MISSING");
  oledSplash();
  oledShow();
}

// Prints a line whenever START, the AUTO/MANUAL switch or the emergency switch changes.
void shieldLoop() {
  uint32_t now = millis();
  bool start = digitalRead(START_PIN) == LOW;
  if (start != startRaw) {
    startRaw = start;
    startChangedMs = now;
  } else if (startRaw != startPressed && now - startChangedMs >= SWITCH_DEBOUNCE_MS) {
    startPressed = startRaw;
    Serial.printf("START %s\n", startPressed ? "pressed" : "released");
    oledShow();
  }
  bool manual = digitalRead(MODE_PIN) == LOW;
  if (manual != modeRaw) {
    modeRaw = manual;
    modeChangedMs = now;
  } else if (modeRaw != modeManual && now - modeChangedMs >= SWITCH_DEBOUNCE_MS) {
    modeManual = modeRaw;
    Serial.printf("Mode switch: %s\n", modeManual ? "pin LOW (MANUAL?)" : "pin HIGH (AUTO?)");
    oledShow();
  }
  if (shieldPowered && foundAdsConfig && now - lastCoilCheckMs >= 250) {
    lastCoilCheckMs = now;
    bool live = readCoilVolts() > COIL_LIVE_MIN_VOLTS;
    if (live != coilLive) {
      coilLive = live;
      Serial.printf("Emergency switch SW1: %s\n", coilLive ? "closed, coil supply live" : "OPEN, relay cannot close");
      oledShow();
    }
  }
}

void shieldReport() {
  Serial.printf("shield    V50_SW %s  OLED %s  U2 %s  U1 %s\n", shieldPowered ? "ON" : "off", foundOled ? "ok" : "no", foundAdsSensors ? "ok" : "no",
                foundAdsConfig ? "ok" : "no");
  if (!shieldPowered) return;
  float coilVolts = readCoilVolts();
  Serial.printf("pump      relay output %s  emergency SW1 %s (coil node %.2f V)  mode pin %s  START %s\n", relayOn ? "ON" : "off",
                coilVolts > COIL_LIVE_MIN_VOLTS ? "closed" : "OPEN", coilVolts, modeManual ? "LOW" : "HIGH", startPressed ? "pressed" : "released");
  if (relayOn && coilVolts <= COIL_LIVE_MIN_VOLTS) Serial.println("WARNING   GPIO17 is high but SW1 is open, so the relay is NOT closed");
  if (foundAdsConfig) {
    int16_t raw = adsConfig.readADC(ADS_CH_CONFIG);
    Serial.printf("config    DIP ladder raw %d  %.3f V\n", raw, adsConfig.toVoltage(raw));
  }
  Serial.printf("digital   J3.2 gpio%d=%d  J3.1 gpio%d=%d  J6.2 gpio%d=%d  J6.1 gpio%d=%d\n", SENSOR_J3P2_PIN, digitalRead(SENSOR_J3P2_PIN),
                SENSOR_J3P1_PIN, digitalRead(SENSOR_J3P1_PIN), SENSOR_J6P2_PIN, digitalRead(SENSOR_J6P2_PIN), SENSOR_J6P1_PIN,
                digitalRead(SENSOR_J6P1_PIN));
  if (foundAdsSensors)
    Serial.printf("analog    J3.2 AIN0 %.3f V  J3.1 AIN1 %.3f V  J6.2 AIN2 %.3f V  J6.1 AIN3 %.3f V\n", readVolts(adsSensors, 0),
                  readVolts(adsSensors, 1), readVolts(adsSensors, 2), readVolts(adsSensors, 3));
}

// 1-wire probes (DS18B20) on J6 pin 1 / GPIO23: JP2 closed, JP4 open, VCC and GND from J7. R8 (10k to V50_SW) is the pull-up, R6 (4.7k to V33) is on the GPIO side.
void shieldOneWire() {
  if (!shieldPowered) {
    Serial.println("V50_SW is off, send Power#on first (it feeds the pull-up R8 and the probe on J7)");
    return;
  }
  OneWire bus(SENSOR_J6P1_PIN);
  DallasTemperature probes(&bus);
  probes.begin();
  uint8_t count = probes.getDeviceCount();
  Serial.printf("1-wire    GPIO%d: %u device(s), idle level %d\n", SENSOR_J6P1_PIN, count, digitalRead(SENSOR_J6P1_PIN));
  if (count == 0) {
    Serial.println("          none found: check JP2 closed, JP4 open, probe VCC/GND on J7, data on J6 pin 1");
    return;
  }
  probes.requestTemperatures();
  for (uint8_t i = 0; i < count; i++) {
    DeviceAddress addr;
    if (!probes.getAddress(addr, i)) continue;
    Serial.printf("          #%u %02X%02X%02X%02X%02X%02X%02X%02X  ", i, addr[0], addr[1], addr[2], addr[3], addr[4], addr[5], addr[6], addr[7]);
    float c = probes.getTempC(addr);
    if (c == DEVICE_DISCONNECTED)  // -127; the legacy Dallas lib in the sketchbook has no DEVICE_DISCONNECTED_C
      Serial.println("read failed");
    else Serial.printf("%.2f C\n", c);
  }
}

void shieldHelp() {
  Serial.println("Power#on|off               V50_SW (LEDs, OLED, sensors, both ADS1115) through the TPS2051 on GPIO19");
  Serial.println("Relay#on|off               GPIO17; the relay only closes if the emergency switch SW1 is closed");
  Serial.println("Led#R#G#B | Led#off        all LEDs, 0-255 each, capped at brightness 128");
  Serial.println("OledAddr#3C | OledAddr#3D  OLED I2C address, then re-initialise");
  Serial.println("OledTest                   re-initialise the OLED, all pixels on for 2 s, then the status screen");
  Serial.println("OneWire                    scan GPIO23 (J6 pin 1) for 1-wire probes and read them; needs JP2 closed, JP4 open");
}

bool shieldCommand(const String& command) {
  if (command.startsWith("Power#")) {
    bool on = GeneralFunctions::getValue(command, '#', 1) == "on";
    shieldPower(on);
    Serial.printf("V50_SW %s\n", on ? "on" : "off");
    if (on) oledShow();
  } else if (command.startsWith("Relay#")) {
    bool on = GeneralFunctions::getValue(command, '#', 1) == "on";
    setRelay(on);
    Serial.printf("GPIO17 %s\n", on ? "HIGH" : "LOW");
    if (on && foundAdsConfig && readCoilVolts() <= COIL_LIVE_MIN_VOLTS) Serial.println("SW1 is open: the relay will not close");
    oledShow();
  } else if (command.startsWith("Led#")) {
    if (!shieldPowered) {
      Serial.println("V50_SW is off, send Power#on first");
    } else if (GeneralFunctions::getValue(command, '#', 1) == "off") {
      setLeds(0, 0, 0);
    } else {
      setLeds(GeneralFunctions::getValue(command, '#', 1).toInt(), GeneralFunctions::getValue(command, '#', 2).toInt(),
              GeneralFunctions::getValue(command, '#', 3).toInt());
    }
  } else if (command.startsWith("OledAddr#")) {
    oledAddress = strtol(GeneralFunctions::getValue(command, '#', 1).c_str(), nullptr, 16);
    if (shieldPowered) {
      foundOled = oledBegin();
    }
    Serial.printf("OLED address 0x%02X, %s\n", oledAddress, foundOled ? "found" : "not found");
    oledShow();
  } else if (command == "OledTest") {
    oledTest();
  } else if (command == "OneWire") {
    shieldOneWire();
  } else {
    return false;
  }
  return true;
}

// ==== SECTION: report ====
void printReport(const ValentinoReadings& r) {
  RTCInfoRecord t = timeManager.now();
  Serial.println("------------------------------------------------");
  Serial.printf("time      %04u-%02u-%02u %02u:%02u:%02u  epoch %ld  clock %s\n", t.year, t.month, t.date, t.hour, t.minute, t.second,
                t.epoch, rtcClockIntegrity() ? "ok" : "NOT TRUSTED (set the time)");
  Serial.printf("battery   %s  %.2f V  %.0f mA  SoC %u%%  sleep<%.1f V  comma<%.1f V\n",
                currentChemistry == CHEM_LIFEPO4 ? "LiFePO4" : "lead-acid", r.batteryVolts, r.batteryMa, r.stateOfCharge,
                batteryManager->sleepingVoltage(), batteryManager->commaVoltage());
  if (r.batteryOverVoltage) Serial.printf("WARNING   battery is above %.1f V, the limit for %s: check JP7/JP8\n", batteryMaxVolts(),
                                          currentChemistry == CHEM_LIFEPO4 ? "LiFePO4" : "lead-acid");
  Serial.printf("solar     %.2f V  %.0f mA  %.2f W\n", r.solarVolts, r.solarMa, r.solarVolts * r.solarMa / 1000.0f);
  Serial.printf("charger   %s  (STAT1 %.2f V, STAT2 %.2f V)\n", chargerText(r.charger), r.stat1Volts, r.stat2Volts);
  if (r.thermistorPresent) Serial.printf("thermistor %.1f C\n", r.thermistorC);
  else Serial.println("thermistor NOT FITTED (charging is suspended without it)");
  Serial.printf("rtc cell  %.2f V\n", r.rtcBatteryVolts);
  Serial.printf("board     %.1f C\n", r.boardC);
  Serial.printf("watchdog  interval %lu ms  wakes %lu  petting %s  WAKE pin %d\n", (unsigned long)watchdogIntervalMs, (unsigned long)watchdogWakeCount,
                watchdogPetting ? "yes" : "NO (reset expected)", digitalRead(WATCHDOG_WAKE));
  Serial.printf("rtc ticks %lu  lora %s", (unsigned long)rtcTickCount, loraActive ? "ok" : "not found");
  if (loraEverySeconds > 0) Serial.printf("  sending every %lu s%s", (unsigned long)loraEverySeconds, loraEveryStore ? "" : " (nostore)");
  Serial.println();
  shieldReport();
}

// ==== SECTION: serial commands ====
void printHelp() {
  Serial.println("Help                       this list");
  Serial.println("Status                     print a report now");
  Serial.println("Scan                       scan the I2C bus");
  Serial.println("SetTime#DD#MM#YY#DOW#HH#MM#SS   set the RTC, e.g. SetTime#24#10#26#6#17#32#00");
  Serial.println("WdtStop                    stop petting the watchdog (board resets if JP1 is fitted)");
  Serial.println("LoraTest                   send one LangleyData packet; Annabelle stores it (antenna must be connected)");
  Serial.println("LoraTest#nostore           same, bad checksum: Annabelle shows it but does not store it");
  Serial.println("LoraEvery#SECONDS[#nostore]   send a LoraTest packet every SECONDS, kept after a power cycle; LoraEvery#0 stops");
  shieldHelp();
}

void handleCommand(String command) {
  command.trim();
  if (command.length() == 0) return;
  ValentinoReadings r = {};
  if (command == "Help") printHelp();
  else if (command == "Scan") i2cScan();
  else if (command == "Status") {
    readValentino(r);
    printReport(r);
  } else if (command.startsWith("SetTime#")) {
    timeManager.setTime(command);
    Serial.println();
  } else if (command == "WdtStop") {
    watchdogPetting = false;
    Serial.println("Watchdog petting stopped");
  } else if (command == "LoraTest" || command == "LoraTest#nostore") {
    readValentino(r);
    loraTest(r, command == "LoraTest");
  } else if (command.startsWith("LoraEvery#")) {
    loraEverySeconds = GeneralFunctions::getValue(command, '#', 1).toInt();
    loraEveryStore = GeneralFunctions::getValue(command, '#', 2) != "nostore";
    valentinoPrefs.putUInt("loraEvery", loraEverySeconds);
    valentinoPrefs.putBool("loraStore", loraEveryStore);
    if (loraEverySeconds == 0) Serial.println("Periodic LoRa stopped");
    else Serial.printf("Sending a LoRa packet every %lu s%s\n", (unsigned long)loraEverySeconds, loraEveryStore ? "" : " (nostore)");
  } else if (!shieldCommand(command)) Serial.println("Unknown command, send Help");
}

void readSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      handleCommand(commandBuffer);
      commandBuffer = "";
    } else if (c != '\r') commandBuffer += c;
  }
}

// ==== SECTION: setup ====
void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println("TestGloria starting");

  pinMode(WATCHDOG_DONE, OUTPUT);
  digitalWrite(WATCHDOG_DONE, LOW);
  petWatchdog();  // the TPL5010 only sends WAKE if it got a DONE during the interval; otherwise it pulses RSTn
  pinMode(WATCHDOG_WAKE, INPUT);
  attachInterrupt(digitalPinToInterrupt(WATCHDOG_WAKE), onWatchdogWake, RISING);
  pinMode(CHEMISTRY_PIN, INPUT);

  Wire.begin(SDA_PIN, SCL_PIN);
  resetI2CDevices();
  i2cScan();

  TimeUtils::parseTimezone(DEFAULT_TIMEZONE);
  foundRtc = i2cPresent(PCF8563_ADDR);
  timeManager.start();
  timeManager.PCF8563osc1Hz();
  pinMode(RTC_CLK_OUT, INPUT);
  attachInterrupt(digitalPinToInterrupt(RTC_CLK_OUT), clockTick, RISING);

  foundSolar = solarMonitor.begin();
  foundBattery = batteryMonitor.begin();
  foundAds = ads.begin();
  ads.setGain(ADS_GAIN_4V096);
  Wire.setClock(I2C_CLOCK_HZ);
  foundBoardTemp = mcp9808Present();
  initLoRa();
  valentinoPrefs.begin("testgloria", false);
  loraEverySeconds = valentinoPrefs.getUInt("loraEvery", 0);
  loraEveryStore = valentinoPrefs.getBool("loraStore", true);

  Serial.printf("RTC %s, solar INA219 %s, battery INA219 %s, ADS1115 %s, MCP9808 %s, LoRa %s\n", foundRtc ? "ok" : "MISSING",
                foundSolar ? "ok" : "MISSING", foundBattery ? "ok" : "MISSING", foundAds ? "ok" : "MISSING",
                foundBoardTemp ? "ok" : "MISSING", loraActive ? "ok" : "MISSING");

  shieldSetup();
  printHelp();
}

// ==== SECTION: loop ====
void loop() {
  serviceWatchdog();
  readSerial();
  shieldLoop();

  if (clockTicked || millis() - lastTickMs >= 1100) {
    clockTicked = false;
    lastTickMs = millis();
    seconds++;
    if (seconds % REPORT_SECONDS == 0) {
      ValentinoReadings r = {};
      readValentino(r);
      printReport(r);
    }
    if (loraEverySeconds > 0 && seconds % loraEverySeconds == 0) {
      ValentinoReadings r = {};
      readValentino(r);
      loraTest(r, loraEveryStore);
    }
  }
}
