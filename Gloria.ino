// Gloria.ino
//
// Firmware for "Gloria" - a solar pump controller.
// Hardware = 1x Valentino base PCB + 1x Gloria shield PCB.
//
//
//   Valentino Build 3 (base board): ESP32-WROOM-32E, PCF8563 RTC, RA-02 (SX1278)
//   LoRa module, MCP9808 board-temperature sensor (I2C 0x18), TPL5010 hardware
//   watchdog, dual INA219 current/power monitors (battery + charge input),
//   ADS1115 (0x48: thermistor, RTC coin cell, charger STAT1/STAT2) and a
//   BQ24650 solar charger.
//
//   Gloria shield (HardwareDesign/Gloria, bench-tested with TestGloria 2026-11-18): 1.54" SSD1309
//   OLED (0x3C), 9 WS2812B LEDs, pump relay (Q3) in series with the emergency switch SW1, START
//   button S2, AUTO/MANUAL switch SW2, ADS1115 U1 (0x4A, config DIP + emergency sense) and U2
//   (0x49, four sensor inputs), four level-shifted digital sensor inputs, TPS2051 switch for the
//   OLED/LED rail.
//
// The I2C bus runs at 100 kHz, not Langley's 400 kHz: with U1 fitted (ADDR tied to SDA) the bus
// hung within seconds at 400 kHz; at 100 kHz it ran clean (TestGloria, 2026-11-18).

#include "Arduino.h"
#include <DeviceSerial.h>  // the serial number is the efuse MAC (2026-10-30)
#include <esp_mac.h>
#include <SPI.h>
#include <Wire.h>
#include <LoRa.h>
#include <Adafruit_INA219.h>
#include "ADS1X15.h"
#include <FastLED.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include <PCF8563TimeManager.h>
#include <Esp32SecretManager.h>
#include <GeneralFunctions.h>
#include <ErrorManager.h>
#include <ErrorDefinitions.h>
#include <Timer.h>
#include <LangleyData.h>
#include <GloriaData.h>          // what Gloria sends over LoRa since 2026-11-26 (was LangleyData)
#include <SensorSampleRecord.h>  // RS485 sensor readings, shared with Paula2
#include <LittleFS.h>
#include <LangleyWifiManager.h>
#include <SolarInfo.h>
#include <SolarPowerData.h>
#include <BatteryPowerManager.h>
#include <CommaRecord.h>  // OPERATING_STATUS_* constants, shared across all solar Digital Stables devices
#include <VitalSignsTracker.h>
#include <DeviceCommandRecord.h>
#include <LinkAckRecord.h>
#include <Preferences.h>
#include <LoRaRelay.h>  // relay mode (2026-11-11) - see the relay section
#include <DigitalStablesData.h>  // heard from Daffodils (e.g. Pool), for the pump rule
#include <ChinampaData.h>
#include "GloriaPumpRule.h"
#include <ModbusSensorBus.h>  // plug-and-play RS485 sensors (2026-11-25)

// ============================================================
// Pin definitions - Valentino base board
// ============================================================

// LoRa (RA-02 / SX1278) SPI bus - U1 IO12/13/14/15, RESET on IO4, DIO0 on IO35
#define MISO 12
#define MOSI 13
#define SCK 14
#define LoRa_SS 15
#define LORA_RESET 4
#define LORA_DIO0 35

// I2C bus - shared by the RTC, both onboard INA219s and everything on the shield
#define SDA_PIN 21
#define SCL_PIN 22

// PCF8563 RTC 1Hz tick output (input-only pin, used as a once-a-second interrupt)
#define RTC_CLK_OUT 34


// TPL5010 hardware watchdog
#define WATCHDOG_WAKE 25  // input: watchdog asks us to wake/pet it
#define WATCHDOG_DONE 26  // output: pulse high then low to pet the watchdog

// Input-only ADC1 pins used as analog voltage senses
// RTC backup coin cell (CR1220) through the R41(1M)/R46(2M) divider. Build 3 reads it on the
// Valentino ADS1115 AIN1; GPIO36 is no longer connected.
#define RTC_BATT_DIVIDER_R1 1000000.0f  // R41, ohms
#define RTC_BATT_DIVIDER_R2 2000000.0f  // R46, ohms
#define CHEMISTRY_PIN 39   // SENSOR_VN - JP3: R16 10k pull-up to 3V3, jumper to GND; also drives the
                           // BQ24650 TERM_EN pin, see detectBatteryChemistry()

// ============================================================
// Pin definitions - Gloria shield
// (wired through Valentino's J3/J4 expansion headers)
// ============================================================
// Firmware version, shown on the OLED splash at boot and printed on serial. Matches the factory's release number
// (Release v<N> commits, GitHub release <N>): bump it before each export. v5 was the last release before this was added.
#define FIRMWARE_VERSION 33

#define LED_DATA_PIN 16        // WS2812B chain data through R9 330
#define PUMP_RELAY_PIN 17      // Q3 gate; HIGH = relay on = pump allowed to run (NC opens). Only closes if SW1 is closed
#define START_PIN 27           // S2 START, R11 47k pull-up, press = LOW
#define MODE_PIN 5             // SW2 AUTO/MANUAL, R3 47k pull-up
#define SHIELD_POWER_PIN 19    // TPS2051 U4 enable for V50_SW (OLED + LEDs). The schematic says ~EN, but on the
                               // board HIGH = on (TestGloria 2026-11-18; Daffodil drives its TPS2051 the same way)
#define SHIELD_POWER_ON HIGH
#define SHIELD_POWER_OFF LOW
#define SENSOR_J3P2_PIN 33     // digital path of terminal J3 pin 2 (JP5, Q6); analog is U2 AIN0 (JP8)
#define SENSOR_J3P1_PIN 18     // J3 pin 1 (JP6, Q7); analog U2 AIN1 (JP7)
#define SENSOR_J6P2_PIN 32     // J6 pin 2 (JP1, Q1); analog U2 AIN2 (JP3)
#define SENSOR_J6P1_PIN 23     // J6 pin 1 (JP2, Q2); analog U2 AIN3 (JP4)
// This batch's sensor terminals (2026-11-22, assumed for now): flow meter on GPIO23, RS485 sensors on the
// other three through a Clipsall MAX485 board (~RE tied to GND, so it hears its own request as an echo).
#define RS485_TX_PIN SENSOR_J6P2_PIN  // GPIO32 -> Clipsall TX
#define RS485_DE_PIN SENSOR_J3P1_PIN  // GPIO18 -> Clipsall DE, HIGH = transmit
#define RS485_RX_PIN SENSOR_J3P2_PIN  // GPIO33 <- Clipsall RX

#define NUM_STATUS_LEDS 9
#define LED_BRIGHTNESS_MAX 128  // nine WS2812B near 270 mA worst case; the TPS2051 is 500 mA continuous

// ============================================================
// I2C addresses
// ============================================================
#define INA219_SOLAR_ADDR 0x40      // Valentino U8 (A0=GND, A1=GND) - solar input current
#define INA219_BATTERY_ADDR 0x41    // Valentino U9 (A0=VS,  A1=GND) - battery output current
#define GLORIA_ADS_SENSORS_ADDR 0x49  // Gloria U2, ADDR to V50: AIN0-3 = the four sensor terminals (via JP8/JP7/JP3/JP4)
#define GLORIA_ADS_CONFIG_ADDR 0x4A   // Gloria U1, ADDR to SDA: AIN2 config DIP ladder, AIN3 emergency sense
#define GLORIA_ADS_CONFIG_ADDR_ALT 0x4B  // U1 if its ADDR is ever reworked to SCL - whichever answers is used
#define GLORIA_ADS_CH_CONFIG 2
#define GLORIA_ADS_CH_EMERGENCY 3
#define EMERGENCY_DIVIDER_RATIO 3.0f  // R20 200k over R21 100k: relay coil node = pin volts x 3
#define COIL_LIVE_MIN_VOLTS 3.0f      // coil node above this = SW1 closed (about 5 V)
#define OLED_ADDR 0x3C                // OLED1, SSD1309 128x64
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define I2C_CLOCK_HZ 100000           // see the header comment: 400 kHz hangs the bus with U1 fitted
#define VALENTINO_ADS1115_ADDR 0x48 // Valentino U10 - AIN0 thermistor, AIN1 RTC coin cell, AIN2/3 STAT1/2
#define VALENTINO_ADS_CH_THERMISTOR 0  // J5 NTC divider, also the BQ24650 TS pin
#define VALENTINO_ADS_CH_RTC_BATT 1
#define VALENTINO_ADS_CH_STAT1 2       // BQ24650 STAT1, LED D10 "IN PROGRESS"
#define VALENTINO_ADS_CH_STAT2 3       // BQ24650 STAT2, LED D8 "COMPLETE"
// Thermistor divider and STAT thresholds - same values as ValentinoTest, checked on a Build 3 board
#define RAIL_3V3 3.3f
#define NTC_PULLUP_OHMS 5230.0f        // R26 from 3V3 to the thermistor node
#define NTC_PARALLEL_OHMS 30100.0f     // R27 from the thermistor node to GND
#define NTC_NOMINAL_OHMS 10000.0f
#define NTC_BETA 3435.0f               // ASSUMED (103AT-2 type)
#define NTC_MISSING_VOLTS 2.75f        // no thermistor in J5 reads about 2.81 V
#define STAT_UNPOWERED_MAX_VOLTS 0.5f  // measured 0 V with no charger input
#define STAT_ASSERTED_MAX_VOLTS 2.8f   // measured 2.51 V asserted, 3.30 V released
#define VALENTINO_ADS_GAIN_4V096 1  // +-4.096 V; the default +-2.048 V would clip the 3.3 V signals
#define MCP9808_ADDR 0x18           // Valentino U11 - board temperature, A0-A2 to GND
#define MCP9808_REG_AMBIENT 0x05
#define MCP9808_REG_MANUFACTURER 0x06
#define MCP9808_MANUFACTURER_ID 0x0054

// The Adafruit_INA219 library's default begin()/calibration assumes a 0.1ohm shunt. Valentino
// R9/R10 are 2mΩ (solar/battery), so getCurrent_mA() would be wrong; current is computed from raw
// shunt voltage divided by the actual shunt resistance instead, see readSensorData().
#define VALENTINO_SHUNT_OHMS 0.002f  // R9 (solar, U8) and R10 (battery, U9) on Valentino

// ============================================================
// LoRa send tuning (same values as Daffodil.ino's CAD/retry logic)
// ============================================================
#define CAD_RSSI_THRESHOLD -50  // RSSI above this = channel busy; restore to -85 outdoors
#define MAX_RETRIES 5
#define MIN_BACKOFF 500
#define MAX_BACKOFF 1500

// ============================================================
// Solar / power management (same operating-mode taxonomy as Daffodil.ino -
// OPERATING_STATUS_* from CommaRecord.h). Unlike Daffodil (single fixed LiFePO4 cell), Langley
// runs off a 12V battery pack whose chemistry varies by deployment. The actual thresholds/SoC
// curve/sleep-timing logic live in the shared BatteryPowerManager class (DigitalStablesEsp32Lib)
// so Gloria/Tucci (also Valentino-based) can reuse it instead of copy-pasting this per device.
// Chemistry is read from hardware at boot - see detectBatteryChemistry() below - not a compile-
// time selection. Set BATTERY_CAPACITY_MAH to match the battery actually installed before flashing.
// ============================================================
#define BATTERY_CAPACITY_MAH 9000.0  // usable capacity of the installed battery, in mAh (DamPump: 9 Ah lead-acid, 2026-12-10) -
                                     // <-- set to match (e.g. a 7Ah battery = 7000.0)

// NOTE: BATTERY_CAPACITY_MAH only controls firmware's LOW-battery behavior (when to sleep/COMMA).
// The Valentino Build 3 charger (BQ24650) sets the CHARGE voltage in hardware with JP7/JP8
// (configuration guide section 4): both open 13.6 V, either one closed 14.2 V, both closed 14.9 V.
// Firmware cannot read JP7/JP8, so the voltage they set is chosen on the web Power panel to match (2026-12-10, until
// then a #define of 13.6 here: wrong on DamPump, JP7 closed = 14.2 V, so 13.9 V in bulk showed as absorption).
// Preferences "gloria"/"chargeV": 13.6, 14.2 or 14.9; 0 (not set) = by the chemistry jumper JP3: lead-acid 14.2 V,
// LiFePO4 13.6 V. It is only used to name the charge stage (bulk / absorption / float) - the charger does not see it.
#define CHARGE_VOLTS_LEAD_ACID_DEFAULT 14.2f
#define CHARGE_VOLTS_LIFEPO4_DEFAULT 13.6f
float chargeVoltsSet = 0;            // 0 = by chemistry
volatile float chargeVoltsPending = -1;  // from the web page (-1 = none), saved by loop()
float chargeRegulationVolts();
String chargeVoltsWebSet(const String &v);
#define CHARGE_CV_MARGIN_VOLTS 0.25f    // within this of the set voltage = constant-voltage stage
                                        // (allows for the INA219 offset and wiring drop)
#define FLOAT_CURRENT_FRACTION 0.02f    // below 2% of capacity (140 mA for 7 Ah) = battery full
#define FLOAT_SETTLE_MS 60000UL         // current must stay that low for a minute before "float"

uint8_t cloudyThreshold = 70;         // forecast cloudiness % at/above which we enter CLOUDY mode
uint8_t cloudyDutyCyclePercent = 50;  // % of status-LED cycles lit in CLOUDY mode (see updateStatusLed)

// Direct solar-input current below which we're not really harvesting despite it being daytime -
// same role as Daffodil's panelCurrentCloudyThreshold_mA, and forecast-independent: it doesn't
// need a LoRa-relayed forecast to have arrived (or stayed fresh) to catch real overcast/rain.
// Confirmed necessary on 2026-08-19: a heavy-rain morning kept a unit in FULL_MODE for 8+ hours
// (Solar Current pinned at 0-25mA the whole time, Battery Current net-negative/discharging) purely
// because updateOperatingMode() had no forecast-independent cloudy signal - see updateOperatingMode().
// The 2mOhm solar shunt quantizes to ~5mA steps (VALENTINO_SHUNT_OHMS), so 30mA gives a couple of
// steps of margin above the observed 0-25mA rain-morning noise floor. Not yet validated against a
// real clear-sky midday reading - watch for false CLOUDY triggers on a genuinely sunny day.
float solarCurrentCloudyThreshold_mA = 30.0;

// Real, measured voltage on the solar input (INA219) above which we consider power actually
// available right now - true regardless of what the astronomical elevation/forecast calculation
// thinks. That calculation has no way to know about a non-solar DC source (e.g. a bench supply
// or a 19V laptop brick plugged into the solar input to run the unit continuously for testing),
// so a real measured voltage here always wins over it. Well below any real panel/adapter voltage
// (~14-19V seen in practice) but well above what an unpowered/disconnected input floats at.
#define SOLAR_INPUT_PRESENT_VOLTS 15.0f

// ============================================================
// Global objects
// ============================================================
PCF8563TimeManager timeManager(Serial);
Esp32SecretManager secretManager(timeManager);

// Vital signs (reset / sleep / power / TX telemetry), sent after the data pulse - Langley's first
// diagnostics. See VitalSignsTracker.h and Projects/Annabelle/VitalSigns_Design.pdf.
VitalSignsTracker vitalSigns;
const uint32_t FIRMWARE_BUILD = VitalSignsTracker::buildStamp(__DATE__, __TIME__);
#define VITAL_SIGNS_GAP_MS 1000                         // after the data packet, so Annabelle has read it
#define VITAL_SIGNS_AWAKE_INTERVAL_MS (10UL * 60UL * 1000UL)  // only while staying awake (FULL_MODE)
unsigned long lastVitalSignsMs = 0;
GeneralFunctions generalFunctions;
ErrorManager errorManager;

Adafruit_INA219 solarMonitor(INA219_SOLAR_ADDR);
Adafruit_INA219 batteryMonitor(INA219_BATTERY_ADDR);

ADS1115 valentinoADC(VALENTINO_ADS1115_ADDR);

// Gloria shield. U1 is looked for at 0x4A, then 0x4B (see GLORIA_ADS_CONFIG_ADDR_ALT).
ADS1115 shieldSensorADC(GLORIA_ADS_SENSORS_ADDR);
ADS1115 shieldConfigADCatSda(GLORIA_ADS_CONFIG_ADDR);
ADS1115 shieldConfigADCatScl(GLORIA_ADS_CONFIG_ADDR_ALT);
ADS1115 *shieldConfigADC = &shieldConfigADCatSda;
// OLED like Annabelle's (Adafruit_SSD1306 on the SSD1309); clock kept at I2C_CLOCK_HZ during and after transfers.
// U8g2's SSD1309 driver was tried 2026-11-30 and dropped: the white lines were a mechanical fault at the module.
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET, I2C_CLOCK_HZ, I2C_CLOCK_HZ);

CRGB statusLeds[NUM_STATUS_LEDS];

LangleyData langleyData;

// The web page (data/ folder) lives in its own read-only "www" partition, flashed with each
// firmware release - see partitions.csv. Mounted lazily by startWifi(): most wakes are short
// duty-cycle wakes that never start WiFi, so they shouldn't pay for the mount.
fs::LittleFSFS wwwFS;

// Langley's web page and handlers (LangleyWifiManager, shared with Langley - not changed), plus Gloria's
// own /GloriaServlet for the pump rule editor (2026-11-18). The handlers run on the web server task:
// they only read copies and hand changes to loop() (see pumpWebSetRule()), never touch I2C or the pump.
// OLED rotation: seconds each screen is shown. Set on the web page's cog panel (formName SetDisplay), kept in
// Preferences "gloria"/"screenSec". A single byte, so the web task can write it and loop() read it directly.
#define OLED_SCREEN_SECONDS_DEFAULT 4
#define OLED_SCREEN_SECONDS_MIN 1
#define OLED_SCREEN_SECONDS_MAX 60
volatile uint8_t oledScreenSeconds = OLED_SCREEN_SECONDS_DEFAULT;

String oledScreenSecondsSet(const String &value);  // below, with the OLED screens

// RS485 sensor readings to Annabelle: minutes between rounds (2027-01-01, Ari: 10 was too slow, and it must be a
// setting). Cog panel (formName SetSampleTime), kept in Preferences "gloria"/"sampleMin". A single byte, as above.
#define SENSOR_SAMPLE_MINUTES_DEFAULT 5
#define SENSOR_SAMPLE_MINUTES_MAX 60
volatile uint8_t sensorSampleMinutes = SENSOR_SAMPLE_MINUTES_DEFAULT;
String sensorSampleMinutesSet(const String &value);  // below, with the OLED screens

// WiFi at night (2026-12-11, Ari: in summer the battery is in float by 10 am, so there's no reason to cut WiFi at
// night; in winter there may be). On is the default since 2027-01-01 (Ari: the web page is the only way in once the
// unit is in the field); a unit where the switch was saved keeps what was saved. Off = WiFi only in FULL_MODE with
// enough sun.
// On = WiFi stays up at night and when cloudy too, as long as the battery is above the on-demand floor
// (sleepingVoltage() + WIFI_ON_DEMAND_FLOOR_MARGIN_V) - SLEEP and COMMA still drop it. Set on the web page's WiFi
// Config panel (formName SetWifiNight), kept in Preferences "gloria"/"wifiNight". A single bool, so the web task
// can write it and loop() read it directly.
volatile bool wifiAtNight = true;
void wifiAtNightLoad();
String wifiAtNightSet(const String &value);

// Main-screen cards for RS485 values (2026-12-07, Ari: once configured the converter's terminals and the
// ultrasonic must show on the main screen, chosen with a "Show on main screen" checkbox). Kept as one JSON object
// in Preferences "gloria"/"mainCards", keyed "<address>.<terminal>" for a converter terminal, "<address>" for a
// sensor and "flow" for Gloria's own flow meter on GPIO23 (2026-12-09): {"20.1":{"show":true,"name":"Bore flow"},"11":{"show":true,"name":"Trough","empty":1500,"full":300}}
// (empty / full: the ultrasonic's distance in mm to the bottom of an empty trough and to the water when full).
// A pressure terminal in a tank (2026-12-29) also has tank = the water depth in mm when full, and offset = the height
// in mm of the pressure sensor above the tank bottom (may be negative, to trim the reading). With tank set the page
// shows the water level (cm, %) instead of kPa.
// A key not there yet gets the page's default. Read and written only on the web server task.
// "pump" {"show":false} = this Gloria has no pump and "flow" {"show":false} = no flow meter of its own (2027-01-01,
// TopShed: RS485 sensors only). They go from the page, the OLED and the LEDs, and without a pump the relay stays off.
#define MAIN_CARDS_MAX 24
volatile bool pumpFitted = true, flowFitted = true;  // from mainCardsJson; written by setup() and the web task
#define MAIN_CARDS_MAX_JSON 2000
String mainCardsJson;
// The RS485 cards' settings again, as plain numbers for loop() (sendSensorSamples): the web task writes the String
#define CARD_SETTINGS_MAX 16
struct CardSetting {
  uint8_t addr, term;  // term 0 = the whole sensor (the ultrasonic)
  int8_t show;         // -1 = not set: the card's default
  int32_t tank, offset, empty, full;  // mm
};
CardSetting cardSettings[CARD_SETTINGS_MAX];
uint8_t cardSettingCount = 0;
portMUX_TYPE cardSettingsMux = portMUX_INITIALIZER_UNLOCKED;
bool mainCardsLoaded = false;

void mainCardsLoad();  // below, after oledScreenSecondsSet()
String mainCardSet(const String &key, const String *show, const String *name, const String *empty, const String *full,
                   const String *tank, const String *offset);
// Gloria's own flow meter (GPIO23), the cog on the Flow card (2026-12-09) - below, after updateFlow()
String flowWebSetQ(const String &q);
String flowPinSet(const String &value);  // 23 or 32, below with the flow meter
// RS485 rain sensor (2027-01-01) - below, after flowTotalSave()
void rainToJson(JsonObject o);
volatile bool rainResetPending = false;  // the S card's Reset rain; loop() applies it
String flowWebCalibrate(const String &action, const String &litres);
extern volatile bool flowTotalResetPending;  // the Volume card's Reset, applied by loop()
String batteryAlarmWebSet(const String &c);    // the power panel's battery alarm temperature (2026-12-10)

// RS485 sensors - see "RS485 sensors (Modbus RTU), plug and play" further down
HardwareSerial rs485(2);
ModbusSensorBus rs485Bus(rs485, RS485_RX_PIN, RS485_TX_PIN, RS485_DE_PIN);

class GloriaWifiManager : public LangleyWifiManager {
public:
  using LangleyWifiManager::LangleyWifiManager;
  std::function<void(JsonDocument &)> pumpDataProvider;
  std::function<String(const String &, long)> pumpRuleSetter;  // (rule json, authenticator code) -> "" or error
  std::function<String(long)> pumpFaultClearer;                 // (authenticator code) -> "" or error

  void start() {
    LangleyWifiManager::start();
    if (gloriaRoutesAdded) return;
    gloriaRoutesAdded = true;
    asyncWebServer.on("/GloriaServlet", HTTP_GET, [this](AsyncWebServerRequest *request) {
      String formName = request->hasParam("formName") ? request->getParam("formName")->value() : String();
      if (formName == "GetPumpData") {
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument json;
        if (pumpDataProvider) pumpDataProvider(json);
        serializeJson(json, *response);
        request->send(response);
      } else if (formName == "GetSensors") {
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument json;
        rs485Bus.toJson(json.to<JsonObject>());
        mainCardsLoad();
        JsonDocument cards;
        if (!deserializeJson(cards, mainCardsJson)) json["main"] = cards.as<JsonObject>();
        rainToJson(json["rain"].to<JsonObject>());
        serializeJson(json, *response);
        request->send(response);
      } else if (formName == "GetDisplay") {
        request->send(200, "application/json", String("{\"screenSec\":") + oledScreenSeconds + "}");
      } else if (formName == "GetSampleTime") {
        request->send(200, "application/json", String("{\"minutes\":") + sensorSampleMinutes + "}");
      } else if (formName == "GetWifiNight") {
        request->send(200, "application/json", String("{\"on\":") + (wifiAtNight ? "true" : "false") + "}");
      } else {
        request->send(400, "text/plain", "Unknown formName");
      }
    });
    asyncWebServer.on("/GloriaServlet", HTTP_POST, [this](AsyncWebServerRequest *request) {
      String formName = param(request, "formName");
      long code = param(request, "code").toInt();
      String err = "Unknown formName";
      if (formName == "SetPumpRule" && pumpRuleSetter) err = pumpRuleSetter(param(request, "rule"), code);
      else if (formName == "ClearPumpFault" && pumpFaultClearer) err = pumpFaultClearer(code);
      else if (formName == "SetSampleTime") err = sensorSampleMinutesSet(param(request, "minutes"));
      else if (formName == "SetDisplay") err = oledScreenSecondsSet(param(request, "screenSec"));
      else if (formName == "SetWifiNight") err = wifiAtNightSet(param(request, "on"));
      // RS485 sensors: none of these can drive the pump, so no authenticator code
      else if (formName == "ScanSensors") { rs485Bus.requestScan(param(request, "full") == "1"); err = ""; }
      else if (formName == "ForgetSensor") { rs485Bus.requestForget((uint8_t)param(request, "i").toInt()); err = ""; }
      else if (formName == "SetSensorAutoAddress") { rs485Bus.setAutoAddress(param(request, "on") == "1"); err = ""; }
      else if (formName == "SetSensorRole") {
        int8_t role = modbusSensorRoleFromId(param(request, "role").c_str());
        const char *e = role < 0 ? "Unknown role" : rs485Bus.requestSetRole((uint8_t)param(request, "i").toInt(), role);
        err = e ? e : "";
      } else if (formName == "SetSensorAddress") {  // reg / fn empty = the model's (0x07D0 / 06 without a driver)
        String reg = param(request, "reg"), fn = param(request, "fn");
        const char *e = rs485Bus.requestSetAddress((uint8_t)param(request, "i").toInt(), (uint8_t)param(request, "addr").toInt(),
                                                   reg.length() ? (uint16_t)strtol(reg.c_str(), nullptr, 0) : MSB_NO_REGISTER,
                                                   fn.length() ? (uint8_t)strtol(fn.c_str(), nullptr, 0) : 0);
        err = e ? e : "";
      } else if (formName == "SetConverterSetting") {
        // RS485SensorConverter terminal (2026-12-07): addr, t (1-4), and q (flow meter) and / or fullKPa (pressure
        // sensor at 4.5 V); an empty one is left as it is. Same as SetRemoteFlowQ / SetRemotePressureRange.
        String q = param(request, "q"), full = param(request, "fullKPa");
        const char *e = rs485Bus.requestConverterSetting((uint8_t)param(request, "addr").toInt(), (uint8_t)param(request, "t").toInt(),
                                                         q.length() ? q.toFloat() : NAN, full.length() ? full.toFloat() : NAN);
        err = e ? e : "";
      } else if (formName == "SetMainCard") {
        // key ("<address>" or "<address>.<terminal>"), and any of show (0 / 1), name, empty, full, tank, offset (mm)
        String v[6];
        const String *given[6];
        const char *names[6] = {"show", "name", "empty", "full", "tank", "offset"};
        for (uint8_t k = 0; k < 6; k++) {
          const AsyncWebParameter *wp = request->getParam(names[k], true);
          if (wp) v[k] = wp->value();
          given[k] = wp ? &v[k] : nullptr;
        }
        err = mainCardSet(param(request, "key"), given[0], given[1], given[2], given[3], given[4], given[5]);
      } else if (formName == "SetFlowPin") {  // 23 or 32; Gloria restarts to apply it
        err = flowPinSet(param(request, "pin"));
      } else if (formName == "SetFlowQ") {
        // Gloria's own flow meter: q (pulses/s per L/min). Only the reading changes (the no-flow protection looks
        // for any pulse), so no authenticator code - the same as the converter's flow meters.
        err = flowWebSetQ(param(request, "q"));
      } else if (formName == "SetChargeVolts") {  // the power panel: v = 13.6 / 14.2 / 14.9, 0 = by chemistry
        err = chargeVoltsWebSet(param(request, "v"));
      } else if (formName == "SetBatteryAlarm") {  // the power panel: temp (C, 0 = off); loop() applies it
        err = batteryAlarmWebSet(param(request, "temp"));
      } else if (formName == "ResetFlowTotal") {  // the Volume card's Reset; loop() applies it
        flowTotalResetPending = true;
        err = "";
      } else if (formName == "ResetRain") {  // the S card's Reset rain; loop() applies it
        rainResetPending = true;
        err = "";
      } else if (formName == "CalibrateGloriaFlow") {
        // action start | stop (with litres) | cancel; the outcome is GetPumpData's status.calMsg
        err = flowWebCalibrate(param(request, "action"), param(request, "litres"));
      } else if (formName == "CalibrateFlow") {
        // addr, t, action start | stop (with ml) | cancel - CalibrateRemoteFlowStart / Stop; the result is the JSON's calMsg
        String action = param(request, "action");
        uint8_t addr = (uint8_t)param(request, "addr").toInt(), t = (uint8_t)param(request, "t").toInt();
        const char *e = action == "cancel" ? rs485Bus.cancelCalibration(addr, t)
                        : action == "start" ? rs485Bus.requestCalibration(addr, t, false)
                        : action == "stop"  ? rs485Bus.requestCalibration(addr, t, true, param(request, "ml").toFloat())
                                            : "Unknown action";
        err = e ? e : "";
      }
      if (err.length()) request->send(400, "text/plain", err);
      else request->send(200, "text/plain", "ok");
    });
  }

private:
  bool gloriaRoutesAdded = false;
  static String param(AsyncWebServerRequest *request, const char *name) {
    const AsyncWebParameter *p = request->getParam(name, true);
    return p ? p->value() : String();
  }
};
GloriaWifiManager wifiManager(Serial, wwwFS, timeManager, secretManager, langleyData);
bool initiatedWifi = false;   // wifiManager.start() (routes + first connect) has run once
bool wwwMounted = false;
bool wifiRunning = false;
uint16_t wifiWantedSeconds = 0;       // how long wifiAllowed() has been continuously true
unsigned long lastInternetCheckMs = 0;
String ipAddress = "";
volatile bool petWatchdogDuringWifiStart = false;

uint8_t loraSendIntervalSeconds = 60;  // how often we transmit (FULL_MODE) - pulses arrive roughly once
                                       // a second, so several get aggregated into each send (see
                                       // pulseVoltageMin/Max/Sum/CountThisInterval below). Was 10 s until
                                       // 2026-11-11: ~0.9 s on air every 10 s took ~9% of the channel.

// How long to stay awake sampling each duty-cycle wake before calling goToSleep(), which sends the
// wake's one packet - see loop()'s send/sleep block (checked every second since 2026-11-11).
#define AWAKE_WINDOW_SECONDS 30

// Battery current during deep sleep, used by the overnight-mAh accumulator (goToSleep()). The
// INA219 is only read while awake, so the sleep part of each cycle can't be measured by the
// firmware itself. Estimate - replace with a multimeter reading in the battery + lead taken
// between wakes (Valentino Build 3 + Langley, 2026-10-22).
#define SLEEP_CURRENT_MA 3.0f

Timer displayTimer(2);                     // seconds between sensor read + display refresh
Timer sendTimer(loraSendIntervalSeconds);  // seconds between LoRa updates

bool debug = true;
bool foundSolarMonitor = false;
bool foundBatteryMonitor = false;
bool foundBoardTempSensor = false;
bool foundValentinoADC = false;

// Gloria shield state - read in readGloriaShield(), shown on the OLED and the web Power panel only
// (not sent over LoRa yet: Gloria still sends LangleyData).
bool foundOled = false;
bool foundShieldSensorADC = false;
bool foundShieldConfigADC = false;
bool foundSw1Sense = false;  // U1 AIN3 (rev 1) or the config expander's GP5 (rev 2)
bool pumpFaultBlinkOn = true;  // LED 8 flash phase while the no-flow fault is latched
// The colour each status LED stands for, for the web page (GetPumpData "leds"): set by updateStatusLed() whether or
// not the LEDs are lit (night, CLOUDY), black in COMMA / NO_LED. LED 8 holds red, not the flash phase, during a fault.
uint32_t ledMeaning[9] = {0};
bool awakeDark = false;  // awake with the LEDs and OLED off (night / low light), see ledsShow()
uint8_t shieldConfigAddr = GLORIA_ADS_CONFIG_ADDR;
bool shieldPowered = false;
bool pumpRelayOn = false;     // GPIO17 level we drive; the relay only closes if SW1 is closed too
bool startPressed = false;    // debounced in pollGloriaInputs()
bool modeSwitchLow = false;   // SW2 pin LOW; which position is AUTO is decided with the case
float coilNodeVolts = NAN;    // relay coil supply after SW1: about 5 V = SW1 closed
bool emergencyClosed = false; // SW1 closed (normal); false = main switch off, relay cannot close
int16_t configLadderRaw = 0;  // config DIP ladder, U1 AIN2 - table of positions still to be measured
float shieldSensorVolts[4] = { NAN, NAN, NAN, NAN };  // U2 AIN0-3
uint8_t shieldDigital[4] = { 0, 0, 0, 0 };            // GPIO 33, 18, 32, 23

// Valentino charger and battery temperature - web Power panel only, not sent over LoRa (Annabelle
// identifies LangleyData by its size). Read in readSensorData(), copied by fillPowerData().
enum ChargerState { CHARGER_UNKNOWN, CHARGER_NO_INPUT, CHARGER_CHARGING, CHARGER_COMPLETE, CHARGER_SUSPENDED, CHARGER_INVALID };
ChargerState chargerState = CHARGER_UNKNOWN;
float stat1Volts = 0, stat2Volts = 0;

// Charge stage, worked out from the battery voltage and current while the charger is charging.
// The BQ24650 has one regulation voltage: in lead-acid mode (JP3 fitted, termination off) it holds
// it for ever, so "float" here means absorption has tapered to a trickle - the battery is full.
enum ChargeStage { STAGE_NONE, STAGE_BULK, STAGE_ABSORPTION, STAGE_FLOAT, STAGE_COMPLETE };
ChargeStage chargeStage = STAGE_NONE;
unsigned long lowCurrentSinceMs = 0;  // when the charge current first fell below the float level
bool batteryThermistorPresent = false;
float batteryThermistorC = NAN;

// Last VitalSignsRecord built, for the Power panel (same as Daffodil.ino)
VitalSignsRecord lastVitalSigns;
bool haveLastVitalSigns = false;
unsigned long lastVitalSignsBuiltMs = 0;
portMUX_TYPE lastVitalSignsMux = portMUX_INITIALIZER_UNLOCKED;
bool loraActive = false;

volatile bool clockTicked = false;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

float avgRssi = 0;

// ---- Solar / weather (filled in from secretManager in setup(), then held here so
//      updateOperatingMode() can use them every cycle) ----
double latitude = 0, longitude = 0, altitude = 0;
uint8_t minimumEfficiencyForLed = 0;
bool usingSolarPower = true;  // config DIP switch 5 (decodeConfigSwitch()); true if U1 is not fitted
String timezone = "";
char sensor1name[16] = { 0 };
char sensor2name[16] = { 0 };
uint8_t minimumEfficiencyForWifi = 0;

SolarInfo *solarInfo = nullptr;
BatteryPowerManager *batteryPowerManager = nullptr;
RTCInfoRecord currentTimerRecord;
HourlySolarPowerData hourlySolarPowerData;

// Survives deep-sleep reboots (unlike a plain bool) so a COMMA condition isn't silently forgotten
// and re-evaluated from scratch every wake - mirrors Daffodil.ino's rtc_comma_mode. Self-clears
// once a quick voltage check on wake shows recovery - see setup()'s pre-boot check.
RTC_DATA_ATTR bool rtc_comma_mode = false;

// Weather forecast relayed over LoRa from the base station (Langley's WiFi is a local web page
// only, so unlike Daffodil it never calls WeatherForecastManager::downloadWeatherData() directly -
// see processLoraPacket()). SolarInfo keeps its own internal copy once setWeatherForecast() is called;
// this local copy exists only so updateOperatingMode() can inspect forecasts[0].cloudiness.
// RTC_DATA_ATTR so a received forecast survives the deep-sleep reboots goToSleep() now does -
// plain globals would be wiped (re-initialized by setup()) on every wake. Freshness is tracked
// in wall-clock seconds (langleyData.secondsTime), not millis() - millis() resets to 0 on every
// deep-sleep reboot so a millis()-based staleness check would never see real elapsed time.
RTC_DATA_ATTR WeatherForecast weatherForecasts[4];
RTC_DATA_ATTR bool haveWeatherForecast = false;
RTC_DATA_ATTR long lastWeatherForecastSeconds = 0;
// How strongly the last accepted forecast was heard - this unit's link to Annabelle, reported in the
// answer to Paula's ping (LinkAckRecord.gatewayRssi). 0 = none since the last real reset.
RTC_DATA_ATTR int16_t rtc_weatherRssi = 0;
RTC_DATA_ATTR int8_t rtc_weatherSnrQ = 0;
#define WEATHER_FRESH_SECONDS 1860L  // 31 min, same staleness window as Daffodil

// WiFi on demand, same scheme as Daffodil.ino (2026-10-14): a DeviceCommandRecord from Annabelle's
// web page or Paula turns WiFi on for a while regardless of the operating mode (and keeps the unit
// awake for it), or off. See acceptDeviceCommand() and listenForReplies().
#define WIFI_ON_DEMAND_DEFAULT_MIN 15
#define WIFI_ON_DEMAND_MAX_MIN 60
// On-demand WiFi ends when the battery (under load) drops below sleepingVoltage() plus this, so a
// low battery still gets to sleep - Daffodil's 3.20 V floor sits the same way above its 3.12 V.
#define WIFI_ON_DEMAND_FLOOR_MARGIN_V 0.2f
#define WIFI_OFF_SUPPRESS_AUTO_SEC 3600  // after an explicit "off", the automatic start waits this long
#define COMMAND_LISTEN_MS 700            // listen after each VitalSigns: sender's 100 ms + CAD + ~0.19 s on air + margin
#define WEATHER_REPLY_LISTEN_MS 2500     // listen this long instead when the forecast is stale
// 1 = listen after every VitalSigns, day and night. 0 = daylight only: no night cost, a night
// command waits for sunrise.
#define LISTEN_FOR_COMMANDS_AT_NIGHT 1
#define DEVICE_COMMAND_MAX_CLOCK_DIFF_SEC 900
RTC_DATA_ATTR uint32_t wifiOnDemandUntil = 0;        // code-time seconds (getTimeForCodeGeneration), 0 = off
RTC_DATA_ATTR uint32_t wifiAutoSuppressedUntil = 0;  // code-time seconds, see WIFI_OFF_SUPPRESS_AUTO_SEC
bool wifiOffRequested = false;                       // set by acceptDeviceCommand(), acted on in manageWifi()

// Overnight battery-sizing calibration run (see conversation 2026-07-14) - real coulomb-counted
// mAh consumed since sunset, persisted across the deep-sleep reboots goToSleep() does. Armed the
// first sleep after daytime solar efficiency drops <=0.3, frozen again once efficiency recovers
// (sunrise). Reported every send (langleyData.overnightMah) so it's visible live overnight via
// Hippocampus/webapp, to be checked against actual voltage sag the next morning.
RTC_DATA_ATTR float overnightMah = 0.0f;
RTC_DATA_ATTR bool overnightTrackingActive = false;
bool cloudyLedCycleOn = true;    // toggles every status-LED refresh while CLOUDY, see updateStatusLed()

// ============================================================
// Interrupt service routines
// ============================================================
void IRAM_ATTR clockTick() {
  portENTER_CRITICAL_ISR(&mux);
  clockTicked = true;
  portEXIT_CRITICAL_ISR(&mux);
}

// ============================================================
// Helpers
// ============================================================
void resetI2CDevices() {
  Wire.beginTransmission(0x00);  // General Call Address
  Wire.write(0x06);              // Reset command code
  Wire.endTransmission();
  delay(10);
}

// Refreshes every field of langleyData from the live sensors. Mirrors Daffodil.ino's
// readSensorData() - called both on the display-refresh cadence and immediately before
// every LoRa send, so a transmitted packet is never more than a few seconds stale.
//
// devicename/deviceshortname are set once in setup() from secretManager and not touched here.
// operatingStatus is set by updateOperatingMode(); sleepTime/wifiStatus/opMode right before each
// send (sendLangleyData()). rssi/snr are filled in by the receiver.
void readSensorData() {
  if (foundSolarMonitor) {
    // A single instantaneous shunt sample is a bad estimator of Solar Current: the Valentino
    // charger (LM25085, a non-synchronous P-FET+Schottky buck - see
    // Valentino_LM25085_OCP_bugreport.pdf) draws genuinely discontinuous/pulsed input current -
    // current flows from the panel only during the FET's brief on-time each switching cycle, zero
    // the rest of the time. One sample can land anywhere in that cycle. Confirmed on Langley_E
    // 2026-08-22 14:14:54: a single-sample Solar Current of 285mA alongside a simultaneous Battery
    // Current of 715mA implies >180% conversion efficiency - not a real reading, just an aliased
    // snapshot. Average several back-to-back samples (same approach as the RTC battery-voltage
    // read below) to span multiple switching cycles instead of trusting one.
    float solarBusSumV = 0;
    float solarShuntSumMv = 0;
    const uint8_t solarSamples = 20;
    for (uint8_t i = 0; i < solarSamples; i++) {
      solarBusSumV += solarMonitor.getBusVoltage_V();
      solarShuntSumMv += solarMonitor.getShuntVoltage_mV();
      delay(1);
    }
    langleyData.solarVoltage = solarBusSumV / solarSamples;
    langleyData.solarCurrentMa = (solarShuntSumMv / solarSamples) / VALENTINO_SHUNT_OHMS;
  }
  if (foundBatteryMonitor) {
    langleyData.batteryVoltage = batteryMonitor.getBusVoltage_V();
    langleyData.batteryCurrentMa = batteryMonitor.getShuntVoltage_mV() / VALENTINO_SHUNT_OHMS;
    // Gloria has no external battery: LangleyData.externalBatteryVoltage stays 0

    // Estimated runtime via the shared BatteryPowerManager (chemistry-appropriate SoC curve x
    // rated capacity, divided by the present discharge current) - this is still the instantaneous
    // discharge rate, not duty-cycle-averaged, since the awake window between sleeps is brief and
    // roughly constant-load, unlike Daffodil's WiFi-driven variable load.
    // Sign convention here is the opposite of Daffodil's: batteryCurrentMa is positive = charging,
    // so discharging shows up as negative.
    if (langleyData.batteryCurrentMa < -1.0 && batteryPowerManager != nullptr) {
      float dischargeMa = abs(langleyData.batteryCurrentMa);
      langleyData.estimatedRuntime = batteryPowerManager->estimatedRuntimeHours(langleyData.batteryVoltage, dischargeMa);
    } else {
      langleyData.estimatedRuntime = 0.0;  // charging or unknown
    }
  }
  // RTC backup coin-cell (CR1220) voltage, via the R41(1M)/R46(2M) divider on the Valentino
  // ADS1115 AIN1 (Build 3). -1 = ADS1115 not found.
  if (foundValentinoADC) {
    float voltage = valentinoADC.toVoltage(valentinoADC.readADC(VALENTINO_ADS_CH_RTC_BATT));
    langleyData.rtcBatVolt = voltage * (RTC_BATT_DIVIDER_R1 + RTC_BATT_DIVIDER_R2) / RTC_BATT_DIVIDER_R2;
  } else {
    langleyData.rtcBatVolt = -1;
  }

  // Battery thermistor and charger status, from the same ADS1115 (Build 3)
  if (foundValentinoADC) {
    float ntcVolts = valentinoADC.toVoltage(valentinoADC.readADC(VALENTINO_ADS_CH_THERMISTOR));
    batteryThermistorPresent = ntcVolts < NTC_MISSING_VOLTS;
    if (batteryThermistorPresent) {
      float parallelOhms = NTC_PULLUP_OHMS * ntcVolts / (RAIL_3V3 - ntcVolts);
      float ntcOhms = 1.0f / (1.0f / parallelOhms - 1.0f / NTC_PARALLEL_OHMS);
      batteryThermistorC = 1.0f / (1.0f / 298.15f + logf(ntcOhms / NTC_NOMINAL_OHMS) / NTC_BETA) - 273.15f;
    } else {
      batteryThermistorC = NAN;
    }
    // in the data packet (LangleyData.batteryTemperature, 2026-11-12) - until now only on Langley's own page
    langleyData.batteryTemperature = isnan(batteryThermistorC) ? -127.0f : batteryThermistorC;
    stat1Volts = valentinoADC.toVoltage(valentinoADC.readADC(VALENTINO_ADS_CH_STAT1));
    stat2Volts = valentinoADC.toVoltage(valentinoADC.readADC(VALENTINO_ADS_CH_STAT2));
    chargerState = decodeCharger(stat1Volts, stat2Volts);
    updateChargeStage();
  }

  if (foundBoardTempSensor) {
    float boardC = readBoardCelsius();
    if (!isnan(boardC)) langleyData.temperature = boardC;
  }

  langleyData.secondsSinceLastPulse = -1;  // no fence on Gloria
  readGloriaShield();

  langleyData.secondsTime = timeManager.getCurrentTimeInSeconds(currentTimerRecord);

  // Reflect the persisted overnight-mAh total every call, not just right before sleep - goToSleep()
  // is the only other writer of this field, but it's never called while in FULL_MODE, so without
  // this the telemetry showed a stale struct-default 0 for the entire day instead of the previous
  // night's frozen total. See updateOperatingMode() for the matching disarm-on-daylight fix.
  langleyData.overnightMah = overnightMah;

  if (debug) {
    Serial.print("solarV=");
    Serial.print(langleyData.solarVoltage);
    Serial.print(" solarMa=");
    Serial.print(langleyData.solarCurrentMa);
    Serial.print(" battV=");
    Serial.print(langleyData.batteryVoltage);
    Serial.print(" battMa=");
    Serial.print(langleyData.batteryCurrentMa);
    Serial.print(" estRuntimeHrs=");
    Serial.print(langleyData.estimatedRuntime);
    Serial.print(" chem=");
    Serial.print(langleyData.batteryChemistry);
    Serial.print(" rtcBatVolt=");
    Serial.print(langleyData.rtcBatVolt);
    Serial.print(" temp=");
    Serial.print(langleyData.temperature);
    Serial.print(" relay=");
    Serial.print(pumpRelayOn ? "ON" : "off");
    Serial.print(" SW1=");
    Serial.print(foundSw1Sense ? (emergencyClosed ? "closed" : "OPEN") : "n/a");
    Serial.print(" overnightMah=");
    Serial.println(langleyData.overnightMah);
  }
}

// ============================================================
// Gloria shield
// ============================================================
// V50_SW (TPS2051) feeds the OLED and the LEDs only - U1, U2, SW1 and the relay coil are on V50,
// which is always on. Before switching off, the LEDs are sent black so the data line idles low and
// cannot back-power the first LED.
void setShieldPower(bool on) {
  if (!on) {
    FastLED.clear(true);
    if (foundOled) {
      display.clearDisplay();
      display.display();
    }
  }
  digitalWrite(SHIELD_POWER_PIN, on ? SHIELD_POWER_ON : SHIELD_POWER_OFF);
  shieldPowered = on;
}

void setPumpRelay(bool on) {
  pumpRelayOn = on;
  digitalWrite(PUMP_RELAY_PIN, on ? HIGH : LOW);
}

// V50_SW (OLED + LEDs) off for offMs with SDA / SCL held low, then I2C restarted; the caller switches the rail on
// again. 2026-12-07: after an upload the OLED froze with a white haze over the last screen - it still answered on
// I2C (I2CScan) but ignored every command (OledTest included); a reset did not clear it (the rail stays on through
// a reset), a full power-off did. The lines are held low because the pull-ups could otherwise keep the OLED half
// powered through its SDA / SCL pins. SCL goes low first and SDA is released first, so no START / STOP is sent.
#define OLED_POWER_OFF_MS 1000UL
void shieldRailOffWithI2cLow(uint32_t offMs) {
  setShieldPower(false);
  Wire.end();
  pinMode(SCL_PIN, OUTPUT);
  digitalWrite(SCL_PIN, LOW);
  pinMode(SDA_PIN, OUTPUT);
  digitalWrite(SDA_PIN, LOW);
  delay(offMs);
  pinMode(SDA_PIN, INPUT);
  pinMode(SCL_PIN, INPUT);
  delay(5);
  Wire.begin();
  Wire.setClock(I2C_CLOCK_HZ);
}

// OledPowerCycle: the above, then the rail on and the OLED started and redrawn
void oledPowerCycle() {
  shieldRailOffWithI2cLow(OLED_POWER_OFF_MS);
  setShieldPower(true);
  delay(250);  // as in setup(): let V50_SW and the OLED module's own supply settle
  foundOled = oledBegin();
  if (!foundOled) return;
  if (awakeDark) display.ssd1306_command(SSD1306_DISPLAYOFF);
  else updateDisplays();
}

bool oledBegin() {
  if (!i2cDevicePresent(OLED_ADDR)) return false;
  return display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR, true, false);  // Wire already started
}

// The OLED has no reset line. From a cold power-up (2026-11-30, bench supply on the solar input) it came up with a
// white haze or white lines over the text, which a reset (power already steady) cleared - the module was probably
// not ready when setup() initialised it. So it is initialised again a few seconds after boot, then redrawn.
#define OLED_REINIT_AFTER_MS 3000UL
void oledReinitOnce() {
  static bool done = false;
  if (done || millis() < OLED_REINIT_AFTER_MS) return;
  done = true;
  if (!shieldPowered) return;
  bool wasFound = foundOled;
  foundOled = oledBegin();
  if (debug) Serial.printf("OLED re-init: %s\n", foundOled ? "OK" : "NOT FOUND");
  if (!foundOled) return;
  if (awakeDark) {
    display.ssd1306_command(SSD1306_DISPLAYOFF);  // begin() turned it on; awake and dark keeps it off
  } else if (wasFound) {
    updateDisplays();
  } else {
    showSplash();  // missed at boot, so the splash was never shown
  }
}

// Valentino U8 (solar) and U9 (battery). Adafruit_INA219::begin() can be called again: it only creates the I2C
// device the first time. A monitor found once stays found.
void inaMonitorsBegin(bool verbose) {
  bool solarBefore = foundSolarMonitor, batteryBefore = foundBatteryMonitor;
  if (!foundSolarMonitor) foundSolarMonitor = solarMonitor.begin();
  if (!foundBatteryMonitor) foundBatteryMonitor = batteryMonitor.begin();
  if (verbose && foundSolarMonitor != solarBefore) Serial.println("solar INA219 OK");
  if (verbose && foundBatteryMonitor != batteryBefore) Serial.println("battery INA219 OK");
  if (!foundSolarMonitor || !foundBatteryMonitor) {
    if (verbose && !foundSolarMonitor) Serial.println("solar INA219 NOT FOUND");
    if (verbose && !foundBatteryMonitor) Serial.println("battery INA219 NOT FOUND");
    errorManager.setI2CError(I2C_DEVICE0_ERROR);
  }
}

bool i2cDevicePresent(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

// ---- Config DIP switch, read once at boot - the same scheme as Daffodil.ino ----
// Switches 1-4 pick the function, switch 5 is usingSolarPower; a function is the same for both settings of
// switch 5. Written 12345 (switch 1 first), so 00001 = switches 1-4 off, solar on. As an index:
// bit 0 = switch 1 ... bit 4 = switch 5, so 00001 is index 16.
//   0000x = GLORIA_FUN_FLOW_RAIN: flow meter on GPIO23, RS485 sensors (plug and play) on GPIO33/32/18
//
// Two ways to read it:
//  - Rev 2: an MCP23008 at 0x20 (3V3, A0-A2 to GND). GP0-GP4 = switches 1-5 to GND, internal pull-ups,
//    so ON reads 0. GP5 = SW1 sense (coil node through a divider to about 3.3 V, high = closed).
//    GP6/GP7 spare. Read exactly - no table.
//  - Rev 1: the resistor ladder on U1 AIN2. The reading is matched to the closest of 32 reference values:
//    the table SweepConfig measured on this board (kept in Preferences "gloria"/"cswTable"), or else
//    CSW_DEFAULT_TABLE below. CSW_DEFAULT_TABLE is Daffodil's battery-attached sweep (same ADS1115 gain 0,
//    ladder pull-up on a 5 V rail) until a Gloria sweep replaces it; board 2 read about 8340 at 00000,
//    which agrees with its 8326. Positions 01110x/11110x are estimated, and 01111/11111 cannot be told apart.
#define GLORIA_FUN_FLOW_RAIN 1
#define GLORIA_FUN_UNASSIGNED 0
#define CSW_POSITIONS 32
#define CSW_SAMPLES 8          // averaged, as Daffodil: a single read can land on the wrong position
#define CSW_WEAK_MARGIN 150    // closest two table values nearer than this = an unreliable position
#define CONFIG_EXPANDER_ADDR 0x20
#define EXPANDER_SW1_BIT 5
const int16_t CSW_DEFAULT_TABLE[CSW_POSITIONS] = {
  // solar off: 0000 1000 0100 1100 0010 1010 0110 1110 0001 1001 0101 1101 0011 1011 0111 1111
  8326, 8140, 7950, 7758, 7581, 7379, 7174, 6965, 6689, 6469, 6181, 6012, 5800, 5558, 5300, 5060,
  // solar on
  4806, 4541, 4271, 3993, 3737, 3445, 3147, 2841, 2437, 2111, 1804, 1433, 1116, 753, -3, -3
};
int16_t cswTable[CSW_POSITIONS];
bool cswTableFromSweep = false;
bool foundConfigExpander = false;
uint8_t configPosition = 0;     // 0-31, see above
int16_t configPositionMargin = 0;  // ladder only: how much closer the chosen position was than the next one
uint8_t gloriaFunction = GLORIA_FUN_FLOW_RAIN;
bool configSwitchRead = false;  // false = neither U1 nor the expander found, defaults used

String configPositionText(uint8_t pos) {
  char t[6];
  for (int k = 0; k < 5; k++) t[k] = (pos >> k) & 1 ? '1' : '0';
  t[5] = 0;
  return String(t);
}

// MCP23008 registers: IODIR 0x00 (reset 0xFF = all inputs), GPPU 0x06, GPIO 0x09
bool expanderWrite(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(CONFIG_EXPANDER_ADDR);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

int expanderRead(uint8_t reg) {
  Wire.beginTransmission(CONFIG_EXPANDER_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return -1;
  if (Wire.requestFrom((uint8_t)CONFIG_EXPANDER_ADDR, (uint8_t)1) != 1) return -1;
  return Wire.read();
}

bool configExpanderBegin() {
  if (!i2cDevicePresent(CONFIG_EXPANDER_ADDR)) return false;
  if (expanderRead(0x00) != 0xFF) return false;  // IODIR: an MCP23008 left at reset has every pin an input
  return expanderWrite(0x06, 0x1F);               // pull-ups on the five DIP inputs only (GP5 has its divider)
}

void cswTableLoad() {
  Preferences p;
  p.begin("gloria", true);
  cswTableFromSweep = p.getBytes("cswTable", cswTable, sizeof(cswTable)) == sizeof(cswTable);
  p.end();
  if (!cswTableFromSweep) memcpy(cswTable, CSW_DEFAULT_TABLE, sizeof(cswTable));
}

int16_t readConfigLadderAveraged() {
  int32_t sum = 0;
  for (int i = 0; i < CSW_SAMPLES; i++) sum += shieldConfigADC->readADC(GLORIA_ADS_CH_CONFIG);
  return (int16_t)(sum / CSW_SAMPLES);
}

void decodeConfigSwitch() {
  configSwitchRead = true;
  if (foundConfigExpander) {
    int g = expanderRead(0x09);
    if (g >= 0) configPosition = (uint8_t)(~g) & 0x1F;  // ON = closed to GND = 0
    else configSwitchRead = false;
  } else if (foundShieldConfigADC) {
    cswTableLoad();
    configLadderRaw = readConfigLadderAveraged();
    int32_t best = INT32_MAX, second = INT32_MAX;
    for (uint8_t i = 0; i < CSW_POSITIONS; i++) {
      int32_t d = abs((int32_t)configLadderRaw - cswTable[i]);
      if (d < best) { second = best; best = d; configPosition = i; }
      else if (d < second) second = d;
    }
    configPositionMargin = (int16_t)min(second - best, (int32_t)INT16_MAX);
  } else {
    configSwitchRead = false;
  }
  if (!configSwitchRead) {
    gloriaFunction = GLORIA_FUN_FLOW_RAIN;
    usingSolarPower = true;
    Serial.println("Config DIP: not readable (no U1, no expander) - flow meter + RS485 sensors, solar (defaults)");
    return;
  }
  usingSolarPower = (configPosition >> 4) & 1;
  gloriaFunction = (configPosition & 0x0F) == 0 ? GLORIA_FUN_FLOW_RAIN : GLORIA_FUN_UNASSIGNED;
  if (foundConfigExpander) {
    Serial.printf("Config DIP (expander) %s", configPositionText(configPosition).c_str());
  } else {
    Serial.printf("Config DIP raw %d -> %s (%s table, margin %d%s)", configLadderRaw, configPositionText(configPosition).c_str(),
                  cswTableFromSweep ? "swept" : "default", configPositionMargin,
                  configPositionMargin < CSW_WEAK_MARGIN ? " - WEAK, check the switch" : "");
  }
  Serial.printf(" -> %s, %s\n", gloriaFunction == GLORIA_FUN_FLOW_RAIN ? "flow meter + RS485 sensors" : "UNASSIGNED position (flow meter + RS485 sensors used)",
                usingSolarPower ? "solar" : "not solar");
}

// ---- SweepConfig: measure the 32 ladder positions of this board (rev 1, U1 fitted) ----
// SweepConfig starts at 00000 and asks for each position in turn; set the switches, then send Next.
// SweepConfig#back redoes the previous one, SweepConfig#stop abandons it, SweepConfig#clear goes back to
// CSW_DEFAULT_TABLE. At the end the table is saved (used from the next boot) and printed, ready to paste
// into CSW_DEFAULT_TABLE. Sweep with the battery attached, as the unit will run.
int8_t sweepIndex = -1;  // -1 = not sweeping
int16_t sweepRaw[CSW_POSITIONS];

void sweepPrompt() {
  Serial.printf("SweepConfig %d/%d: set the switches to %s (12345, 1 = ON), then send Next\n", sweepIndex + 1, CSW_POSITIONS,
                configPositionText(sweepIndex).c_str());
}

void sweepFinish() {
  Serial.println("SweepConfig done. Position  raw   closest other (counts)");
  int16_t weakest = INT16_MAX;
  for (uint8_t i = 0; i < CSW_POSITIONS; i++) {
    int16_t nearest = INT16_MAX;
    uint8_t nearestPos = 0;
    for (uint8_t j = 0; j < CSW_POSITIONS; j++) {
      if (j == i) continue;
      int16_t d = abs(sweepRaw[i] - sweepRaw[j]);
      if (d < nearest) { nearest = d; nearestPos = j; }
    }
    if (nearest < weakest) weakest = nearest;
    Serial.printf("  %s  %6d   %s %d%s\n", configPositionText(i).c_str(), sweepRaw[i], configPositionText(nearestPos).c_str(), nearest,
                  nearest < CSW_WEAK_MARGIN ? "  <- too close to tell apart" : "");
  }
  Serial.println("const int16_t CSW_DEFAULT_TABLE[CSW_POSITIONS] = {");
  for (uint8_t i = 0; i < CSW_POSITIONS; i++) Serial.printf("%s%d%s", i % 16 == 0 ? "  " : "", sweepRaw[i], i == CSW_POSITIONS - 1 ? "\n" : i % 16 == 15 ? ",\n" : ", ");
  Serial.println("};");
  Preferences p;
  p.begin("gloria", false);
  p.putBytes("cswTable", sweepRaw, sizeof(sweepRaw));
  p.end();
  memcpy(cswTable, sweepRaw, sizeof(cswTable));
  cswTableFromSweep = true;
  Serial.printf("Saved - used from the next boot. Narrowest gap %d counts.\n", weakest);
  sweepIndex = -1;
}

void sweepCommand(const String &arg) {
  if (arg.equalsIgnoreCase("clear")) {
    Preferences p;
    p.begin("gloria", false);
    p.remove("cswTable");
    p.end();
    sweepIndex = -1;
    Serial.println("SweepConfig: saved table removed - CSW_DEFAULT_TABLE from the next boot");
    return;
  }
  if (arg.equalsIgnoreCase("stop")) {
    sweepIndex = -1;
    Serial.println("SweepConfig stopped, nothing saved");
    return;
  }
  if (!foundShieldConfigADC) {
    Serial.println("SweepConfig: U1 not found - nothing to sweep (an expander needs no table)");
    return;
  }
  if (arg.equalsIgnoreCase("back")) {
    if (sweepIndex > 0) sweepIndex--;
    if (sweepIndex >= 0) sweepPrompt();
    return;
  }
  sweepIndex = 0;
  sweepPrompt();
}

void sweepNext() {
  if (sweepIndex < 0) {
    Serial.println("Next: no SweepConfig running");
    return;
  }
  sweepRaw[sweepIndex] = readConfigLadderAveraged();
  Serial.printf("  %s = %d\n", configPositionText(sweepIndex).c_str(), sweepRaw[sweepIndex]);
  if (++sweepIndex >= CSW_POSITIONS) sweepFinish();
  else sweepPrompt();
}

// I2CScan (serial, 2026-11-27): which addresses answer, named, and whether SDA / SCL idle high - for finding U1 / U2
// without a meter. Then tries U1 and U2 again; if they answer now, SW1 sense and the analog inputs come back without
// a reboot.
const char *i2cDeviceName(uint8_t a) {
  switch (a) {
    case 0x18: return "MCP9808 board temperature (Valentino)";
    case 0x20: return "config expander MCP23008 (Gloria rev 2)";
    case 0x3C: return "OLED";
    case 0x3D: return "OLED (DC high)";
    case 0x40: return "INA219 solar (Valentino)";
    case 0x41: return "INA219 battery (Valentino)";
    case 0x48: return "ADS1115 Valentino (coin cell, thermistor, charger)";
    case 0x49: return "ADS1115 U2 Gloria sensor inputs";
    case 0x4A: return "ADS1115 U1 Gloria config DIP + SW1 (ADDR to SDA)";
    case 0x4B: return "ADS1115 U1 Gloria (ADDR to SCL)";
    case 0x51: return "PCF8563 RTC (Valentino)";
    default: return "unknown";
  }
}

void i2cScan() {
  // idle levels: both lines have pull-ups, so a low one means a device holds the bus or the pull-up is missing
  int sda = gpio_get_level((gpio_num_t)SDA_PIN), scl = gpio_get_level((gpio_num_t)SCL_PIN);
  Serial.printf("I2C idle: SDA %s  SCL %s  (clock %lu Hz)\n", sda ? "high" : "LOW (stuck?)", scl ? "high" : "LOW (stuck?)",
                (unsigned long)Wire.getClock());
  uint8_t found = 0;
  for (uint8_t a = 0x08; a < 0x78; a++) {
    Wire.beginTransmission(a);
    uint8_t err = Wire.endTransmission();
    if (err == 0) {
      Serial.printf("  0x%02X  %s\n", a, i2cDeviceName(a));
      found++;
    } else if (err != 2) {  // 2 = no answer to the address; anything else is a bus error worth seeing
      Serial.printf("  0x%02X  bus error %u\n", a, err);
    }
  }
  Serial.printf("%u device(s). Expected on Gloria rev 1: 0x18 0x3C 0x40 0x41 0x48 0x49 (U2) 0x4A (U1) 0x51\n", found);

  shieldAdcsBegin(true);
}

// Looks for U2 (0x49) and U1 (0x4A, or 0x4B if its ADDR was moved to SCL) and sets them up. Only adds: a chip found
// once stays found. Call with V50_SW on - 2026-11-27 both were NOT FOUND at every boot while the check ran before
// setShieldPower(true), and found as soon as the rail was on (I2CScan). Returns true when both are there.
bool shieldAdcsBegin(bool verbose) {
  if (!foundShieldSensorADC && shieldSensorADC.begin()) {
    shieldSensorADC.setGain(0);  // +-6.144 V: the sensors and the ADS1115 run from 5 V
    foundShieldSensorADC = true;
    if (verbose) Serial.println("U2 found: the sensor inputs are read");
  }
  if (!foundShieldConfigADC) {
    if (i2cDevicePresent(GLORIA_ADS_CONFIG_ADDR_ALT)) {
      shieldConfigADC = &shieldConfigADCatScl;
      shieldConfigAddr = GLORIA_ADS_CONFIG_ADDR_ALT;
    } else {
      shieldConfigADC = &shieldConfigADCatSda;
      shieldConfigAddr = GLORIA_ADS_CONFIG_ADDR;
    }
    if (shieldConfigADC->begin()) {
      shieldConfigADC->setGain(0);
      foundShieldConfigADC = true;
      if (verbose) Serial.println("U1 found: SW1 is read");
    }
  }
  foundSw1Sense = foundShieldConfigADC || foundConfigExpander;
  if (verbose) Serial.printf("Gloria U2 0x%02X %s, U1 0x%02X %s\n", GLORIA_ADS_SENSORS_ADDR, foundShieldSensorADC ? "OK" : "NOT FOUND",
                             shieldConfigAddr, foundShieldConfigADC ? "OK" : "NOT FOUND");
  return foundShieldSensorADC && foundShieldConfigADC;
}

// The main switch SW1 is known to be off. False when it cannot be read (U1 / expander missing): the pump may run.
bool mainSwitchOff() { return foundSw1Sense && !emergencyClosed; }

// U1 (config DIP + emergency sense) and U2 (sensor inputs), and the four digital inputs.
void readGloriaShield() {
  if (foundShieldConfigADC) {
    coilNodeVolts = shieldConfigADC->toVoltage(shieldConfigADC->readADC(GLORIA_ADS_CH_EMERGENCY)) * EMERGENCY_DIVIDER_RATIO;
    emergencyClosed = coilNodeVolts > COIL_LIVE_MIN_VOLTS;
    configLadderRaw = shieldConfigADC->readADC(GLORIA_ADS_CH_CONFIG);
  } else if (foundConfigExpander) {
    int g = expanderRead(0x09);
    if (g >= 0) emergencyClosed = (g >> EXPANDER_SW1_BIT) & 1;
  }
  if (foundShieldSensorADC) {
    for (uint8_t ch = 0; ch < 4; ch++) shieldSensorVolts[ch] = shieldSensorADC.toVoltage(shieldSensorADC.readADC(ch));
  }
  shieldDigital[0] = digitalRead(SENSOR_J3P2_PIN);
  shieldDigital[1] = digitalRead(SENSOR_J3P1_PIN);
  shieldDigital[2] = digitalRead(SENSOR_J6P2_PIN);
  shieldDigital[3] = digitalRead(SENSOR_J6P1_PIN);
}

// START and AUTO/MANUAL, debounced; called every loop() iteration. Only reported for now - the pump
// logic that uses them is still to be written.
#define SWITCH_DEBOUNCE_MS 30
void pollGloriaInputs() {
  static bool startRaw = false, modeRaw = false;
  static uint32_t startChangedMs = 0, modeChangedMs = 0;
  uint32_t now = millis();
  bool start = digitalRead(START_PIN) == LOW;
  if (start != startRaw) {
    startRaw = start;
    startChangedMs = now;
  } else if (startRaw != startPressed && now - startChangedMs >= SWITCH_DEBOUNCE_MS) {
    startPressed = startRaw;
    if (debug) Serial.printf("START %s\n", startPressed ? "pressed" : "released");
    if (startPressed) onStartPressed();
  }
  bool modeLow = digitalRead(MODE_PIN) == LOW;
  if (modeLow != modeRaw) {
    modeRaw = modeLow;
    modeChangedMs = now;
  } else if (modeRaw != modeSwitchLow && now - modeChangedMs >= SWITCH_DEBOUNCE_MS) {
    modeSwitchLow = modeRaw;
    if (debug) Serial.printf("Mode switch: pin %s\n", modeSwitchLow ? "LOW" : "HIGH");
  }
}

// ============================================================
// Pump control - the user's rule for AUTO, START for MANUAL, and the protections. See GloriaPumpRule.h.
// ============================================================
// Flow meter pin, per device (Preferences "gloria"/"flowPin", 2026-12-15): GPIO23 (J6 pin 1, JP2 closed, JP4 open) by
// default, or GPIO32 (J6 pin 2, JP1 closed, JP3 open) when the JP2 path is broken - DampPump's J6 pin 1 stayed at
// 0 V with JP2 closed, so its meter moved to GPIO32. GPIO32 is the RS485 TX, so the RS485 sensors are off then.
// Set with SetFlowPin#23|32 or the Flow card's cog; Gloria restarts to apply it.
uint8_t flowPin = SENSOR_J6P1_PIN;
volatile bool flowPinRestartPending = false;
bool rs485Enabled() { return flowPin != RS485_TX_PIN; }
void flowPinLoad() {
  Preferences p;
  p.begin("gloria", true);
  uint8_t v = p.getUChar("flowPin", SENSOR_J6P1_PIN);
  p.end();
  flowPin = v == RS485_TX_PIN ? RS485_TX_PIN : SENSOR_J6P1_PIN;
}
String flowPinSet(const String &value) {
  int v = value.toInt();
  if (v != SENSOR_J6P1_PIN && v != RS485_TX_PIN) return "flow pin must be 23 or 32";
  Preferences p;
  p.begin("gloria", false);
  p.putUChar("flowPin", (uint8_t)v);
  p.end();
  if (v != flowPin) flowPinRestartPending = true;  // loop() restarts: the interrupt and the RS485 UART are set at boot
  return "";
}
volatile uint32_t flowPulses = 0;
void IRAM_ATTR flowPulseISR() {
  flowPulses++;
}
float flowRateLpm = 0;      // over the last second
// Litres since the Volume card's Reset (2026-12-09, as Daffodil's Volume card for Pool / PipeSplit; until then since
// boot). Kept in Preferences "gloria"/"flowTotal" every 10 min while it grows, at a Reset and before a COMMA sleep, so
// a restart loses at most 10 minutes; "flowSince" = the Reset's time (epoch s as langleyData.secondsTime, 0 = unknown).
float flowTotalLitres = 0;
uint32_t flowTotalSince = 0;
volatile bool flowTotalResetPending = false;
#define FLOW_TOTAL_SAVE_MS 600000UL

// ---- Battery over-temperature alarm (2026-12-10) ----
// The battery thermistor at or above batteryAlarmC (set on the power panel, Preferences "gloria"/"batAlarmC", default
// 45 C: the charging limit of both LiFePO4 and lead-acid) is an emergency: a red banner on the web page, batteryHot in
// GloriaData, and a LoRa send straight away (not at the next scheduled one), repeated at least every 5 min while hot.
// Clears 2 C below the threshold, so it does not flap. 0 = off. Nothing to do with the pump, so no authenticator code.
#define BATTERY_ALARM_DEFAULT_C 45.0f
#define BATTERY_ALARM_MIN_C 20.0f
#define BATTERY_ALARM_MAX_C 80.0f
#define BATTERY_ALARM_HYSTERESIS_C 2.0f
#define BATTERY_HOT_RESEND_MS 300000UL
float batteryAlarmC = BATTERY_ALARM_DEFAULT_C;
volatile bool batteryAlarmPendingSet = false;  // from the web page, applied (and saved) by loop()
volatile float batteryAlarmPending = 0;
bool batteryHot = false;
bool batteryHotSendDue = false;  // changed since the last send: send now
uint32_t batteryHotSentMs = 0;
void flowTotalSave();
bool rtcLostPower();

// Bucket calibration (2026-12-09, the cog on the web page's Flow card; CalibrateFlowStart / Stop on serial). Start
// notes the pulse count; Stop, with the litres caught, gives q = pulses / (60 x litres). The flow rate drops out, so
// a solar pump's changing flow does not matter. The new q goes through flowQPending to loop(), which saves the rule.
volatile bool flowCalActive = false;
volatile uint32_t flowCalStartPulses = 0;
volatile uint32_t flowCalStartMs = 0;
char flowCalMsg[96] = "";
volatile bool flowQPendingSet = false;
volatile float flowQPending = 0;
#define FLOW_Q_MIN 0.01f
#define FLOW_Q_MAX 1000.0f
#define FLOW_CAL_MIN_PULSES 20

PumpRule pumpRule;
Preferences gloriaPrefs;

// Every device Gloria has heard: its last packet as raw bytes, under its name (as Daffodil's Viewer).
constexpr size_t heardMaxSize(size_t a, size_t b) {
  return a > b ? a : b;
}
#define HEARD_RAW_MAX heardMaxSize(sizeof(DigitalStablesData), heardMaxSize(sizeof(ChinampaData), sizeof(LangleyData)))
struct HeardDevice {
  bool used;
  uint8_t type;
  uint32_t atMs;  // millis() when heard - Gloria stays awake while it runs the rule
  int16_t rssi;
  char name[HEARD_NAME_LEN];
  uint8_t raw[HEARD_RAW_MAX];
};
HeardDevice heardDevices[HEARD_MAX_DEVICES];
portMUX_TYPE heardMux = portMUX_INITIALIZER_UNLOCKED;  // the web task copies the table (fillPumpData)

// Changes from the web page, applied by loop() (pumpApplyWebChanges) - the web task never changes the rule itself
PumpRule pumpRulePending;
volatile bool pumpRulePendingSet = false;
volatile bool pumpFaultClearPending = false;
portMUX_TYPE pumpRuleMux = portMUX_INITIALIZER_UNLOCKED;

extern int loraRxRssi;  // defined with the LoRa receive buffer below
PumpReason pumpReason = PUMP_IDLE;
bool pumpDataStale = false;    // all LEDs yellow
bool pumpDryRunFault = false;  // LED 8 flashes red
uint32_t pumpOnSinceMs = 0;
uint32_t flowZeroSinceMs = 0;
// solarPump (GloriaPumpRule.h): no-flows in a row with the sun up, and when the last one was
uint8_t solarNoFlowTries = 0;
uint32_t solarNoFlowAtMs = 0;

const char *pumpReasonText(PumpReason r) {
  switch (r) {
    case PUMP_IDLE: return "idle";
    case PUMP_ON_AUTO: return "rule holds";
    case PUMP_ON_MANUAL: return "START";
    case PUMP_OFF_STOP_RULE: return "stop rule";
    case PUMP_OFF_NO_RULE: return "no rule set";
    case PUMP_OFF_STALE: return "data stale";
    case PUMP_OFF_DRY_RUN: return "NO FLOW";
    case PUMP_OFF_LOW_BATTERY: return "battery low";
    case PUMP_OFF_MANUAL_TIME: return "time limit";
    case PUMP_OFF_MANUAL_LOW_V: return "battery min";
    case PUMP_OFF_NO_SUN: return "waiting for sun";
    case PUMP_OFF_NO_FLOW_RETRY: return "no flow, retry";
    default: return "?";
  }
}

bool autoMode() {
  return modeSwitchLow == pumpRule.autoWhenLow;
}

bool batteryTooLowToPump() {
  return langleyData.operatingStatus == OPERATING_STATUS_SLEEP || langleyData.operatingStatus == OPERATING_STATUS_COMMA;
}

int pumpTypeIndex(const char *id) {
  for (uint8_t i = 0; i < PUMP_RULE_TYPE_COUNT; i++)
    if (strcmp(PUMP_RULE_TYPES[i].id, id) == 0) return i;
  return -1;
}

int pumpFieldIndex(int type, const char *id) {
  for (uint8_t i = 0; i < PUMP_RULE_FIELD_COUNT; i++)
    if (PUMP_RULE_FIELDS[i].type == type && strcmp(PUMP_RULE_FIELDS[i].id, id) == 0) return i;
  return -1;
}

int pumpOpIndex(const char *op) {
  for (uint8_t i = 0; i < 4; i++)
    if (strcmp(PUMP_OP_TEXT[i], op) == 0) return i;
  return -1;
}

// processLoraPacket(): a packet from a device the rule can use. Kept under the device's name - the
// same device again replaces its entry, a new one takes an empty or the oldest entry.
void heardRecord(uint8_t type, const char *name, size_t nameLen, const void *data, size_t len) {
  char n[HEARD_NAME_LEN];
  size_t k = 0;
  for (; k < nameLen && k < HEARD_NAME_LEN - 1 && name[k]; k++) {
    // 2026-12-10: a corrupted packet got past the TOTP code and the 1-byte XOR checksum on DamPump and left
    // "[|q\xf7\xf6\x01?her" in this list. The raw 0x01 made GetPumpData invalid JSON, so the page showed no
    // Pump / Flow / Volume cards. A real device name is printable ASCII: anything else is a bad packet, dropped.
    if ((uint8_t)name[k] < 0x20 || (uint8_t)name[k] > 0x7e) {
      if (debug) Serial.println(" pump rule: packet ignored, device name not printable (corrupted)");
      return;
    }
    n[k] = name[k];
  }
  n[k] = 0;
  while (k > 0 && n[k - 1] == ' ') n[--k] = 0;
  if (!n[0]) return;  // no name: the rule could never refer to it
  int slot = -1, oldest = 0;
  for (int i = 0; i < HEARD_MAX_DEVICES; i++) {
    if (heardDevices[i].used && heardDevices[i].type == type && strcmp(heardDevices[i].name, n) == 0) {
      slot = i;
      break;
    }
    if (!heardDevices[i].used || (heardDevices[oldest].used && heardDevices[i].atMs < heardDevices[oldest].atMs)) oldest = i;
  }
  if (slot < 0) slot = oldest;
  portENTER_CRITICAL(&heardMux);
  HeardDevice &h = heardDevices[slot];
  h.used = true;
  h.type = type;
  h.atMs = millis();
  h.rssi = (int16_t)loraRxRssi;
  strcpy(h.name, n);
  memset(h.raw, 0, sizeof(h.raw));
  memcpy(h.raw, data, len < sizeof(h.raw) ? len : sizeof(h.raw));
  portEXIT_CRITICAL(&heardMux);
  if (debug) Serial.printf(" pump rule: heard %s %s (%d dBm)\n", PUMP_RULE_TYPES[type].name, n, (int)loraRxRssi);
}

int heardFind(uint8_t type, const char *name) {
  for (int i = 0; i < HEARD_MAX_DEVICES; i++)
    if (heardDevices[i].used && heardDevices[i].type == type && strcmp(heardDevices[i].name, name) == 0) return i;
  return -1;
}

// A level from a sonar distance: measured is the distance down to the surface (as Daffodil's Viewer). The % is of
// fullDepth when the device sends one (a Daffodil's Level Setup "Full depth", troughlevelmaximumcm - the same maths
// as the website and the Pi's "Trough Level"), else of the whole height. 2026-11-27: Pool at 128 cm showed 63.4 %
// (of the 201.8 cm sensor height) here and 95 % (of its 135 cm full depth) on the Pi.
bool levelFrom(float measured, float height, bool percent, float &v, float fullDepth = 0) {
  if (measured <= 0 || height <= 0) return false;  // -99 = no reading
  v = height - measured;
  if (v < 0) v = 0;
  if (percent) v = v / (fullDepth > 0 ? fullDepth : height) * 100.0f;
  return true;
}

// A field's value from a device's last packet. False when the packet has no reading for it.
bool heardFieldValue(uint8_t fi, const uint8_t *raw, float &v) {
  switch (PUMP_RULE_FIELDS[fi].type) {
    case PUMP_RULE_TYPE_DAFFODIL:
      {
        DigitalStablesData d;
        memcpy(&d, raw, sizeof(d));
        switch (fi) {
          case PF_DA_LEVEL_CM: return levelFrom(d.measuredHeight, d.maximumScepticHeight, false, v);
          case PF_DA_LEVEL_PCT: return levelFrom(d.measuredHeight, d.maximumScepticHeight, true, v, d.troughlevelmaximumcm);
          case PF_DA_FLOW1: v = d.flowRate; return v >= 0;
          case PF_DA_FLOW2: v = d.flowRate2; return v >= 0;
          case PF_DA_OUTDOOR_TEMP: v = d.outdoortemperature; return v != -99;
        }
        return false;
      }
    case PUMP_RULE_TYPE_CHINAMPA:
      {
        ChinampaData c;
        memcpy(&c, raw, sizeof(c));
        switch (fi) {
          case PF_CH_SUMP_LEVEL_CM: return levelFrom(c.sumpTroughMeasuredHeight, c.sumpTroughHeight, false, v);
          case PF_CH_SUMP_LEVEL_PCT: return levelFrom(c.sumpTroughMeasuredHeight, c.sumpTroughHeight, true, v);
          case PF_CH_FISH_LEVEL_CM: return levelFrom(c.fishTankMeasuredHeight, c.fishTankHeight, false, v);
          case PF_CH_FISH_LEVEL_PCT: return levelFrom(c.fishTankMeasuredHeight, c.fishTankHeight, true, v);
          case PF_CH_PUMP_FLOW: v = c.pumpflowRate; return v >= 0;
          case PF_CH_FISH_OUTFLOW: v = c.fishtankoutflowflowRate; return v >= 0;
          case PF_CH_OUTDOOR_TEMP: v = c.outdoortemperature; return v != -99;
        }
        return false;
      }
    case PUMP_RULE_TYPE_LANGLEY:
      {
        LangleyData l;
        memcpy(&l, raw, sizeof(l));
        if (fi == PF_LA_TEMP) {
          v = l.temperature;
          return v != -99;
        }
        if (fi == PF_LA_BATTERY) {
          v = l.batteryVoltage;
          return v > 0;
        }
        return false;
      }
  }
  return false;
}

#define COND_FALSE 0
#define COND_TRUE 1
#define COND_NO_DATA 2
uint8_t pumpConditionEval(const PumpCondition &c, float &value) {
  int i = heardFind(PUMP_RULE_FIELDS[c.field].type, c.device);
  if (i < 0) return COND_NO_DATA;
  if (millis() - heardDevices[i].atMs > (uint32_t)pumpRule.staleSec * 1000UL) return COND_NO_DATA;
  if (!heardFieldValue(c.field, heardDevices[i].raw, value)) return COND_NO_DATA;
  switch (c.op) {
    case PUMP_OP_LT: return value < c.value ? COND_TRUE : COND_FALSE;
    case PUMP_OP_LE: return value <= c.value ? COND_TRUE : COND_FALSE;
    case PUMP_OP_GT: return value > c.value ? COND_TRUE : COND_FALSE;
    case PUMP_OP_GE: return value >= c.value ? COND_TRUE : COND_FALSE;
  }
  return COND_NO_DATA;
}

String pumpConditionsParse(JsonArrayConst list, PumpCondition *dst, uint8_t &count, const char *which) {
  count = 0;
  if (list.size() > PUMP_RULE_MAX_CONDITIONS) return String("more than ") + PUMP_RULE_MAX_CONDITIONS + " " + which + " conditions";
  for (JsonObjectConst c : list) {
    int type = pumpTypeIndex(c["t"] | "");
    if (type < 0) return String(which) + ": unknown device type \"" + (const char *)(c["t"] | "") + "\"";
    int field = pumpFieldIndex(type, c["f"] | "");
    if (field < 0) return String(which) + ": unknown variable \"" + (const char *)(c["f"] | "") + "\"";
    const char *dev = c["d"] | "";
    if (!dev[0] || strlen(dev) >= HEARD_NAME_LEN) return String(which) + ": device name missing or too long";
    int op = pumpOpIndex(c["op"] | "");
    if (op < 0) return String(which) + ": op must be <, <=, > or >=";
    if (!c["v"].is<float>()) return String(which) + ": value missing";
    PumpCondition &p = dst[count++];
    p.field = field;
    strncpy(p.device, dev, HEARD_NAME_LEN - 1);
    p.device[HEARD_NAME_LEN - 1] = 0;
    p.op = op;
    p.value = c["v"].as<float>();
  }
  return "";
}

// "" when the JSON is a valid rule (then in out), else what is wrong with it.
String pumpRuleParse(const String &json, PumpRule &out) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return "not valid JSON";
  PumpRule r;
  r.staleSec = doc["stale"] | 600;
  r.dryRunSec = doc["dryRunSec"] | 30;
  r.manualMin = doc["manualMin"] | 30;
  r.manualMinV = doc["manualMinV"] | 12.0f;
  r.qfactor = doc["qfactor"] | 4.5f;
  r.autoWhenLow = doc["autoWhenLow"] | false;
  r.solarPump = doc["solarPump"] | false;
  int sunMin = doc["sunMinPct"] | 20;
  if (sunMin < 1 || sunMin > 90) return "sunMinPct must be 1 to 90";
  r.sunMinPct = sunMin;
  if (r.staleSec < 30) return "stale must be at least 30 s";
  if (r.dryRunSec < 2) return "dryRunSec must be at least 2";
  if (r.qfactor <= 0) return "qfactor must be above 0";
  String e = pumpConditionsParse(doc["start"].as<JsonArrayConst>(), r.start, r.startCount, "start");
  if (e.length()) return e;
  e = pumpConditionsParse(doc["stop"].as<JsonArrayConst>(), r.stop, r.stopCount, "stop");
  if (e.length()) return e;
  out = r;
  return "";
}

String pumpRuleToJson(const PumpRule &r) {
  JsonDocument doc;
  doc["stale"] = r.staleSec;
  doc["dryRunSec"] = r.dryRunSec;
  doc["manualMin"] = r.manualMin;
  doc["manualMinV"] = r.manualMinV;
  doc["qfactor"] = r.qfactor;
  doc["autoWhenLow"] = r.autoWhenLow;
  doc["solarPump"] = r.solarPump;
  doc["sunMinPct"] = r.sunMinPct;
  for (uint8_t list = 0; list < 2; list++) {
    JsonArray a = doc[list == 0 ? "start" : "stop"].to<JsonArray>();
    const PumpCondition *cs = list == 0 ? r.start : r.stop;
    uint8_t n = list == 0 ? r.startCount : r.stopCount;
    for (uint8_t i = 0; i < n; i++) {
      JsonObject c = a.add<JsonObject>();
      c["t"] = PUMP_RULE_TYPES[PUMP_RULE_FIELDS[cs[i].field].type].id;
      c["d"] = cs[i].device;
      c["f"] = PUMP_RULE_FIELDS[cs[i].field].id;
      c["op"] = PUMP_OP_TEXT[cs[i].op];
      c["v"] = cs[i].value;
    }
  }
  String out;
  serializeJson(doc, out);
  return out;
}

void pumpRuleLoad() {
  gloriaPrefs.begin("gloria", true);
  String json = gloriaPrefs.getString("rule", PUMP_RULE_DEFAULT);
  gloriaPrefs.end();
  String e = pumpRuleParse(json, pumpRule);
  if (e.length()) {
    if (debug) Serial.println("Saved pump rule not usable (" + e + ") - using the default (no conditions)");
    pumpRuleParse(PUMP_RULE_DEFAULT, pumpRule);
  }
}

// "" and saved when valid, else what is wrong (nothing changes then)
String pumpRuleSet(const String &json) {
  PumpRule r;
  String e = pumpRuleParse(json, r);
  if (e.length()) return e;
  pumpRule = r;
  gloriaPrefs.begin("gloria", false);
  gloriaPrefs.putString("rule", pumpRuleToJson(pumpRule));
  gloriaPrefs.end();
  return "";
}

// Seconds left before the no-flow protection stops the pump (dryRunSec, 30 by default: the water takes a while
// to reach a flow meter far from the pump - 30 m of pipe, 2026-12-15), or -1 when it is not counting (pump off,
// SW1 open, or water flowing). Shown as a countdown on the OLED.
int pumpNoFlowSecLeft() {
  if (!pumpRelayOn || pumpDryRunFault || flowRateLpm > 0) return -1;
  if (foundSw1Sense && !emergencyClosed) return -1;
  uint32_t waited = (millis() - flowZeroSinceMs) / 1000;
  return waited < pumpRule.dryRunSec ? (int)(pumpRule.dryRunSec - waited) : 0;
}

void pumpSet(bool on, PumpReason reason) {
  if (!pumpFitted) on = false;  // no pump on this Gloria (START, or a rule sent over serial)
  if (on && !pumpRelayOn) {
    pumpOnSinceMs = millis();
    flowZeroSinceMs = millis();
  }
  if (on != pumpRelayOn || reason != pumpReason) {
    if (debug) Serial.printf("Pump %s (%s)\n", on ? "ON" : "off", pumpReasonText(reason));
  }
  setPumpRelay(on);
  pumpReason = reason;
}

// Pulses counted by flowPulseISR over the time since the last call (about 1 s, from loop()'s tick).
// At least FLOW_RATE_MIN_MS between readings (2026-12-15): loop()'s tick fires on the RTC's 1 Hz interrupt OR 1000 ms
// of millis(), and when the two drift past each other they fire a few ms apart. That window then held 0 pulses (the
// web page showed 0 L/min with the water running) or 1-2 pulses (2 in 0.1 s = 30 L/min at q 0.55 - the 31.4 L/min
// Annabelle's diagram showed for DamPump, whose real flow was about 8). A short call now waits for the next one.
#define FLOW_RATE_MIN_MS 900
void updateFlow() {
  static uint32_t lastPulses = 0, lastMs = 0;
  uint32_t now = millis();
  if (lastMs != 0 && now - lastMs < FLOW_RATE_MIN_MS) return;
  uint32_t pulses = flowPulses;
  uint32_t d = pulses - lastPulses;
  lastPulses = pulses;
  float sec = (now - lastMs) / 1000.0f;
  lastMs = now;
  if (sec <= 0 || pumpRule.qfactor <= 0) return;
  flowRateLpm = (d / sec) / pumpRule.qfactor;
  flowTotalLitres += d / (pumpRule.qfactor * 60.0f);
  static uint32_t lastSaveMs = 0;
  static float lastSaved = -1;
  if (now - lastSaveMs >= FLOW_TOTAL_SAVE_MS) {
    lastSaveMs = now;
    if (lastSaved < 0) lastSaved = flowTotalLitres;  // the first pass only notes what was loaded
    else if (flowTotalLitres != lastSaved) {
      flowTotalSave();
      lastSaved = flowTotalLitres;
    }
  }
}

void flowTotalLoad() {
  gloriaPrefs.begin("gloria", true);
  flowTotalLitres = gloriaPrefs.getFloat("flowTotal", 0);
  flowTotalSince = gloriaPrefs.getUInt("flowSince", 0);
  gloriaPrefs.end();
  if (!(flowTotalLitres >= 0)) flowTotalLitres = 0;
}

void flowTotalSave() {
  gloriaPrefs.begin("gloria", false);
  gloriaPrefs.putFloat("flowTotal", flowTotalLitres);
  gloriaPrefs.putUInt("flowSince", flowTotalSince);
  gloriaPrefs.end();
}

// ---- RS485 rain sensor (driver "irrain", 2027-01-01) ----
// The sensor counts 0.1 mm since it was powered and forgets it at a power cut, so Gloria keeps the total, today and
// yesterday (midnight to midnight, the RTC's local time) in Preferences "gloria"/"rain". Saved with the sensor's own
// count at the time: rain that fell while only Gloria was off is added when it is back; if both lost power at most the
// last RAIN_SAVE_MS is lost. All in 0.1 mm. loop() task only, the web page reads.
#define RAIN_SAVE_MS 60000UL
#define RAIN_OVER_MS (5UL * 60UL * 1000UL)  // "raining" until this long without another 0.1 mm
#define RAIN_SEND_MS (5UL * 60UL * 1000UL)  // while it rains, a sample to Annabelle this often
struct RainRecord {
  uint32_t total = 0, today = 0, yesterday = 0;
  int32_t sensorCount = -1;  // the sensor's own count last time, -1 = never read: start from what it shows
  int32_t day = 0;           // day number of "today", 0 = not known
  uint32_t lastRain = 0;     // epoch seconds (as langleyData.secondsTime) of the last 0.1 mm, 0 = none yet
};
RainRecord rain;
bool rainChanged = false;
uint32_t rainLastMs = 0;  // millis() of the last 0.1 mm since boot, 0 = none

// The last hour in RAIN_BUCKET_MS steps, for the rain in the last 10 and 60 minutes and the rate (not kept over a restart)
#define RAIN_BUCKET_MS 30000UL
#define RAIN_BUCKETS 120
uint16_t rainBucket[RAIN_BUCKETS] = { 0 };
uint8_t rainBucketNow = 0;

uint32_t rainLastMinutes(uint8_t minutes) {  // in 0.1 mm
  uint32_t sum = 0;
  for (uint8_t k = 0; k < minutes * 2; k++) sum += rainBucket[(rainBucketNow + RAIN_BUCKETS - k) % RAIN_BUCKETS];
  return sum;
}
// mm/h: the last 10 minutes x 6, so one 0.1 mm step is 0.6 mm/h
float rainRate() { return rainLastMinutes(10) * 0.6f; }

bool rainingNow() { return rainLastMs != 0 && millis() - rainLastMs < RAIN_OVER_MS; }

void rainLoad() {
  RainRecord r;
  gloriaPrefs.begin("gloria", true);
  if (gloriaPrefs.getBytesLength("rain") == sizeof(r) && gloriaPrefs.getBytes("rain", &r, sizeof(r)) == sizeof(r)) rain = r;
  gloriaPrefs.end();
}

void rainSave() {
  gloriaPrefs.begin("gloria", false);
  gloriaPrefs.putBytes("rain", &rain, sizeof(rain));
  gloriaPrefs.end();
  rainChanged = false;
}

// Days since 1970-01-01 of the RTC's local date, 0 when the clock is not set
int32_t rainDayNumber() {
  int y = currentTimerRecord.year, m = currentTimerRecord.month, d = currentTimerRecord.date;
  if (rtcLostPower() || y < 2026 || y > 2099 || m < 1 || m > 12 || d < 1 || d > 31) return 0;
  y -= m <= 2;
  int yoe = y - 2000, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return 11017 + yoe * 365 + yoe / 4 + doy;  // 2000-03-01 is day 11017; no century exception until 2100
}

// Every second from loop()
void rainUpdate() {
  static uint32_t savedMs = 0, bucketMs = 0, readMs = 0;
  while (millis() - bucketMs >= RAIN_BUCKET_MS) {
    bucketMs += RAIN_BUCKET_MS;
    rainBucketNow = (rainBucketNow + 1) % RAIN_BUCKETS;
    rainBucket[rainBucketNow] = 0;
  }
  if (rainResetPending) {
    rainResetPending = false;
    rain.total = rain.today = rain.yesterday = rain.lastRain = 0;  // sensorCount stays: count from here
    rainLastMs = 0;
    memset(rainBucket, 0, sizeof(rainBucket));
    rainSave();
  }
  int32_t day = rainDayNumber();
  if (day != 0 && day != rain.day) {
    if (rain.day != 0) {
      rain.yesterday = day == rain.day + 1 ? rain.today : 0;
      rain.today = 0;
    }
    rain.day = day;
    rainChanged = true;
  }
  float mm = rs485Bus.value("irrain", "rain", 30000UL);
  if (!isnan(mm)) {
    int32_t count = (int32_t)lroundf(mm * 10.0f);
    if (rain.sensorCount < 0) {
      rain.sensorCount = count;
      rainChanged = true;
    } else if (count != rain.sensorCount) {
      // lower than before = the sensor was off in between and counted from 0 again
      uint32_t add = count > rain.sensorCount ? count - rain.sensorCount : count;
      rain.sensorCount = count;
      rainChanged = true;
      if (add) {
        rain.total += add;
        rain.today += add;
        rain.lastRain = (uint32_t)langleyData.secondsTime;
        rainLastMs = millis() ? millis() : 1;
        // Rain from while Gloria or the sensor was not being read counts in the totals, but not as falling now
        if (readMs != 0 && millis() - readMs < 120000UL) rainBucket[rainBucketNow] += add;
      }
    }
    readMs = millis() ? millis() : 1;
  }
  if (rainChanged && (savedMs == 0 || millis() - savedMs >= RAIN_SAVE_MS)) {
    rainSave();
    savedMs = millis() ? millis() : 1;
  }
}

void rainToJson(JsonObject o) {  // mm; lastAgo = seconds since the last 0.1 mm, left out when there was none
  o["total"] = rain.total / 10.0f;
  o["today"] = rain.today / 10.0f;
  o["yesterday"] = rain.yesterday / 10.0f;
  o["rate"] = rainRate();
  o["last10"] = rainLastMinutes(10) / 10.0f;
  o["last60"] = rainLastMinutes(60) / 10.0f;
  o["raining"] = rainingNow();
  long ago = (long)langleyData.secondsTime - (long)rain.lastRain;
  if (rain.lastRain && ago >= 0) o["lastAgo"] = ago;
}

void batteryAlarmLoad() {
  gloriaPrefs.begin("gloria", true);
  batteryAlarmC = gloriaPrefs.getFloat("batAlarmC", BATTERY_ALARM_DEFAULT_C);
  gloriaPrefs.end();
  if (!(batteryAlarmC == 0 || (batteryAlarmC >= BATTERY_ALARM_MIN_C && batteryAlarmC <= BATTERY_ALARM_MAX_C)))
    batteryAlarmC = BATTERY_ALARM_DEFAULT_C;
}

void batteryAlarmSet(float c) {  // loop() only: Preferences
  batteryAlarmC = c;
  gloriaPrefs.begin("gloria", false);
  gloriaPrefs.putFloat("batAlarmC", c);
  gloriaPrefs.end();
  if (debug) Serial.printf("Battery alarm temperature set to %.1f C (0 = off)\n", c);
}

// "" if c is a temperature the alarm can use (20 to 80 C, or 0 for off); it is applied by loop()
String batteryAlarmCheck(const String &c, float &v) {
  String t = c;
  t.trim();
  if (!t.length()) return "Enter a temperature";
  v = t.toFloat();
  if (v == 0 && t != "0") return "Enter a temperature";
  if (v != 0 && !(v >= BATTERY_ALARM_MIN_C && v <= BATTERY_ALARM_MAX_C)) return "The alarm temperature must be 20 to 80 C (0 = off)";
  return "";
}

String batteryAlarmWebSet(const String &c) {
  float v;
  String e = batteryAlarmCheck(c, v);
  if (e.length()) return e;
  batteryAlarmPending = v;
  batteryAlarmPendingSet = true;
  return "";
}

// After every readSensorData() in loop(): on at the threshold, off 2 C below. No thermistor = not hot.
void batteryAlarmUpdate() {
  bool hot = batteryHot;
  if (batteryAlarmC <= 0 || !batteryThermistorPresent || isnan(batteryThermistorC)) hot = false;
  else if (batteryThermistorC >= batteryAlarmC) hot = true;
  else if (batteryThermistorC < batteryAlarmC - BATTERY_ALARM_HYSTERESIS_C) hot = false;
  if (hot != batteryHot) {
    batteryHot = hot;
    batteryHotSendDue = true;
    if (debug) Serial.printf("BATTERY %s: %.1f C, alarm at %.1f C\n", hot ? "TOO HOT" : "temperature back to normal",
                             batteryThermistorC, batteryAlarmC);
  }
}

// ---- The charger's set voltage (JP7/JP8), chosen on the Power panel - see CHARGE_VOLTS_LEAD_ACID_DEFAULT ----
float chargeRegulationVolts() {
  if (chargeVoltsSet > 0) return chargeVoltsSet;
  return langleyData.batteryChemistry == (uint8_t)CHEM_LIFEPO4 ? CHARGE_VOLTS_LIFEPO4_DEFAULT : CHARGE_VOLTS_LEAD_ACID_DEFAULT;
}

void chargeVoltsLoad() {
  gloriaPrefs.begin("gloria", true);
  chargeVoltsSet = gloriaPrefs.getFloat("chargeV", 0);
  gloriaPrefs.end();
  if (chargeVoltsSet != 13.6f && chargeVoltsSet != 14.2f && chargeVoltsSet != 14.9f) chargeVoltsSet = 0;
}

void chargeVoltsSave(float v) {  // loop() only: Preferences
  chargeVoltsSet = v;
  gloriaPrefs.begin("gloria", false);
  gloriaPrefs.putFloat("chargeV", v);
  gloriaPrefs.end();
  if (debug) Serial.printf("Charge voltage (JP7/JP8) set to %.1f V (0 = by chemistry: %.1f V)\n", v, chargeRegulationVolts());
}

// "" and v if the text is one of the jumper voltages, or 0 for "by chemistry"
String chargeVoltsCheck(const String &t, float &v) {
  String x = t;
  x.trim();
  if (x == "0" || x == "13.6" || x == "14.2" || x == "14.9") {
    v = x == "0" ? 0 : x == "13.6" ? 13.6f : x == "14.2" ? 14.2f : 14.9f;
    return "";
  }
  return "The charge voltage must be 13.6, 14.2 or 14.9 V (0 = by chemistry)";
}

String chargeVoltsWebSet(const String &t) {
  float v;
  String e = chargeVoltsCheck(t, v);
  if (e.length()) return e;
  chargeVoltsPending = v;
  return "";
}

// loop(): the Volume card's Reset (ResetFlowTotal) or the serial command
void flowTotalReset() {
  flowTotalLitres = 0;
  flowTotalSince = rtcLostPower() ? 0 : (uint32_t)langleyData.secondsTime;
  flowTotalSave();
  if (debug) Serial.println("Flow total reset to 0");
}

// The q factor that will be in use: a pending one (web page / serial, not applied by loop() yet) or the rule's
float flowQNow() {
  return flowQPendingSet ? flowQPending : pumpRule.qfactor;
}

String flowSetQ(float q) {
  if (!(q >= FLOW_Q_MIN && q <= FLOW_Q_MAX)) return "q must be 0.01 to 1000";
  portENTER_CRITICAL(&pumpRuleMux);
  flowQPending = q;
  flowQPendingSet = true;
  portEXIT_CRITICAL(&pumpRuleMux);
  return "";
}

String flowWebSetQ(const String &q) {
  return q.length() ? flowSetQ(q.toFloat()) : String("Enter the q factor");
}

// start | stop (litres caught) | cancel. "" when done, else what is wrong (a failed stop keeps the calibration going).
String flowWebCalibrate(const String &action, const String &litresText) {
  if (action == "start") {
    flowCalStartPulses = flowPulses;
    flowCalStartMs = millis();
    flowCalActive = true;
    flowCalMsg[0] = 0;
    return "";
  }
  if (action == "cancel") {
    flowCalActive = false;
    return "";
  }
  if (action != "stop") return "Unknown action";
  if (!flowCalActive) return "No calibration running: press Start first";
  float litres = litresText.toFloat();
  if (!(litres > 0)) return "Enter how many litres went into the bucket";
  uint32_t pulses = flowPulses - flowCalStartPulses;
  uint32_t sec = (millis() - flowCalStartMs) / 1000;
  if (pulses < FLOW_CAL_MIN_PULSES)
    return "Only " + String(pulses) + " pulses counted: check the meter (J6 pin 1, JP2 closed) and run more water";
  float q = pulses / (60.0f * litres);
  float was = flowQNow();
  String e = flowSetQ(q);
  if (e.length()) return "q would be " + String(q, 3) + ": " + e + ". Check the litres.";
  flowCalActive = false;
  snprintf(flowCalMsg, sizeof(flowCalMsg), "%.2f L, %lu pulses in %lu s: q %.3f (was %.3f)", litres, (unsigned long)pulses,
           (unsigned long)sec, q, was);
  if (debug) Serial.printf("Flow meter calibrated: %s\n", flowCalMsg);
  return "";
}

// ---- RS485 sensors (Modbus RTU), plug and play (2026-11-25) ----
// ModbusSensorBus (DigitalStablesEsp32Lib, shared with Paula2) scans the bus, recognises the sensor models in
// ModbusSensorDrivers.cpp (7-in-1 soil probe, Renke DO probe, ...), remembers them in Preferences "msbus" and
// reads each every 10 s. A device it does not know shows as "unknown" with its first registers raw: add a
// driver for it and update the firmware. Sensors of one model arrive on the same factory address, so the bus
// moves each to its own address (10 up) when found - plug a second one in after the first shows up.
// Non-blocking: rs485Bus.poll() runs every loop() pass. Serial: GetSensors, ScanSensors[#full],
// ForgetSensor#<n>, SensorAutoAddress#on|off, SensorRole#<n>#<other|rain|soilref|soiltest>,
// SensorAddress#<n>#<new address>[#<register>#<function>]. Web page: the S card (GloriaServlet GetSensors etc.).
// RS485SensorConverter boards (2026-12-07) are found by the same scan on addresses 20-35 (their base register
// 100 = 20 plus their DIP switches; SensorAddress#<n>#<new> writes the base for them). Other sensors are moved
// to 10-19. The bus turns the converter's raw counts / ratios into L/min, litres (counted since Gloria booted),
// kPa and C, with per address + terminal settings: SetRemoteFlowQ#<address>#<terminal>#<q> (F Hz = q x L/min;
// default 4.8) and SetRemotePressureRange#<address>#<terminal>#<kPa at 4.5 V> (default 34.47 = 0-5 psi).
// Flow calibration like Paula's: CalibrateRemoteFlowStart#<address>#<terminal>, let a known volume through,
// CalibrateRemoteFlowStop#<address>#<terminal>#<mL>: q = pulses / (litres x 60), saved; result in GetSensors.
// DYP-A02YY4W RS485 ultrasonic (2026-12-07, e.g. TopShed's trough through the ClipsallJunctionBoxWaterTrough_RS485
// board): driver "dypa02", factory address 1 at 9600, moved to 10-19 like the other sensors; values: distance mm
// (NAN when it sees no target) and the sensor's own air temperature. Plug it in after the converters are on 20-35.
// The infrared rain sensor is driver "irrain" (2027-01-01); Gloria keeps its totals, see rainUpdate(). GetRain, ResetRain.
// (rs485 and rs485Bus are declared above GloriaWifiManager, which serves them to the web page)

// START: clears a no-flow fault first; in MANUAL it then toggles the pump. Does nothing else in AUTO.
void onStartPressed() {
  if (pumpDryRunFault) {
    pumpDryRunFault = false;
    pumpSet(false, PUMP_IDLE);
    if (debug) Serial.println("No-flow fault cleared by START");
    return;
  }
  if (autoMode()) return;
  if (pumpRelayOn) {
    pumpSet(false, PUMP_IDLE);
  } else if (batteryTooLowToPump()) {
    pumpSet(false, PUMP_OFF_LOW_BATTERY);
  } else if (langleyData.batteryVoltage > 0 && langleyData.batteryVoltage < pumpRule.manualMinV) {
    pumpSet(false, PUMP_OFF_MANUAL_LOW_V);
  } else {
    pumpSet(true, PUMP_ON_MANUAL);
  }
  updateStatusLed();
  updateDisplays();
}

// The sun now as the solar pump sees it: SolarInfo's efficiency in % (the same calculation as Daffodil's
// PowerManager - updateOperatingMode() refreshes hourlySolarPowerData every loop), -1 when it cannot be known
// (no GPS, or the clock not set) - then no flow stays a fault.
int pumpSunPct() {
  if (solarInfo == nullptr || (latitude == 0 && longitude == 0) || currentTimerRecord.year < 2025) return -1;
  return (int)(hourlySolarPowerData.efficiency * 100 + 0.5);
}

// solarPump and the sun known and below sunMinPct
bool pumpSunTooLow() {
  if (!pumpRule.solarPump) return false;
  int sun = pumpSunPct();
  return sun >= 0 && sun < pumpRule.sunMinPct;
}

// Once a second from loop()
void pumpControl() {
  static bool lastAuto = autoMode();
  bool isAuto = autoMode();
  if (isAuto != lastAuto) {  // the AUTO/MANUAL switch moved: start from off either way
    lastAuto = isAuto;
    if (debug) Serial.printf("Pump mode %s\n", isAuto ? "AUTO" : "MANUAL");
    pumpSet(false, PUMP_IDLE);
  }
  pumpDataStale = false;

  if (pumpDryRunFault) {
    pumpSet(false, PUMP_OFF_DRY_RUN);
    return;
  }
  if (batteryTooLowToPump()) {
    pumpSet(false, PUMP_OFF_LOW_BATTERY);
    return;
  }

  bool sunLow = pumpSunTooLow();
  if (sunLow || !pumpRule.solarPump) solarNoFlowTries = 0;  // a new day starts the count again

  if (isAuto) {
    if (pumpRule.startCount == 0) {
      pumpSet(false, PUMP_OFF_NO_RULE);
      return;
    }
    bool allStart = true, anyStop = false, noData = false;
    float v;
    for (uint8_t i = 0; i < pumpRule.startCount; i++) {
      uint8_t r = pumpConditionEval(pumpRule.start[i], v);
      if (r == COND_NO_DATA) noData = true;
      else if (r == COND_FALSE) allStart = false;
    }
    for (uint8_t i = 0; i < pumpRule.stopCount; i++) {
      uint8_t r = pumpConditionEval(pumpRule.stop[i], v);
      if (r == COND_NO_DATA) noData = true;
      else if (r == COND_TRUE) anyStop = true;
    }
    if (noData) {
      pumpDataStale = true;
      pumpSet(false, PUMP_OFF_STALE);
      return;
    }
    bool wanted = pumpRelayOn ? !(anyStop || (pumpRule.stopCount == 0 && !allStart)) : (allStart && !anyStop);
    if (wanted && sunLow) {  // the rule wants water, the panel cannot give the power: not a fault
      pumpSet(false, PUMP_OFF_NO_SUN);
    } else if (wanted && !pumpRelayOn && pumpReason == PUMP_OFF_NO_FLOW_RETRY
               && millis() - solarNoFlowAtMs < (uint32_t)SOLAR_PUMP_RETRY_MIN * 60000UL) {
      // waiting to try again after a no-flow in sun
    } else if (pumpRelayOn) {
      if (!wanted) pumpSet(false, PUMP_OFF_STOP_RULE);
    } else if (wanted) {
      pumpSet(true, PUMP_ON_AUTO);
    } else if (pumpReason != PUMP_OFF_STOP_RULE || !anyStop) {
      pumpSet(false, anyStop ? PUMP_OFF_STOP_RULE : PUMP_IDLE);
    }
  } else if (pumpRelayOn) {
    if (millis() - pumpOnSinceMs >= (uint32_t)pumpRule.manualMin * 60000UL) {
      pumpSet(false, PUMP_OFF_MANUAL_TIME);
    } else if (langleyData.batteryVoltage > 0 && langleyData.batteryVoltage < pumpRule.manualMinV) {
      pumpSet(false, PUMP_OFF_MANUAL_LOW_V);
    }
  }

  // No flow: only counted while the relay can actually close (SW1 closed, or U1 not fitted to say)
  if (pumpRelayOn) {
    bool relayClosed = !foundSw1Sense || emergencyClosed;
    if (!relayClosed || flowRateLpm > 0) {
      flowZeroSinceMs = millis();
      if (flowRateLpm > 0) solarNoFlowTries = 0;  // it pumped: earlier no-flows were the sun
    } else if (millis() - flowZeroSinceMs >= (uint32_t)pumpRule.dryRunSec * 1000UL) {
      if (pumpRule.solarPump && sunLow) {
        // not enough sun for the pump (MANUAL - AUTO does not start it then): stop, no fault
        if (debug) Serial.printf("No flow, sun %d%% < %u%%: not a fault\n", pumpSunPct(), pumpRule.sunMinPct);
        pumpSet(false, PUMP_OFF_NO_SUN);
      } else if (pumpRule.solarPump && pumpSunPct() >= 0 && isAuto && ++solarNoFlowTries < SOLAR_PUMP_MAX_TRIES) {
        // sun up but no flow: clouds, or the pump needs more sun - try again later before calling it a fault
        if (debug) Serial.printf("No flow, sun %d%%: try %u of %u, again in %u min\n", pumpSunPct(), solarNoFlowTries,
                                 SOLAR_PUMP_MAX_TRIES, SOLAR_PUMP_RETRY_MIN);
        solarNoFlowAtMs = millis();
        pumpSet(false, PUMP_OFF_NO_FLOW_RETRY);
      } else {
        pumpDryRunFault = true;
        solarNoFlowTries = 0;
        pumpSet(false, PUMP_OFF_DRY_RUN);
      }
      updateStatusLed();
    }
  }
}


// ---- Web page (GloriaWifiManager /GloriaServlet) - these run on the web server task ----

// The authenticator code typed on the web page, checked at real UTC (getCurrentTimeInSeconds, the epoch) and one
// 30 s step either side - as Annabelle's verifyUserCodeInWindow() and the phone's authenticator. NOT the code time
// (getTimeForCodeGeneration: the RTC wall clock counted as UTC, an hour ahead of the epoch on 2026-11-26), only for the codes
// devices put in their packets: 2026-11-27 every phone code was rejected at once because this used the code time.
// generateCodeAt() does not touch the code history loop() uses (checkCode() does).
// A code that passed is accepted again for WEB_CODE_KEEP_MS (Ari, 2026-11-27: save the rule, then clear the fault,
// without a new code) - the page resends it by itself. Same idea as Annabelle's verifyLastAcceptedCode.
#define WEB_CODE_KEEP_MS (10UL * 60UL * 1000UL)
long webCodeKept = 0;
uint32_t webCodeKeptAtMs = 0;

bool webCodeOk(long code) {
  if (code <= 0) return false;
  if (code == webCodeKept && millis() - webCodeKeptAtMs < WEB_CODE_KEEP_MS) return true;
  long t = timeManager.getCurrentTimeInSeconds(currentTimerRecord);
  for (int d = -30; d <= 30; d += 30) {
    if (secretManager.generateCodeAt(t + d) == code) {
      webCodeKept = code;
      webCodeKeptAtMs = millis();
      return true;
    }
  }
  // Rejected: say on serial whether the code is this secret's at another time - a clock offset - or matches nowhere
  // within +-14 h - a different secret in the authenticator app. Prints only the offset, never a code.
  long found = LONG_MIN;
  for (long off = 30; off <= 14L * 3600 && found == LONG_MIN; off += 30) {
    if (secretManager.generateCodeAt(t + off) == code) found = off;
    else if (secretManager.generateCodeAt(t - off) == code) found = -off;
  }
  if (found != LONG_MIN) {
    Serial.printf("Web code rejected: it is this unit's code at %+ld s (%+.2f h) from real time - a clock offset\n", found, found / 3600.0);
  } else {
    Serial.println("Web code rejected: not this unit's code within +-14 h - the authenticator has a different secret");
  }
  return false;
}

String pumpWebSetRule(const String &json, long code) {
  if (!webCodeOk(code)) return "The authenticator code is not valid";
  PumpRule r;
  String e = pumpRuleParse(json, r);
  if (e.length()) return e;
  portENTER_CRITICAL(&pumpRuleMux);
  pumpRulePending = r;
  pumpRulePendingSet = true;
  portEXIT_CRITICAL(&pumpRuleMux);
  return "";
}

String pumpWebClearFault(long code) {
  if (!webCodeOk(code)) return "The authenticator code is not valid";
  pumpFaultClearPending = true;
  return "";
}

// Everything the rule editor needs: status, the rule, the device types and their variables, and the
// devices heard with their values now.
void fillPumpData(JsonDocument &json) {
  JsonObject st = json["status"].to<JsonObject>();
  st["auto"] = autoMode();
  st["pump"] = pumpRelayOn;
  st["reason"] = pumpReasonText(pumpReason);
  st["onSec"] = pumpRelayOn ? (millis() - pumpOnSinceMs) / 1000 : 0;
  st["flow"] = flowRateLpm;
  st["total"] = flowTotalLitres;
  st["totalSince"] = flowTotalSince;  // the Volume card's last Reset, epoch s (0 = not known)
  st["pulses"] = (uint32_t)flowPulses;  // since boot
  st["q"] = flowQNow();
  st["flowPin"] = flowPin;
  if (flowCalActive) {
    JsonObject cal = st["cal"].to<JsonObject>();
    cal["pulses"] = (uint32_t)(flowPulses - flowCalStartPulses);
    cal["sec"] = (uint32_t)((millis() - flowCalStartMs) / 1000);
  }
  if (flowCalMsg[0]) st["calMsg"] = flowCalMsg;
  st["stale"] = pumpDataStale;
  st["fault"] = pumpDryRunFault;
  st["sunPct"] = pumpSunPct();  // -1 = not known (no GPS or clock)
  st["sunLow"] = pumpSunTooLow();
  // Today's sun as pumpSunPct() works it out, every 10 min from 00:00 (144 values, local RTC time), so the web page
  // can say when the sun drops below the "needs a sun of at least" % tonight for whatever % is typed (2026-12-15)
  if (pumpSunPct() >= 0) {
    JsonArray curve = st["sunCurve"].to<JsonArray>();
    RTCInfoRecord r = currentTimerRecord;
    for (uint16_t i = 0; i < 144; i++) {
      r.hour = i / 6;
      r.minute = (i % 6) * 10;
      curve.add((int)(solarInfo->calculateActualPower(r).efficiency * 100 + 0.5));
    }
  }
  if (pumpReason == PUMP_OFF_NO_FLOW_RETRY && !pumpRelayOn) {
    uint32_t waited = (millis() - solarNoFlowAtMs) / 1000;
    st["retrySec"] = waited < SOLAR_PUMP_RETRY_MIN * 60UL ? SOLAR_PUMP_RETRY_MIN * 60UL - waited : 0;
  }
  st["sw1"] = foundSw1Sense ? (emergencyClosed ? "closed" : "open") : "n/a";
  st["applying"] = (bool)pumpRulePendingSet;
  // the status LEDs (updateStatusLed): what each one stands for, "#rrggbb", "#000000" = off
  JsonArray leds = st["leds"].to<JsonArray>();
  for (uint8_t i = 0; i < 9; i++) {
    char hex[8];
    snprintf(hex, sizeof(hex), "#%06lx", (unsigned long)ledMeaning[i]);
    leds.add(hex);
  }
  uint8_t op = langleyData.operatingStatus;
  st["ledsDark"] = awakeDark ? "night" : (op == OPERATING_STATUS_COMMA || op == OPERATING_STATUS_NO_LED) ? "low battery" : "";
  // 2026-12-10: the battery thermistor for the main screen's Battery card (GetWebData comes from the shared
  // LangleyWifiManager and has no battery temperature). Left out when there is no thermistor.
  if (batteryThermistorPresent && !isnan(batteryThermistorC)) st["batteryTempC"] = batteryThermistorC;
  st["batteryAlarmC"] = batteryAlarmC;  // 0 = off
  st["batteryHot"] = batteryHot;

  portENTER_CRITICAL(&pumpRuleMux);
  PumpRule r = pumpRulePendingSet ? pumpRulePending : pumpRule;
  portEXIT_CRITICAL(&pumpRuleMux);
  JsonDocument ruleDoc;
  deserializeJson(ruleDoc, pumpRuleToJson(r));
  json["rule"] = ruleDoc;

  JsonArray types = json["types"].to<JsonArray>();
  for (uint8_t t = 0; t < PUMP_RULE_TYPE_COUNT; t++) {
    if (t == PUMP_RULE_TYPE_LANGLEY) continue;  // no TOTP code in LangleyData: never heard
    JsonObject to = types.add<JsonObject>();
    to["id"] = PUMP_RULE_TYPES[t].id;
    to["name"] = PUMP_RULE_TYPES[t].name;
    JsonArray fields = to["fields"].to<JsonArray>();
    for (uint8_t f = 0; f < PUMP_RULE_FIELD_COUNT; f++) {
      if (PUMP_RULE_FIELDS[f].type != t) continue;
      JsonObject fo = fields.add<JsonObject>();
      fo["id"] = PUMP_RULE_FIELDS[f].id;
      fo["label"] = PUMP_RULE_FIELDS[f].label;
      fo["units"] = PUMP_RULE_FIELDS[f].units;
    }
  }

  JsonArray devices = json["devices"].to<JsonArray>();
  for (int i = 0; i < HEARD_MAX_DEVICES; i++) {
    HeardDevice h;
    portENTER_CRITICAL(&heardMux);
    h = heardDevices[i];
    portEXIT_CRITICAL(&heardMux);
    if (!h.used) continue;
    JsonObject d = devices.add<JsonObject>();
    d["t"] = PUMP_RULE_TYPES[h.type].id;
    d["name"] = h.name;
    d["age"] = (millis() - h.atMs) / 1000;
    d["rssi"] = h.rssi;
    d["stale"] = millis() - h.atMs > (uint32_t)r.staleSec * 1000UL;
    JsonObject values = d["values"].to<JsonObject>();
    for (uint8_t f = 0; f < PUMP_RULE_FIELD_COUNT; f++) {
      if (PUMP_RULE_FIELDS[f].type != h.type) continue;
      float v;
      if (heardFieldValue(f, h.raw, v)) values[PUMP_RULE_FIELDS[f].id] = v;
      else values[PUMP_RULE_FIELDS[f].id] = nullptr;
    }
  }
}

// loop(): what the page asked for
void pumpApplyWebChanges() {
  if (pumpRulePendingSet) {
    PumpRule r;
    portENTER_CRITICAL(&pumpRuleMux);
    r = pumpRulePending;
    pumpRulePendingSet = false;
    portEXIT_CRITICAL(&pumpRuleMux);
    pumpRule = r;
    gloriaPrefs.begin("gloria", false);
    gloriaPrefs.putString("rule", pumpRuleToJson(pumpRule));
    gloriaPrefs.end();
    if (debug) Serial.println("Pump rule set from the web page: " + pumpRuleToJson(pumpRule));
  }
  if (flowQPendingSet) {  // after the rule, so a q set at the same time is not lost to the rule's own
    portENTER_CRITICAL(&pumpRuleMux);
    float q = flowQPending;
    flowQPendingSet = false;
    portEXIT_CRITICAL(&pumpRuleMux);
    pumpRule.qfactor = q;
    gloriaPrefs.begin("gloria", false);
    gloriaPrefs.putString("rule", pumpRuleToJson(pumpRule));
    gloriaPrefs.end();
    if (debug) Serial.printf("Flow meter q set to %.3f\n", q);
  }
  if (flowTotalResetPending) {
    flowTotalResetPending = false;
    flowTotalReset();
  }
  if (chargeVoltsPending >= 0) {
    float v = chargeVoltsPending;
    chargeVoltsPending = -1;
    chargeVoltsSave(v);
  }
  if (batteryAlarmPendingSet) {
    batteryAlarmPendingSet = false;
    batteryAlarmSet(batteryAlarmPending);
    batteryAlarmUpdate();
  }
  if (pumpFaultClearPending) {
    pumpFaultClearPending = false;
    pumpDryRunFault = false;
    pumpSet(false, PUMP_IDLE);
    if (debug) Serial.println("No-flow fault cleared from the web page");
  }
}

void printHeardDevices() {
  bool any = false;
  for (int i = 0; i < HEARD_MAX_DEVICES; i++) {
    const HeardDevice &h = heardDevices[i];
    if (!h.used) continue;
    any = true;
    Serial.printf("%s \"%s\"  heard %lu s ago  %d dBm\n", PUMP_RULE_TYPES[h.type].id, h.name, (unsigned long)((millis() - h.atMs) / 1000),
                  (int)h.rssi);
    for (uint8_t f = 0; f < PUMP_RULE_FIELD_COUNT; f++) {
      if (PUMP_RULE_FIELDS[f].type != h.type) continue;
      float v;
      if (heardFieldValue(f, h.raw, v)) Serial.printf("    %-12s %-22s %.2f %s\n", PUMP_RULE_FIELDS[f].id, PUMP_RULE_FIELDS[f].label, v, PUMP_RULE_FIELDS[f].units);
      else Serial.printf("    %-12s %-22s (no reading)\n", PUMP_RULE_FIELDS[f].id, PUMP_RULE_FIELDS[f].label);
    }
  }
  if (!any) Serial.println("No devices heard yet");
}

void printPumpStatus() {
  Serial.printf("mode %s  pump %s (%s)  flow %.2f L/min  total %.1f L  SW1 %s%s%s\n", autoMode() ? "AUTO" : "MANUAL",
                pumpRelayOn ? "ON" : "off", pumpReasonText(pumpReason), flowRateLpm, flowTotalLitres,
                foundSw1Sense ? (emergencyClosed ? "closed" : "OPEN") : "n/a", pumpDataStale ? "  DATA STALE" : "",
                pumpDryRunFault ? "  NO-FLOW FAULT" : "");
  if (pumpRule.solarPump) {
    int sun = pumpSunPct();
    if (sun < 0) Serial.printf("  solar pump: sun not known (GPS or clock not set) - no flow is a fault\n");
    else Serial.printf("  solar pump: sun %d%%, needs %u%%%s, no-flow tries %u/%u\n", sun, pumpRule.sunMinPct,
                       sun < pumpRule.sunMinPct ? " (waiting for sun)" : "", solarNoFlowTries, SOLAR_PUMP_MAX_TRIES);
  }
  const char *names[2] = { "start (all)", "stop (any)" };
  for (uint8_t list = 0; list < 2; list++) {
    const PumpCondition *cs = list == 0 ? pumpRule.start : pumpRule.stop;
    uint8_t n = list == 0 ? pumpRule.startCount : pumpRule.stopCount;
    Serial.printf("  %s:%s\n", names[list], n ? "" : " none");
    for (uint8_t i = 0; i < n; i++) {
      float v = NAN;
      uint8_t r = pumpConditionEval(cs[i], v);
      Serial.printf("    %s > %s (%s) %s %.2f   now %s\n", cs[i].device, PUMP_RULE_FIELDS[cs[i].field].label, PUMP_RULE_FIELDS[cs[i].field].units,
                    PUMP_OP_TEXT[cs[i].op], cs[i].value,
                    r == COND_NO_DATA ? "no data" : (String(v, 2) + (r == COND_TRUE ? " (holds)" : " (does not hold)")).c_str());
    }
  }
}

// Classifies langleyData.operatingStatus from battery voltage and forecast/measured solar
// conditions, same taxonomy/thresholds as Daffodil.ino. Unlike Daffodil there's no lux sensor on
// this hardware, so CLOUDY is decided from whichever of two independent signals fires: the
// LoRa-relayed forecast, or the solar-input INA219's own current reading (solarCurrentCloudyThreshold_mA)
// - the latter doesn't need a forecast to exist or be fresh, same role as Daffodil's
// panelCurrentSaysCloudy. If neither fires we assume FULL_MODE rather than guess.
//
// Langley deep-sleeps in SLEEP/COMMA/CLOUDY/NO_LED. Gloria only does in COMMA: the others keep it awake
// with the LEDs and OLED off (awakeDark, 2026-11-25), so the RS485 sensors are read around the clock.
void updateOperatingMode() {
  // currentTimerRecord is refreshed once per second at the top of loop()'s clockTicked
  // block (same as Daffodil.ino) - reused here rather than re-querying the RTC over I2C again.
  if (solarInfo != nullptr) hourlySolarPowerData = solarInfo->calculateActualPower(currentTimerRecord);

  // Disarm the overnight-mAh tracker (see goToSleep()) the moment daytime efficiency actually
  // resumes, regardless of operating mode. Doing this only inside goToSleep() (as before) meant it
  // never fired during a real day: FULL_MODE never calls goToSleep(), so efficiency crossing back
  // above 0.3 at dawn was never observed by the one piece of code that cleared the flag - the
  // accumulator then kept climbing across every subsequent night instead of restarting each sunset.
  // This runs every loop iteration in every mode, so the disarm actually happens at dawn.
  if (hourlySolarPowerData.efficiency > 0.3) {
    overnightTrackingActive = false;
  }

  float batteryVoltage = langleyData.batteryVoltage;

  if (usingSolarPower && batteryVoltage > 0 && batteryPowerManager != nullptr && batteryVoltage < batteryPowerManager->commaVoltage()) {
    langleyData.operatingStatus = OPERATING_STATUS_COMMA;
    return;
  }
  if (usingSolarPower && batteryVoltage > 0 && batteryPowerManager != nullptr && batteryVoltage < batteryPowerManager->sleepingVoltage()) {
    langleyData.operatingStatus = OPERATING_STATUS_SLEEP;
    return;
  }
  if (!usingSolarPower) {
    langleyData.operatingStatus = OPERATING_STATUS_FULL_MODE;
    return;
  }

  // A real measured voltage on the solar input beats the astronomical/forecast-based efficiency
  // estimate below - that estimate only knows what time of day it thinks it is, not whether
  // there's actually a DC source connected right now (sun on the panel, or a bench/laptop-brick
  // supply). If there's real voltage present, there's no reason to duty-cycle sleep at all.
  if (foundSolarMonitor && langleyData.solarVoltage > SOLAR_INPUT_PRESENT_VOLTS) {
    langleyData.operatingStatus = OPERATING_STATUS_FULL_MODE;
    return;
  }

  if (hourlySolarPowerData.efficiency * 100 < minimumEfficiencyForLed) {
    langleyData.operatingStatus = OPERATING_STATUS_NO_LED;
    return;
  }

  bool forecastSaysCloudy = weatherIsFresh() && (weatherForecasts[0].cloudiness >= cloudyThreshold);
  // Direct harvest measurement, forecast-independent - see solarCurrentCloudyThreshold_mA above for
  // why this exists. Range check (not just "< threshold") because the 2mOhm shunt's near-zero
  // readings jitter a few mA either side of 0 from ADC noise.
  bool currentSaysCloudy = foundSolarMonitor
                          && langleyData.solarCurrentMa > -solarCurrentCloudyThreshold_mA
                          && langleyData.solarCurrentMa < solarCurrentCloudyThreshold_mA;
  langleyData.operatingStatus = (forecastSaysCloudy || currentSaysCloudy) ? OPERATING_STATUS_CLOUDY : OPERATING_STATUS_FULL_MODE;
}

// ============================================================
// WiFi / web page - same station/access-point behaviour as Daffodil (see LangleyWifiManager)
//
// Only runs while the unit is continuously awake in FULL_MODE, which already means the battery is
// above its sleep threshold (see updateOperatingMode()) - every other mode duty-cycle deep-sleeps,
// which would drop WiFi anyway. Also needs to have held for WIFI_START_DELAY_SECONDS so a flicker
// between modes doesn't repeatedly pay for a WiFi start, which blocks loop() (network scan +
// connect) for tens of seconds: no LoRa sends and no fence pulses are sampled meanwhile.
//
// WiFi on demand (DeviceCommandRecord over LoRa, see acceptDeviceCommand()) overrides both: it
// starts straight away in any mode and keeps the unit awake until it ends or the battery drops to
// the floor. An explicit "off" also holds the automatic start back for WIFI_OFF_SUPPRESS_AUTO_SEC.
// ============================================================
#define WIFI_START_DELAY_SECONDS 30
#define INTERNET_RECHECK_SECONDS 600
#define WIFI_MANAGE_PERIOD_SECONDS 2  // = displayTimer's period, manageWifi() runs from that block

long codeTimeNow() {
  return timeManager.getTimeForCodeGeneration(currentTimerRecord);
}

bool wifiOnDemandActive() {
  return wifiOnDemandUntil != 0 && codeTimeNow() < (long)wifiOnDemandUntil;
}

// Active and the battery (under load) still above the floor - see WIFI_ON_DEMAND_FLOOR_MARGIN_V.
bool batteryAboveWifiFloor();  // below

bool wifiOnDemandAllowed() {
  return wifiOnDemandActive() && batteryAboveWifiFloor();
}

// The forecast relayed by Annabelle is under WEATHER_FRESH_SECONDS old (RTC time, so it survives
// deep sleep - see lastWeatherForecastSeconds).
bool weatherIsFresh() {
  if (!haveWeatherForecast) return false;
  long age = timeManager.getCurrentTimeInSeconds(currentTimerRecord) - lastWeatherForecastSeconds;
  return age >= 0 && age < WEATHER_FRESH_SECONDS;
}

// Battery (under load) at or above the on-demand floor - true while it hasn't been read yet.
bool batteryAboveWifiFloor() {
  if (!foundBatteryMonitor || batteryPowerManager == nullptr || langleyData.batteryVoltage <= 0) return true;
  return langleyData.batteryVoltage >= batteryPowerManager->sleepingVoltage() + WIFI_ON_DEMAND_FLOOR_MARGIN_V;
}

bool wifiAllowed() {
  if (wifiOnDemandAllowed()) return true;
  if (codeTimeNow() < (long)wifiAutoSuppressedUntil) return false;  // not right after an explicit "off"
  // WiFi at night on: NO_LED (night) and CLOUDY keep it too, battery permitting - see wifiAtNight
  if (wifiAtNight && batteryAboveWifiFloor()
      && (langleyData.operatingStatus == OPERATING_STATUS_FULL_MODE || langleyData.operatingStatus == OPERATING_STATUS_CLOUDY
          || langleyData.operatingStatus == OPERATING_STATUS_NO_LED)) return true;
  if (langleyData.operatingStatus != OPERATING_STATUS_FULL_MODE) return false;
  // Real measured input voltage (bench supply / adapter) means power is available regardless of
  // what the astronomical estimate thinks - same reasoning as updateOperatingMode().
  if (foundSolarMonitor && langleyData.solarVoltage > SOLAR_INPUT_PRESENT_VOLTS) return true;
  return hourlySolarPowerData.efficiency * 100 >= minimumEfficiencyForWifi;
}

// WiFi's scan + connect can outlast the TPL5010's window, and nothing pets it while loop() is
// blocked - so a helper task does it until startWifi() is done.
void wifiStartWatchdogTask(void *) {
  while (petWatchdogDuringWifiStart) {
    digitalWrite(WATCHDOG_DONE, HIGH);
    delayMicroseconds(100);
    digitalWrite(WATCHDOG_DONE, LOW);
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  vTaskDelete(NULL);
}

// Persists GPS saved from the web page. The sketch owns the full device-config record (name,
// timezone, altitude, thresholds), so it does the save. SolarInfo was built from the old
// coordinates at boot and only picks up the new ones on the next restart.
void onGpsSaved(float lat, float lon) {
  latitude = lat;
  longitude = lon;
  secretManager.saveDeviceSensorConfig(String(langleyData.devicename), String(langleyData.deviceshortname),
                                       String(sensor1name), String(sensor2name), timezone,
                                       latitude, longitude, altitude,
                                       minimumEfficiencyForLed, minimumEfficiencyForWifi);
}

void startWifi() {
  if (debug) Serial.println("Starting WiFi");
  petWatchdogDuringWifiStart = true;
  xTaskCreatePinnedToCore(wifiStartWatchdogTask, "wifiWdt", 2048, NULL, 1, NULL, 0);

  if (!wwwMounted) {
    wwwMounted = wwwFS.begin(false, "/www", 10, "www");
    if (!wwwMounted) Serial.println("www partition mount FAILED - web page unavailable until the www image is flashed");
  }

  String sn = "";
  sn = DeviceSerial::toString(langleyData.serialnumberarray);  // the factory's form (2026-10-30)
  wifiManager.setSerialNumber(sn);
  wifiManager.setLora(loraActive);

  if (!initiatedWifi) {
    wifiManager.setGpsSavedCallback(onGpsSaved);
    wifiManager.setPowerDataProvider(fillPowerData);
    wifiManager.setRelayHandlers(relayStatusJson, relayWebSet);
    wifiManager.pumpDataProvider = fillPumpData;
    wifiManager.pumpRuleSetter = pumpWebSetRule;
    wifiManager.pumpFaultClearer = pumpWebClearFault;
    wifiManager.start();
    initiatedWifi = true;
  }
  // start() only connects; restartWifi() is what falls back to access-point mode when a station
  // connection fails - and it's the only way back up after stopWifi().
  if (!wifiManager.getWifiStatus()) wifiManager.restartWifi();

  ipAddress = wifiManager.getAPStatus() ? wifiManager.getApAddress() : wifiManager.getIpAddress();
  if (wifiManager.getWifiStatus() && !wifiManager.getAPStatus()) {
    wifiManager.checkInternetConnectionAvailable();
    lastInternetCheckMs = millis();
  }

  petWatchdogDuringWifiStart = false;
  wifiRunning = true;
  if (debug) {
    Serial.print("WiFi up, address=");
    Serial.println(ipAddress);
  }
}

void stopWifi() {
  if (debug) Serial.println("Stopping WiFi");
  wifiManager.stop();
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true);
  wifiRunning = false;
  wifiWantedSeconds = 0;
  ipAddress = "";
}

// What the data packet reports as wifiStatus - same values as Daffodil's, which Annabelle's page
// shows next to the WiFi on/off button.
uint8_t wifiStatusCode() {
  if (!wifiRunning) return 0;
  if (wifiManager.getAPStatus()) return 1;
  if (!wifiManager.getWifiStatus()) return 0;
  return wifiManager.getInternetAvailable() ? 3 : 2;
}

void manageWifi() {
  if (wifiOnDemandActive() && !wifiOnDemandAllowed()) wifiOnDemandUntil = 0;  // battery under the floor: over
  if (wifiOffRequested) {
    wifiOffRequested = false;
    if (wifiRunning) stopWifi();
  }
  if (wifiAllowed()) {
    if (!wifiRunning) {
      wifiWantedSeconds += WIFI_MANAGE_PERIOD_SECONDS;
      // Asked for on purpose: no point making the user wait out the flicker delay
      if (wifiWantedSeconds >= WIFI_START_DELAY_SECONDS || wifiOnDemandAllowed()) startWifi();
    } else if (!wifiManager.getAPStatus() && wifiManager.getWifiStatus()
               && (millis() - lastInternetCheckMs) > (unsigned long)INTERNET_RECHECK_SECONDS * 1000UL) {
      wifiManager.checkInternetConnectionAvailable();
      lastInternetCheckMs = millis();
    }
  } else {
    wifiWantedSeconds = 0;
    if (wifiRunning) stopWifi();
  }
}

// DIO0 interrupt: only set a flag. arduino-LoRa's own LoRa.onReceive() handler (used here before
// 2026-10-23) reads the radio over SPI inside the interrupt, and SPI on ESP32 core 3.x takes a
// mutex, which must never be waited on in an ISR (Annabelle's xQueueSemaphoreTake assert PANIC,
// 2026-10-05). The packet is read at the top of loop() with LoRa.parsePacket() - same as Daffodil.
volatile bool loraDio0Fired = false;

// ---- Relay (2026-11-11) ----
// Langley_W's final spot is far from Annabelle, and from where it is now it may hear Chinampa better
// than the house does. With relay on, it resends the packets it hears that need help (LoRaRelay.h:
// heard weaker than the strong-signal limit, checked out, not already relayed), stamping its
// deviceshortname into sentbyarray - Annabelle shows "via <shortname>". Only while awake: in FULL_MODE
// all the time, in the duty-cycling modes during each awake window. On by default; the setting is
// kept in Preferences ("relay"), so it survives the deep-sleep reboots. Serial: Relay#1 / Relay#0 /
// Relay#1#<dBm> (strong-signal limit, 0 = relay everything) / Relay (status).
#define RELAY_PREFS "relay"
LoRaRelay relay;
// Staying awake for the relay (2026-11-11): in the modes that would sleep (SLEEP / CLOUDY / NO_LED -
// at night, or on a low battery), relay on keeps Langley awake as long as the battery reads at least
// relayMinVolts - otherwise it sleeps as before, so the relay never runs it flat. COMMA always sleeps.
// While it is awake only for the relay, the status LEDs and both 7-segment displays stay dark
// (relayDark). relayMinVolts is set on the web page's R panel (or Relay#...#<volts>), kept in Preferences.
#define RELAY_MIN_VOLTS_DEFAULT 12.4f
#define RELAY_MIN_VOLTS_HYSTERESIS 0.1f  // back above min + this before it stays awake again
float relayMinVolts = RELAY_MIN_VOLTS_DEFAULT;
bool relayDark = false;      // dark and awake while the relay is on (reported on the web page's R panel)
// Gloria never duty-cycles (Ari, 2026-11-25): the RS485 rain sensor and the soil reference probe must be read
// around the clock. Where Langley would deep-sleep (SLEEP / CLOUDY / NO_LED) Gloria stays awake with the
// status LEDs blank and the OLED switched off (awakeDark). Only COMMA, a critically low battery, still sleeps.
bool relayAwakeOk = false;   // battery above the limit (with hysteresis)

// Every LED update goes through here: blank while awake and dark.
void ledsShow() {
  if (awakeDark) FastLED.clear(true);
  else FastLED.show();
}

// Battery high enough to stay awake for the relay - false when it can't be read (sleep, to be safe).
// Unused since Gloria stopped sleeping outside COMMA (2026-11-25); kept so the relay code matches Langley's.
bool relayCanKeepAwake() {
  if (!relay.on || !foundBatteryMonitor || langleyData.batteryVoltage <= 0) { relayAwakeOk = false; return false; }
  float limit = relayAwakeOk ? relayMinVolts : relayMinVolts + RELAY_MIN_VOLTS_HYSTERESIS;
  relayAwakeOk = langleyData.batteryVoltage >= limit;
  return relayAwakeOk;
}
void LoRa_txMode();
void LoRa_rxMode();

bool relaySend(const uint8_t *bytes, size_t len) {
  LoRa_txMode();
  LoRa.beginPacket();
  LoRa.write(bytes, len);
  bool ok = LoRa.endPacket(false);
  loraDio0Fired = false;  // that was TX done, not a packet
  LoRa_rxMode();
  return ok;
}

bool relayBusy() {
  return LoRa.rssi() > CAD_RSSI_THRESHOLD;  // same test as performCAD()
}

void relayLoadSettings() {
  Preferences prefs;
  prefs.begin(RELAY_PREFS, true);
  relay.setOn(prefs.getBool("on", true));  // on unless turned off (2026-11-11: on by default)
  relay.strongDbm = prefs.getInt("dbm", LORA_RELAY_STRONG_DEFAULT);
  relayMinVolts = prefs.getFloat("minv", RELAY_MIN_VOLTS_DEFAULT);
  prefs.end();
}

// The web page's Relay switch (LangleyWifiManager SetRelay) runs on the web server task: it only
// leaves a request, applied and saved from loop() (relayApplyWebRequest).
volatile bool relayWebPending = false;
volatile bool relayWebOn = true;
volatile int relayWebDbm = 1;  // 1 = keep the limit
volatile float relayWebMinV = NAN;  // NAN = keep it

void relayStatusJson(JsonObject r) {
  r["on"] = relay.on;
  r["strongDbm"] = relay.strongDbm;
  r["minVolts"] = relayMinVolts;
  r["battery"] = langleyData.batteryVoltage;
  r["keepingAwake"] = relayDark;  // relaying while awake and dark (LEDs/OLED off)
  r["heard"] = relay.heard;
  r["sent"] = relay.sent;
  r["strong"] = relay.strong;
  r["dup"] = relay.dup;
  r["dropped"] = relay.dropped;
  if (relay.lastAt) {
    r["last"] = relay.lastName;
    r["lastAction"] = relay.lastAction == LORA_RELAY_STRONG ? "strong" : "relayed";
    r["lastRssi"] = relay.lastRssi;
    r["lastAgeSec"] = (millis() - relay.lastAt) / 1000;
  }
}

void relayWebSet(bool on, int dbm, float minv) {
  relayWebOn = on;
  relayWebDbm = dbm;
  relayWebMinV = minv;
  relayWebPending = true;
}

void relaySaveSettings();
void relayApplyWebRequest() {
  if (!relayWebPending) return;
  relayWebPending = false;
  relay.applyCommand(relayWebOn ? "1" : "0", relayWebDbm == 1 ? String("") : String(relayWebDbm));
  float v = relayWebMinV;
  if (!isnan(v) && v >= 9.0f && v <= 15.0f) relayMinVolts = v;
  relaySaveSettings();
}

void relaySaveSettings() {
  Preferences prefs;
  prefs.begin(RELAY_PREFS, false);
  prefs.putBool("on", relay.on);
  prefs.putInt("dbm", relay.strongDbm);
  prefs.putFloat("minv", relayMinVolts);
  prefs.end();
}

void IRAM_ATTR onLoraDio0() {
  loraDio0Fired = true;
}

// Received packet, copied out of the radio the moment DIO0 is seen so the radio can go straight
// back to listening - see Daffodil.ino's loraRxBuf for why (a unit busy for a few seconds missed
// most of Annabelle's weather/time broadcasts). processLoraPacket() reads from here.
uint8_t loraRxBuf[256];
int loraRxLen = 0;
int loraRxPos = 0;
int loraRxRssi = 0;          // of the packet in loraRxBuf (2026-11-03, for Paula's ping)
float loraRxSnr = 0;
uint32_t loraRxAtMs = 0;     // when it was copied out - the ping answer's slot counts from here
bool loraReceived = false;
int loraPacketSize = 0;

size_t loraRxRead(uint8_t *dst, size_t len) {
  size_t n = 0;
  while (n < len && loraRxPos < loraRxLen) dst[n++] = loraRxBuf[loraRxPos++];
  while (n < len) dst[n++] = 0;
  return len;
}

// Copies a packet out of the radio into loraRxBuf and puts it back in receive. Returns its size,
// 0 for a DIO0 without a good packet (CRC error, TxDone).
int loraCopyPacket() {
  int packetSize = LoRa.parsePacket();
  int n = 0;
  if (packetSize > 0) {
    loraRxRssi = LoRa.packetRssi();
    loraRxSnr = LoRa.packetSnr();
    loraRxAtMs = millis();
    while (LoRa.available() && n < (int)sizeof(loraRxBuf)) loraRxBuf[n++] = (uint8_t)LoRa.read();
  }
  loraRxLen = n;
  loraRxPos = 0;
  LoRa_rxMode();
  if (n > 0) relay.note(loraRxBuf, n, loraRxRssi);  // the bytes as received - queued if it needs a relay
  return n;
}

// ─────────────────────────────────────────────────────────────────────────────────────────────
// Field time sync (Annabelle/Field_Time_Sync_Proposal, 2026-10-07), same as Daffodil.ino.
// Annabelle's WeatherForecastUpdate carries its NTP-corrected time (annabelleTime, in the
// getTimeForCodeGeneration() convention) and a TOTP calculated at that time, so the packet can be
// authenticated whatever this RTC says.
#define TIME_SYNC_TOLERANCE_SEC 5      // correct the RTC when it is further off than this
#define TIME_SYNC_MAX_JUMP_SEC  7200   // larger jumps only after the RTC lost power (replay guard)
#define TIME_SYNC_PREFS         "timesync"
#define TIME_SYNC_LAST_KEY      "lastAnnT"

// The PCF8563 lost power since it was last set: VL bit in the seconds register, or a year that
// can't be right.
bool rtcLostPower() {
  Wire.beginTransmission(0x51);
  Wire.write(0x02);
  if (Wire.endTransmission() != 0) return false;
  Wire.requestFrom(0x51, 1);
  if (!Wire.available()) return false;
  bool vl = Wire.read() & 0x80;
  return vl || currentTimerRecord.year < 2025;
}

// Writes a getTimeForCodeGeneration()-style time into the RTC. Writing the seconds register
// also clears the VL bit.
void writeRtcFromCodeTime(uint32_t codeTime) {
  time_t fields = (time_t)codeTime + timeManager.timeZoneHours * 3600L;  // back to local wall-clock fields
  struct tm t;
  gmtime_r(&fields, &t);
  auto bcd = [](int v) -> uint8_t { return (uint8_t)(((v / 10) << 4) | (v % 10)); };
  Wire.beginTransmission(0x51);  // PCF8563
  Wire.write(0x02);
  Wire.write(bcd(t.tm_sec));
  Wire.write(bcd(t.tm_min));
  Wire.write(bcd(t.tm_hour));
  Wire.write(bcd(t.tm_mday));
  Wire.write(bcd(t.tm_wday));
  Wire.write(bcd(t.tm_mon + 1));
  Wire.write(bcd(t.tm_year - 100));
  Wire.endTransmission();
}

// Checks a WeatherForecastUpdate and, if it is genuine, sets the RTC from it. Returns whether the
// packet is accepted (forecast included):
//  - the code must match annabelleTime (proves it knows the shared secret)
//  - annabelleTime must be later than the last accepted one (kept in NVS) - no replays
//  - and within TIME_SYNC_MAX_JUMP_SEC of this clock, unless the RTC lost power
bool acceptAnnabelleTime(const WeatherForecastUpdate &u) {
  if (u.annabelleTime == 0 || secretManager.generateCodeAt(u.annabelleTime) != u.totpcode) {
    if (debug) Serial.println(" time sync: code does not match annabelleTime");
    return false;
  }
  Preferences prefs;
  prefs.begin(TIME_SYNC_PREFS, false);
  uint32_t last = prefs.getUInt(TIME_SYNC_LAST_KEY, 0);
  if (u.annabelleTime <= last) {
    prefs.end();
    if (debug) Serial.printf(" time sync: annabelleTime %u not after last accepted %u (replay?)\n", u.annabelleTime, last);
    return false;
  }
  long deviceTime = codeTimeNow();
  long diff = (long)u.annabelleTime - deviceTime;
  if (labs(diff) > TIME_SYNC_MAX_JUMP_SEC && !rtcLostPower()) {
    prefs.end();
    if (debug) Serial.printf(" time sync: clock %ld s off, more than %d s - not corrected (set it by hand)\n", diff, TIME_SYNC_MAX_JUMP_SEC);
    return false;
  }
  prefs.putUInt(TIME_SYNC_LAST_KEY, u.annabelleTime);
  prefs.end();
  if (labs(diff) > TIME_SYNC_TOLERANCE_SEC) {
    writeRtcFromCodeTime(u.annabelleTime);
    currentTimerRecord = timeManager.now();  // so the weather timestamp below is on the corrected clock
    if (debug) Serial.printf(" time sync: RTC corrected by %ld s (Annabelle %s)\n", diff, (u.flags & WEATHER_FLAG_DST) ? "DST" : "standard time");
  }
  return true;
}

// Checks a DeviceCommandRecord and carries it out. Accepted only when:
//  - the checksum matches and it is addressed to this unit's serial
//  - the code matches senderTime (proves the sender knows the shared secret)
//  - senderTime is within DEVICE_COMMAND_MAX_CLOCK_DIFF_SEC of this clock
//  - senderTime is later than the last command accepted from that sender (kept in NVS) - no replays
bool acceptDeviceCommand(const DeviceCommandRecord &c) {
  if (deviceCommandChecksum(c) != c.checksum) return false;
  if (memcmp(c.serialnumberarray, langleyData.serialnumberarray, 8) != 0) return false;  // another unit's
  if (c.senderTime == 0 || secretManager.generateCodeAt(c.senderTime) != c.totpcode) {
    if (debug) Serial.println(" command: code does not match senderTime");
    return false;
  }
  long now = codeTimeNow();
  if (labs((long)c.senderTime - now) > DEVICE_COMMAND_MAX_CLOCK_DIFF_SEC) {
    if (debug) Serial.printf(" command: sender clock %ld s off\n", (long)c.senderTime - now);
    return false;
  }
  char key[12];
  snprintf(key, sizeof(key), "lastCmd%u", c.sender);
  Preferences prefs;
  prefs.begin(TIME_SYNC_PREFS, false);
  uint32_t last = prefs.getUInt(key, 0);
  if (c.senderTime <= last) {
    prefs.end();
    if (debug) Serial.printf(" command: senderTime %u not after last accepted %u (replay?)\n", c.senderTime, last);
    return false;
  }
  prefs.putUInt(key, c.senderTime);
  prefs.end();

  if (c.command == DEVICE_COMMAND_WIFI_ON) {
    int minutes = c.minutes ? min((int)c.minutes, WIFI_ON_DEMAND_MAX_MIN) : WIFI_ON_DEMAND_DEFAULT_MIN;
    wifiOnDemandUntil = (uint32_t)(now + minutes * 60L);
    wifiAutoSuppressedUntil = 0;
    if (debug) Serial.printf(" command: WiFi on for %d min\n", minutes);
  } else if (c.command == DEVICE_COMMAND_WIFI_OFF) {
    wifiOnDemandUntil = 0;
    wifiAutoSuppressedUntil = (uint32_t)(now + WIFI_OFF_SUPPRESS_AUTO_SEC);
    wifiOffRequested = true;
    if (debug) Serial.println(" command: WiFi off");
  } else {
    return false;
  }
  return true;
}

// Handles a packet copied into loraRxBuf: a weather forecast (which also corrects the clock) or a
// device command. Langley never downloads forecasts itself (its WiFi is a local web page only), so
// Annabelle's broadcast or reply is its only source of forecast data. Called from loop() and
// listenForReplies(), never from the DIO0 interrupt.
void processLoraPacket(int packetSize) {
  if (packetSize == 0) return;

  if (packetSize == sizeof(WeatherForecastUpdate)) {
    WeatherForecastUpdate update;
    loraRxRead((uint8_t *)&update, sizeof(update));
    if (!acceptAnnabelleTime(update)) {  // also sets the RTC from Annabelle's time
      if (debug) Serial.println("Weather forecast rejected");
      return;
    }
    memcpy(weatherForecasts, update.forecasts, sizeof(weatherForecasts));
    haveWeatherForecast = true;
    rtc_weatherRssi = (int16_t)loraRxRssi;
    rtc_weatherSnrQ = (int8_t)lroundf(loraRxSnr * 4);
    lastWeatherForecastSeconds = timeManager.getCurrentTimeInSeconds(currentTimerRecord);
    if (solarInfo != nullptr) solarInfo->setWeatherForecast(weatherForecasts, 4);
    if (debug) Serial.println("Weather forecast updated via LoRa");
  } else if (packetSize == sizeof(DeviceCommandRecord)) {
    DeviceCommandRecord command;
    loraRxRead((uint8_t *)&command, sizeof(command));
    if (isBroadcastPing(command.serialnumberarray, command.command)) {
      handlePing(command);  // Paula's signal survey - see handlePing
      return;
    }
    bool accepted = acceptDeviceCommand(command);
    if (debug) Serial.printf("DeviceCommand %u (%u min) from sender %u: %s\n", command.command,
                             command.minutes, command.sender, accepted ? "accepted" : "ignored");
  } else if (packetSize == sizeof(DigitalStablesData)) {
    // A Daffodil (e.g. Pool), for the pump rule. The pump acts on this data, so it must carry this farm's
    // TOTP code (same check as Daffodil.ino does on DigitalStablesData) and a good checksum.
    DigitalStablesData d;
    loraRxRead((uint8_t *)&d, sizeof(d));
    bool codeOk = secretManager.checkCode(d.totpcode, timeManager.getTimeForCodeGeneration(currentTimerRecord));
    if (codeOk && d.checksum == calculateChecksum(d)) heardRecord(PUMP_RULE_TYPE_DAFFODIL, d.devicename, sizeof(d.devicename), &d, sizeof(d));
    else if (debug) Serial.printf("DigitalStablesData from %.12s ignored: %s\n", d.devicename, codeOk ? "bad checksum" : "TOTP code not valid");
  } else if (packetSize == sizeof(ChinampaData)) {
    // Needs a valid TOTP code too. Chinampa did not fill totpcode as of 2026-11-06 (Daffodil.ino), so
    // its packets are ignored until it does.
    ChinampaData c;
    loraRxRead((uint8_t *)&c, sizeof(c));
    if (secretManager.checkCode(c.totpcode, timeManager.getTimeForCodeGeneration(currentTimerRecord)))
      heardRecord(PUMP_RULE_TYPE_CHINAMPA, c.devicename, sizeof(c.devicename), &c, sizeof(c));
    else if (debug) Serial.printf("ChinampaData from %.16s ignored: TOTP code not valid\n", c.devicename);
  }
  // LangleyData has no TOTP code, so Langleys (and other Glorias) cannot be used in the pump rule.
}

// ---- Signal survey ping (2026-11-03), same as Daffodil.ino ----
// Paula's Nearby Devices map pings every device at once (DEVICE_COMMAND_PING): "who hears me from
// here?". Langley answers with a LinkAckRecord - how strongly it heard the ping, how well it hears
// Annabelle (its last forecast), and where it is - in its own slot (linkAckDelayMs, from the serial),
// counted from when the ping arrived (loraRxAtMs), since loop() only handles packets on its 1 s
// tick. Checked like a command (checksum, code, clock); the replay check is in RAM - nothing changes.
uint32_t lastPingSenderTime = 0;
bool linkAckPending = false;
uint32_t linkAckDueMs = 0;
LinkAckRecord pendingLinkAck;

void handlePing(const DeviceCommandRecord &c) {
  if (deviceCommandChecksum(c) != c.checksum) return;
  if (c.senderTime == 0 || secretManager.generateCodeAt(c.senderTime) != c.totpcode) {
    if (debug) Serial.println("ping: code does not match senderTime");
    return;
  }
  long now = codeTimeNow();
  if (labs((long)c.senderTime - now) > DEVICE_COMMAND_MAX_CLOCK_DIFF_SEC) {
    if (debug) Serial.printf("ping: sender clock %ld s off\n", (long)c.senderTime - now);
    return;
  }
  if (c.senderTime <= lastPingSenderTime) return;  // the same ping again
  lastPingSenderTime = c.senderTime;
  LinkAckRecord a;
  a.probeTime = c.senderTime;
  a.probeSeq = (uint16_t)(c.reserved[0] | (c.reserved[1] << 8));
  memcpy(a.serialnumberarray, langleyData.serialnumberarray, 8);
  strncpy(a.devicename, langleyData.devicename, sizeof(a.devicename) - 1);
  a.kind = LINK_ACK_KIND_LANGLEY;
  a.probeRssi = (int16_t)loraRxRssi;
  a.probeSnrQ = (int8_t)lroundf(loraRxSnr * 4);
  if (rtc_weatherRssi != 0 && haveWeatherForecast) {
    long age = timeManager.getCurrentTimeInSeconds(currentTimerRecord) - lastWeatherForecastSeconds;
    a.gatewayRssi = rtc_weatherRssi;
    a.gatewaySnrQ = rtc_weatherSnrQ;
    a.gatewayAgeSec = (uint16_t)constrain(age, 0L, 65534L);
  }
  a.latitude = langleyData.latitude;
  a.longitude = langleyData.longitude;
  linkAckSeal(a);
  pendingLinkAck = a;
  linkAckDueMs = loraRxAtMs + linkAckDelayMs(a.serialnumberarray, false);
  linkAckPending = true;
  if (debug) Serial.printf("ping %u #%u heard at %d dBm - answering\n", c.senderTime, a.probeSeq, loraRxRssi);
}

// The answer, with CAD + back-off like sendLangleyData() (which sends only LangleyData).
void sendLinkAck(const LinkAckRecord &a) {
  if (!loraActive) return;
  LoRa_txMode();
  for (int retries = 0; retries < MAX_RETRIES; retries++) {
    if (performCAD() == LORA_OK) {
      LoRa.beginPacket();
      LoRa.write((const uint8_t *)&a, sizeof(a));
      LoRa.endPacket(false);
      break;
    }
    delay(random(MIN_BACKOFF * (1 << retries), MAX_BACKOFF * (1 << retries)));
  }
  LoRa_rxMode();
}

// Sends the answer once its slot has come. wait: block until then - used before sleeping.
void sendPendingLinkAck(bool wait) {
  if (!linkAckPending) return;
  if (wait) {
    while ((int32_t)(millis() - linkAckDueMs) < 0) delay(5);
  } else if ((int32_t)(millis() - linkAckDueMs) < 0) {
    return;
  }
  linkAckPending = false;
  sendLinkAck(pendingLinkAck);
}

// Weather and commands on request, same as Daffodil.ino's listenForReplies(). A sleeping unit is
// awake only a short window per wake and almost never hears Annabelle's 5-minute broadcast, so:
//  - when the forecast is stale, the pre-sleep data packet says so (opMode bit 1 clear) and
//    Annabelle answers right after this unit's VitalSigns - listen WEATHER_REPLY_LISTEN_MS for it
//  - Annabelle and Paula hold a DeviceCommandRecord for a sleeping unit and send it at that same
//    moment, before any weather reply - with a fresh forecast listen only COMMAND_LISTEN_MS for it
// Called from goToSleep() right after sendVitalSigns().
void listenForReplies() {
  if (!loraActive) return;
  bool weatherStale = !weatherIsFresh();
  bool commandWindow = LISTEN_FOR_COMMANDS_AT_NIGHT || hourlySolarPowerData.efficiency > 0;
  if (!weatherStale && !commandWindow) return;
  unsigned long window = weatherStale ? WEATHER_REPLY_LISTEN_MS : COMMAND_LISTEN_MS;
  bool commandHeard = false;
  LoRa_rxMode();
  unsigned long start = millis();
  while (millis() - start < window) {
    if (loraDio0Fired) {
      loraDio0Fired = false;
      int n = loraCopyPacket();
      if (n == sizeof(WeatherForecastUpdate) || n == sizeof(DeviceCommandRecord)) {
        processLoraPacket(n);
        if (n == sizeof(DeviceCommandRecord)) commandHeard = true;
        // Stale: wait for the forecast (a command comes before it). Fresh: only a command was due.
        if (weatherStale ? weatherIsFresh() : commandHeard) break;
      }
    }
    delay(5);
  }
  if (debug) Serial.printf("listened %lu ms: weather %s, command %s\n", millis() - start,
                           !weatherStale ? "fresh" : weatherIsFresh() ? "accepted" : "not received",
                           commandHeard ? "heard" : "none");
}

// XOR checksum over every byte of T except the "checksum" member itself - same approach as
// Daffodil.ino's calculateChecksum<T>(), simplified since Langley only ever sends one struct type.
template<typename T>
uint8_t calculateChecksum(const T &data) {
  uint8_t checksum = 0;
  const uint8_t *dataPtr = (const uint8_t *)&data;
  size_t checksumOffset = offsetof(T, checksum);
  for (size_t i = 0; i < checksumOffset; i++) checksum ^= dataPtr[i];
  for (size_t i = checksumOffset + sizeof(uint8_t); i < sizeof(T); i++) checksum ^= dataPtr[i];
  return checksum;
}

void LoRa_txMode() {
  LoRa.idle();             // set standby mode
  LoRa.disableInvertIQ();  // normal mode
}

void LoRa_rxMode() {
  LoRa.disableInvertIQ();  // normal mode
  LoRa.receive();          // set receive mode
}

// Channel-Activity-Detect: samples RSSI before transmitting so two field units don't talk
// over each other. Same approach as Daffodil.ino's performCAD().
LoRaError performCAD() {
  if (!loraActive) return LORA_INIT_FAILED;

  LoRa.idle();
  LoRa.receive();

  const int SAMPLES = 4;
  float rssiSum = 0;
  for (int i = 0; i < SAMPLES; i++) {
    rssiSum += LoRa.rssi();
    delayMicroseconds(500);
  }
  avgRssi = rssiSum / SAMPLES;

  if (avgRssi > CAD_RSSI_THRESHOLD) {
    if (debug) {
      Serial.print("Channel Busy! RSSI: ");
      Serial.println(avgRssi);
    }
    LoRa.idle();
    return LORA_CHANNEL_BUSY;
  }

  if (debug) {
    Serial.print("Channel Clear. RSSI: ");
    Serial.println(avgRssi);
  }
  errorManager.clearLoRaError(LORA_CHANNEL_BUSY);
  return LORA_OK;
}

// OLED, laid out like Annabelle's pages: centred header with the device name and RTC time, then
// size-1 lines (21 characters). Replaces Langley's two TM1637 displays; same values, one page.
void centerText(String text, int y) {
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, y);
  display.print(text);
}

const char *operatingStatusText(float status) {
  switch ((int)status) {
    case OPERATING_STATUS_SLEEP: return "SLEEP";
    case OPERATING_STATUS_NO_LED: return "NO_LED";
    case OPERATING_STATUS_FULL_MODE: return "FULL";
    case OPERATING_STATUS_CLOUDY: return "CLOUDY";
    case OPERATING_STATUS_COMMA: return "COMMA";
    default: return "?";
  }
}

// Start-up screen like Annabelle's: the name large, then the build time, held 2 s
void showSplash() {
  if (!foundOled) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(2);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds("Gloria", 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, 6);
  display.print("Gloria");
  char v[8];
  snprintf(v, sizeof(v), "v%d", FIRMWARE_VERSION);
  display.getTextBounds(v, 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, 28);
  display.print(v);
  display.setTextSize(1);
  centerText(__DATE__ " " __TIME__, 54);
  display.display();
  delay(2000);
}

void oledScreenSecondsLoad() {
  Preferences p;
  p.begin("gloria", true);
  uint8_t v = p.getUChar("screenSec", OLED_SCREEN_SECONDS_DEFAULT);
  p.end();
  oledScreenSeconds = constrain(v, OLED_SCREEN_SECONDS_MIN, OLED_SCREEN_SECONDS_MAX);
}

String oledScreenSecondsSet(const String &value) {
  long v = value.toInt();
  if (v < OLED_SCREEN_SECONDS_MIN || v > OLED_SCREEN_SECONDS_MAX) return "Screen seconds must be 1 to 60";
  oledScreenSeconds = (uint8_t)v;
  Preferences p;
  p.begin("gloria", false);
  p.putUChar("screenSec", (uint8_t)v);
  p.end();
  return "";
}

// Minutes between RS485 sensor rounds (sensorSampleMinutes above)
void sensorSampleMinutesLoad() {
  Preferences p;
  p.begin("gloria", true);
  uint8_t v = p.getUChar("sampleMin", SENSOR_SAMPLE_MINUTES_DEFAULT);
  p.end();
  sensorSampleMinutes = constrain(v, 1, SENSOR_SAMPLE_MINUTES_MAX);
}

String sensorSampleMinutesSet(const String &value) {
  long v = value.toInt();
  if (v < 1 || v > SENSOR_SAMPLE_MINUTES_MAX) return "Minutes must be 1 to 60";
  sensorSampleMinutes = (uint8_t)v;
  Preferences p;
  p.begin("gloria", false);
  p.putUChar("sampleMin", (uint8_t)v);
  p.end();
  return "";
}

// WiFi at night (wifiAtNight above)
void wifiAtNightLoad() {
  Preferences p;
  p.begin("gloria", true);
  wifiAtNight = p.getBool("wifiNight", true);
  p.end();
}

String wifiAtNightSet(const String &value) {
  if (value != "0" && value != "1") return "on must be 0 or 1";
  wifiAtNight = value == "1";
  Preferences p;
  p.begin("gloria", false);
  p.putBool("wifiNight", wifiAtNight);
  p.end();
  return "";
}

// Main-screen cards (mainCardsJson above)
static void fittedFromCards() {
  JsonDocument d;
  if (deserializeJson(d, mainCardsJson)) return;
  pumpFitted = d["pump"]["show"] | true;
  flowFitted = d["flow"]["show"] | true;
  CardSetting list[CARD_SETTINGS_MAX];
  uint8_t n = 0;
  for (JsonPair kv : d.as<JsonObject>()) {
    const char *key = kv.key().c_str();
    int addr = atoi(key);
    if (addr < 1 || addr > 247 || n >= CARD_SETTINGS_MAX) continue;
    const char *dot = strchr(key, '.');
    JsonVariant c = kv.value();
    CardSetting &s = list[n++];
    s.addr = addr;
    s.term = dot ? atoi(dot + 1) : 0;
    s.show = c["show"].is<bool>() ? (c["show"].as<bool>() ? 1 : 0) : -1;
    s.tank = c["tank"] | 0;
    s.offset = c["offset"] | 0;
    s.empty = c["empty"] | 0;
    s.full = c["full"] | 0;
  }
  portENTER_CRITICAL(&cardSettingsMux);
  memcpy(cardSettings, list, sizeof(list));
  cardSettingCount = n;
  portEXIT_CRITICAL(&cardSettingsMux);
}

static CardSetting cardSettingOf(uint8_t addr, uint8_t term) {
  CardSetting s = { addr, term, -1, 0, 0, 0, 0 };
  portENTER_CRITICAL(&cardSettingsMux);
  for (uint8_t i = 0; i < cardSettingCount; i++) {
    if (cardSettings[i].addr == addr && cardSettings[i].term == term) { s = cardSettings[i]; break; }
  }
  portEXIT_CRITICAL(&cardSettingsMux);
  return s;
}

void mainCardsLoad() {
  if (mainCardsLoaded) return;
  Preferences p;
  p.begin("gloria", true);
  mainCardsJson = p.isKey("mainCards") ? p.getString("mainCards", "{}") : String("{}");
  p.end();
  mainCardsLoaded = true;
  fittedFromCards();
}

// Only the fields given change; an empty name / empty / full / tank / offset removes that field.
String mainCardSet(const String &key, const String *show, const String *name, const String *empty, const String *full,
                   const String *tank, const String *offset) {
  if (key == "pump") {  // whether this Gloria has a pump
    // Never by mistake on a unit that runs one: its rule has to be emptied first, which needs the authenticator code
    if (show && *show != "1" && (pumpRelayOn || pumpRule.startCount)) return "The pump is running or has a start rule: remove the rule under P first";
  } else if (key != "flow") {  // "flow" = Gloria's own flow meter
    int dot = key.indexOf('.');
    long addr = (dot < 0 ? key : key.substring(0, dot)).toInt();
    long term = dot < 0 ? 0 : key.substring(dot + 1).toInt();
    if (addr < 1 || addr > 247 || (dot >= 0 && (term < 1 || term > 4))) return "Bad card key";
  }
  if (name && name->length() > 24) return "Name: 24 letters at most";
  mainCardsLoad();
  JsonDocument d;
  if (deserializeJson(d, mainCardsJson) || !d.is<JsonObject>()) d.to<JsonObject>();
  JsonObject all = d.as<JsonObject>();
  if (!all[key].is<JsonObject>()) {
    if (all.size() >= MAIN_CARDS_MAX) return "Too many main-screen cards";
    all[key].to<JsonObject>();
  }
  JsonObject o = all[key].as<JsonObject>();
  if (show) o["show"] = *show == "1";
  if (name) {
    if (name->length()) o["name"] = *name;
    else o.remove("name");
  }
  const String *mm[2] = {empty, full};
  const char *mmKey[2] = {"empty", "full"};
  for (uint8_t k = 0; k < 2; k++) {
    if (!mm[k]) continue;
    long v = mm[k]->toInt();
    if (!mm[k]->length()) o.remove(mmKey[k]);
    else if (v < 30 || v > 10000) return "Distances are 30 to 10000 mm";
    else o[mmKey[k]] = v;
  }
  if (o["empty"].is<long>() && o["full"].is<long>() && o["full"].as<long>() >= o["empty"].as<long>())
    return "Full must be a shorter distance than empty (the water is closer to the sensor when full)";
  if (tank) {
    long v = tank->toInt();
    if (!tank->length()) o.remove("tank");
    else if (v < 100 || v > 100000) return "Water depth when full is 10 to 10000 cm";
    else o["tank"] = v;
  }
  if (offset) {
    long v = offset->toInt();
    if (!offset->length()) o.remove("offset");
    else if (v < -1000 || v > 10000) return "Sensor height is -100 to 1000 cm";
    else o["offset"] = v;
  }
  if (o["tank"].is<long>() && o["offset"].is<long>() && o["offset"].as<long>() >= o["tank"].as<long>())
    return "The sensor must be lower than the water when full";
  String out;
  serializeJson(d, out);
  if (out.length() > MAIN_CARDS_MAX_JSON) return "Too many main-screen settings";
  mainCardsJson = out;
  fittedFromCards();
  Preferences p;
  p.begin("gloria", false);
  p.putString("mainCards", out);
  p.end();
  return "";
}

// Five screens, each shown oledScreenSeconds in turn: 1 pump relay, 2 sensors, 3 RS485 sensors, 4 power, 5 comms.
// The header is the device name, the RTC time and the screen number; then six size-1 lines.
#define OLED_SCREEN_COUNT 5  // seconds per screen: oledScreenSeconds (web cog panel, default 4)
uint8_t oledScreen = 0;
uint32_t oledScreenSinceMs = 0;

static void oledHeader(uint8_t screen) {
  char t[6], h[22];
  snprintf(t, sizeof(t), "%02d:%02d", currentTimerRecord.hour, currentTimerRecord.minute);
  // "NoData" is what getDeviceSensorConfig() gives before SetDeviceName / SetDeviceSensorConfig
  String name = langleyData.devicename[0] && strcmp(langleyData.devicename, "NoData") != 0 ? String(langleyData.devicename)
                                                                                         : String("Gloria");
  if (name.length() > 11) name = name.substring(0, 11);
  uint8_t skipped = pumpFitted ? 0 : 1;  // no pump screen without a pump
  snprintf(h, sizeof(h), "%s %s %u/%u", name.c_str(), t, screen + 1 - skipped, OLED_SCREEN_COUNT - skipped);
  centerText(h, 0);
  display.setTextSize(1);
  display.setCursor(0, 10);
}

static void oledScreenPump() {
  char line[22];
  snprintf(line, sizeof(line), "%-6s Pump %s", autoMode() ? "AUTO" : "MANUAL", pumpRelayOn ? "ON" : "off");
  display.println(line);
  if (pumpRelayOn) {
    uint32_t sec = (millis() - pumpOnSinceMs) / 1000;
    snprintf(line, sizeof(line), " %s %lum%02lus", pumpReasonText(pumpReason), (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  } else {
    snprintf(line, sizeof(line), " %s", pumpReasonText(pumpReason));
  }
  display.println(line);
  snprintf(line, sizeof(line), "Flow %5.1fL/m %6.0fL", flowRateLpm, flowTotalLitres);
  display.println(line);
  snprintf(line, sizeof(line), "Main sw %s", foundSw1Sense ? (emergencyClosed ? "on" : "OFF") : "not read");
  display.println(line);
  int noFlowLeft = pumpNoFlowSecLeft();
  if (pumpDryRunFault) display.println("NO FLOW: press START");
  else if (noFlowLeft >= 0) {
    snprintf(line, sizeof(line), "No flow: stop in %3ds", noFlowLeft);
    display.println(line);
  } else if (pumpDataStale) display.println("Rule data stale");
  else if (pumpRule.solarPump && pumpSunPct() >= 0) {
    snprintf(line, sizeof(line), "Sun %d%% (needs %u%%)", pumpSunPct(), pumpRule.sunMinPct);
    display.println(line);
  }
}

static void oledScreenSensors() {
  char line[22];
  if (flowFitted) {
    snprintf(line, sizeof(line), "Flow %5.1f L/min", flowRateLpm);
    display.println(line);
    snprintf(line, sizeof(line), "Total %8.1f L", flowTotalLitres);
    display.println(line);
  }
  snprintf(line, sizeof(line), "RS485 %u sensor%s%s", rs485Bus.deviceCount(), rs485Bus.deviceCount() == 1 ? "" : "s",
           rs485Bus.anyMissing() ? " !" : "");
  display.println(line);
  if (!isnan(langleyData.temperature)) {
    snprintf(line, sizeof(line), "Board %5.1fC", langleyData.temperature);
    display.println(line);
  }
  if (batteryThermistorPresent) {
    snprintf(line, sizeof(line), "Battery %5.1fC", batteryThermistorC);
    display.println(line);
  }
  snprintf(line, sizeof(line), "RTC cell %4.2fV", langleyData.rtcBatVolt);
  display.println(line);
}

// RS485 sensors: per sensor a title line (role or model, "#10" = its Modbus address), then its values two per
// row in two columns ("M  23.4%   T  25.4C"), or an unknown device's raw registers, or MISSING. Six lines below
// the header: the 7-in-1 soil probe takes five (title + four rows of M T / pH EC / N P / K Salt).
#define OLED_COL2_X 66
static void oledValueCell(const ModbusSensorValue &v, float x, int16_t px) {
  char cell[12], num[10];
  if (isnan(x)) snprintf(num, sizeof(num), "--");
  else snprintf(num, sizeof(num), "%.*f%s", v.decimals > 1 ? 1 : v.decimals, x, strlen(v.units) == 1 ? v.units : "");
  snprintf(cell, sizeof(cell), "%-3s%6s", v.abbr ? v.abbr : v.id, num);
  display.setCursor(px, display.getCursorY());
  display.print(cell);
}

static void oledScreenRs485() {
  static ModbusSensorDevice devs[MSB_MAX_DEVICES];
  uint8_t n = rs485Bus.snapshot(devs);
  char line[22];
  uint8_t lines = 0;
  if (n == 0) {
    display.println("RS485: no sensors");
    lines++;
  }
  for (uint8_t i = 0; i < n && lines < 6; i++) {
    const ModbusSensorDevice &d = devs[i];
    if (d.status == MSB_STATUS_OK && d.driver >= 0 && strcmp(MODBUS_SENSOR_DRIVERS[d.driver].id, "irrain") == 0) {
      // Gloria's totals, not the sensor's own count
      snprintf(line, sizeof(line), "Rain #%u %s", d.address, rainingNow() ? "RAINING" : "dry");
      display.println(line);
      if (++lines < 6) {
        snprintf(line, sizeof(line), " 10min %4.1f %5.1fmm/h", rainLastMinutes(10) / 10.0f, rainRate());
        display.println(line);
        lines++;
      }
      if (lines < 6) {
        snprintf(line, sizeof(line), " today %8.1f mm", rain.today / 10.0f);
        display.println(line);
        lines++;
      }
      if (lines < 6) {
        snprintf(line, sizeof(line), " total %8.1f mm", rain.total / 10.0f);
        display.println(line);
        lines++;
      }
      continue;
    }
    const char *id = d.role == MSB_ROLE_RAIN ? "Rain" : d.role == MSB_ROLE_SOIL_REF ? "Soil ref"
                     : d.role == MSB_ROLE_SOIL_TEST ? "Soil test" : d.driver >= 0 ? MODBUS_SENSOR_DRIVERS[d.driver].name : "Unknown";
    if (d.status != MSB_STATUS_OK) {
      snprintf(line, sizeof(line), "%.12s #%u %s", id, d.address, d.status == MSB_STATUS_MISSING ? "MISSING" : "found");
      display.println(line);
      lines++;
    } else if (d.driver >= 0) {
      uint8_t nv = modbusValueCount(d);  // a converter's values depend on what is on its terminals
      snprintf(line, sizeof(line), "%.17s #%u", id, d.address);
      display.println(line);
      lines++;
      for (uint8_t v = 0; v < nv && lines < 6; v += 2) {
        oledValueCell(modbusValueInfo(d, v), d.values[v], 0);
        if (v + 1 < nv) oledValueCell(modbusValueInfo(d, v + 1), d.values[v + 1], OLED_COL2_X);
        display.println();
        lines++;
      }
    } else {  // unknown model: address, baud, first registers raw
      int k = snprintf(line, sizeof(line), "?#%u %u:", d.address, (unsigned)(d.baud / 100));
      for (uint8_t r = 0; r < d.rawCount && k < (int)sizeof(line); r++) k += snprintf(line + k, sizeof(line) - k, " %u", d.raw[r]);
      display.println(line);
      lines++;
    }
  }
  if (rs485Bus.scanning() && lines < 6) {
    snprintf(line, sizeof(line), "scanning %u%%", rs485Bus.scanProgress());
    display.println(line);
  }
}

static const char *chargerText() {
  if (chargerState == CHARGER_NO_INPUT) return "no input";
  if (chargerState == CHARGER_COMPLETE) return "complete";
  if (chargerState == CHARGER_SUSPENDED) return "suspended";
  if (chargerState == CHARGER_INVALID) return "fault";
  if (chargerState != CHARGER_CHARGING) return "?";
  switch (chargeStage) {
    case STAGE_BULK: return "bulk";
    case STAGE_ABSORPTION: return "absorb";
    case STAGE_FLOAT: return "float";
    default: return "charging";
  }
}

static void oledScreenPower() {
  char line[22];
  // one line each (21 characters): "Sol 18.92V   58mA v6" / "Bat 13.62V   -10mA", the firmware version at the right
  char ver[8];
  snprintf(ver, sizeof(ver), "v%d", FIRMWARE_VERSION);
  snprintf(line, sizeof(line), "Sol %5.2fV %4dmA %3s", langleyData.solarVoltage, (int)langleyData.solarCurrentMa, ver);
  display.println(line);
  snprintf(line, sizeof(line), "Bat %5.2fV %5dmA", langleyData.batteryVoltage, (int)langleyData.batteryCurrentMa);
  display.println(line);
  snprintf(line, sizeof(line), "Chg %-9s %s", chargerText(), operatingStatusText(langleyData.operatingStatus));
  display.println(line);
  if (batteryPowerManager != nullptr && langleyData.batteryVoltage > 0) {
    snprintf(line, sizeof(line), "SOC %3d%%  %s", (int)batteryPowerManager->stateOfCharge(langleyData.batteryVoltage),
             usingSolarPower ? "solar" : "no solar");
    display.println(line);
  }
}

static void oledScreenComms() {
  char line[22];
  uint8_t wifi = wifiStatusCode();  // 0 off, 1 access point, 2 no internet, 3 internet
  snprintf(line, sizeof(line), "WiFi %s", wifi == 1 ? "access point" : wifi == 2 ? "on, no internet" : wifi == 3 ? "internet" : "off");
  display.println(line);
  if (wifi != 0 && ipAddress.length()) display.println(" " + ipAddress);
  else display.println("");
  snprintf(line, sizeof(line), "LoRa %s  relay %s", loraActive ? "ok" : "FAIL", relay.on ? "on" : "off");
  display.println(line);
  if (loraRxAtMs != 0) {
    uint32_t age = (millis() - loraRxAtMs) / 1000;
    snprintf(line, sizeof(line), " last %lus %ddBm", (unsigned long)age, loraRxRssi);
  } else {
    snprintf(line, sizeof(line), " nothing heard yet");
  }
  display.println(line);
  int heard = 0;
  for (int i = 0; i < HEARD_MAX_DEVICES; i++)
    if (heardDevices[i].used) heard++;
  snprintf(line, sizeof(line), " devices %d  rly %lu", heard, (unsigned long)relay.sent);
  display.println(line);
  snprintf(line, sizeof(line), " weather %s", weatherIsFresh() ? "fresh" : "stale");
  display.println(line);
}

void updateDisplays() {
  if (awakeDark || !foundOled || !shieldPowered) return;  // awake and dark: the screen stays off
  if (pumpNoFlowSecLeft() >= 0) {  // waiting for the water to reach the flow meter: hold the pump screen's countdown
    oledScreen = 0;
    oledScreenSinceMs = millis();
  } else if (millis() - oledScreenSinceMs >= oledScreenSeconds * 1000UL) {
    if (oledScreenSinceMs != 0) oledScreen = (oledScreen + 1) % OLED_SCREEN_COUNT;
    oledScreenSinceMs = millis();
  }
  if (!pumpFitted && oledScreen == 0) oledScreen = 1;
  display.clearDisplay();
  oledHeader(oledScreen);
  switch (oledScreen) {
    case 0: oledScreenPump(); break;
    case 1: oledScreenSensors(); break;
    case 2: oledScreenRs485(); break;
    case 3: oledScreenPower(); break;
    default: oledScreenComms(); break;
  }
  display.display();
}

// LED 3 - RTC backup coin cell (CR1220, nominal 3.0V):
//   Green  | rtcBatVolt >= 2.7V
//   Orange | 2.4V <= rtcBatVolt < 2.7V
//   Red    | rtcBatVolt < 2.4V, or < 0 (read error / floating pin, see readSensorData())
//
// LED 4 - main system battery, same thresholds driving updateOperatingMode()'s COMMA/SLEEP
// decisions (BatteryPowerManager::commaVoltage()/sleepingVoltage(), currently 11.6V/12.0V for
// both chemistries) - so this LED always agrees with what the unit is actually about to do:
//   Green  | batteryVoltage >= sleepingVoltage()
//   Orange | commaVoltage() <= batteryVoltage < sleepingVoltage()
//   Red    | batteryVoltage < commaVoltage()
// Gloria's LEDs (Ari, 2026-11-18):
//   0 WiFi: green = own access point, blue = router with internet, orange = router without internet
//   1 LoRa: green = active, blue = relay mode on, red = LoRa failed
//   2 Annabelle: green = receiving Annabelle (a forecast under 31 min old), red = not
//   3 RTC coin cell: green >= 2.7 V, orange >= 2.4 V, red below (or no reading)
//   4 flow: blue while the flow meter counts
//   5 RS485 sensors: off = none found, green = all answering, red = one is missing
//   6 main switch SW1 (Ari, 2026-11-27): yellow = OFF (pump will not run), green = on, off = cannot be read
//   7 pump mode: green = AUTO, blue = MANUAL
//   8 pump: off = not running, green = running, yellow = AUTO could run but a device the rule uses is not heard
//     (data stale, pump off), red flashing = stopped for no flow (blinkPumpFaultLed())
//   (Ari, 2026-12-07: stale data had turned all nine yellow, hiding what the others show - now only LED 8)
//   8 flashing red: pump stopped for no flow - press START to clear. The other LEDs keep showing their own status
//   (Ari, 2026-11-27: LED 7 had turned red in a fault and no longer said AUTO / MANUAL)
// deviceviews-detail.js (gloriaLedRow) shows the same colours on the Gloria card - keep the two in step.
void updateStatusLed() {
  // COMMA / NO_LED: battery protection takes priority over status indication - LEDs off (as Langley).
  if (langleyData.operatingStatus == OPERATING_STATUS_COMMA || langleyData.operatingStatus == OPERATING_STATUS_NO_LED) {
    memset(ledMeaning, 0, sizeof(ledMeaning));
    FastLED.clear(true);
    return;
  }
  // CLOUDY: on every other refresh, as Langley/Daffodil, to cut LED power
  bool isCloudy = (langleyData.operatingStatus == OPERATING_STATUS_CLOUDY);
  bool cloudySkip = isCloudy && !cloudyLedCycleOn;
  if (isCloudy) cloudyLedCycleOn = !cloudyLedCycleOn;

  fill_solid(statusLeds, NUM_STATUS_LEDS, CRGB::Black);
  uint8_t wifi = wifiStatusCode();
  statusLeds[0] = wifi == 1 ? CRGB::Green : wifi == 3 ? CRGB::Blue : wifi == 2 ? CRGB(255, 140, 0) : CRGB::Black;
  statusLeds[1] = !loraActive ? CRGB::Red : relay.on ? CRGB::Blue : CRGB::Green;
  statusLeds[2] = weatherIsFresh() ? CRGB::Green : CRGB::Red;
  // LED 3: RTC backup coin-cell (CR1220, nominal 3.0V). -1 (read error) counts as critical.
  if (langleyData.rtcBatVolt < 0 || langleyData.rtcBatVolt < 2.4f) {
    statusLeds[3] = CRGB::Red;
  } else if (langleyData.rtcBatVolt < 2.7f) {
    statusLeds[3] = CRGB(255, 140, 0);  // orange
  } else {
    statusLeds[3] = CRGB::Green;
  }
  if (flowRateLpm > 0 && flowFitted) statusLeds[4] = CRGB::Blue;
  if (rs485Bus.deviceCount()) statusLeds[5] = rs485Bus.anyMissing() ? CRGB::Red : CRGB::Green;
  if (foundSw1Sense && pumpFitted) statusLeds[6] = emergencyClosed ? CRGB::Green : CRGB(255, 200, 0);
  if (pumpFitted) statusLeds[7] = autoMode() ? CRGB::Green : CRGB::Blue;
  if (pumpDataStale) statusLeds[8] = CRGB(255, 200, 0);
  if (pumpRelayOn) statusLeds[8] = CRGB::Green;
  if (pumpDryRunFault) statusLeds[8] = CRGB::Red;  // flashes: showStatusLeds / blinkPumpFaultLed
  showStatusLeds(cloudySkip);
}

// Keeps what the LEDs stand for in ledMeaning, then lights them - or not, on CLOUDY's off cycle. During a fault
// LED 8 is red in ledMeaning and flashes on the board.
void showStatusLeds(bool cloudySkip) {
  for (uint8_t i = 0; i < NUM_STATUS_LEDS && i < 9; i++) {
    ledMeaning[i] = ((uint32_t)statusLeds[i].r << 16) | ((uint32_t)statusLeds[i].g << 8) | statusLeds[i].b;
  }
  if (cloudySkip) {
    FastLED.clear(true);
    return;
  }
  if (pumpDryRunFault && !pumpFaultBlinkOn) statusLeds[8] = CRGB::Black;
  ledsShow();
}

// LED 8 flashes red (500 ms on, 500 ms off) while the no-flow fault is latched. Called every loop(); leaves the
// LEDs alone when updateStatusLed() keeps them off.
void blinkPumpFaultLed() {
  static uint32_t lastToggleMs = 0;
  if (!pumpDryRunFault || millis() - lastToggleMs < 500) return;
  lastToggleMs = millis();
  pumpFaultBlinkOn = !pumpFaultBlinkOn;
  uint8_t op = langleyData.operatingStatus;
  if (op == OPERATING_STATUS_COMMA || op == OPERATING_STATUS_NO_LED || op == OPERATING_STATUS_CLOUDY) return;
  statusLeds[8] = pumpFaultBlinkOn ? CRGB::Red : CRGB::Black;
  ledsShow();
}

// Refreshes langleyData, stamps a checksum, and sends it - retrying with CAD + random
// backoff on a busy channel. Same structure as Daffodil.ino's sendMessage<T>(), simplified
// to the one struct type Langley sends today.
// TX-summary sampler, called on core 0 while LoRa.endPacket(false) blocks. Valentino's battery
// current is + while charging, so it's negated here (the record wants + = drawn from battery).
bool langleyTxSample(int16_t &batteryDraw_mA, uint16_t &battery_mV) {
  batteryDraw_mA = (int16_t)(-batteryMonitor.getShuntVoltage_mV() / VALENTINO_SHUNT_OHMS);
  battery_mV = (uint16_t)(batteryMonitor.getBusVoltage_V() * 1000.0f);
  return true;
}

// The flow in the LoRa packet (2026-12-15): the average since the last packet that went out, not the 1 s reading
// (flowRateLpm, kept for the OLED, the web page and the no-flow protection). A 1 s window at a YF-G1's few pulses a
// second swings by a quarter either way, and the receivers show one packet's value until the next. Pump off: 0.
uint32_t flowSentPulses = 0, flowSentMs = 0;  // at the last packet sent (flowPacketSent)
float flowRatePacketLpm() {
  if (!pumpRelayOn || pumpRule.qfactor <= 0) return 0;
  uint32_t now = millis();
  if (flowSentMs == 0 || now - flowSentMs < 1000) return flowRateLpm;  // the first packet since boot / wake
  return (flowPulses - flowSentPulses) / ((now - flowSentMs) / 1000.0f) / pumpRule.qfactor;
}
void flowPacketSent() {
  flowSentPulses = flowPulses;
  flowSentMs = millis();
}

// GloriaData from langleyData (power, radio, mode) and the pump state. Sensor readings go separately as
// SensorSampleRecord (sendSensorSamples).
GloriaData buildGloriaData() {
  GloriaData g;
  memset(&g, 0, sizeof(g));
  memcpy(g.devicename, langleyData.devicename, sizeof(g.devicename));
  memcpy(g.deviceshortname, langleyData.deviceshortname, sizeof(g.deviceshortname));
  memcpy(g.serialnumberarray, langleyData.serialnumberarray, sizeof(g.serialnumberarray));
  // secondsTime: real epoch time, as LangleyData (the receivers compare it with their clock). The TOTP is at the
  // code time, a different clock (getTimeForCodeGeneration): 2026-11-26 the first GloriaData used the code time
  // here and arrived an hour ahead.
  g.secondsTime = timeManager.getCurrentTimeInSeconds(currentTimerRecord);
  g.totpcode = secretManager.generateCodeAt(codeTimeNow());
  g.batteryVoltage = langleyData.batteryVoltage;
  g.batteryCurrentMa = langleyData.batteryCurrentMa;
  g.solarVoltage = langleyData.solarVoltage;
  g.solarCurrentMa = langleyData.solarCurrentMa;
  g.estimatedRuntime = langleyData.estimatedRuntime;
  g.overnightMah = langleyData.overnightMah;
  g.temperature = langleyData.temperature;
  g.batteryTemperature = langleyData.batteryTemperature;
  g.rtcBatVolt = langleyData.rtcBatVolt;
  g.batteryChemistry = langleyData.batteryChemistry;
  g.operatingStatus = langleyData.operatingStatus;
  g.sleepTime = langleyData.sleepTime;
  g.wifiStatus = langleyData.wifiStatus;
  g.opMode = langleyData.opMode;
  g.relayStatus = relay.on ? 1 : 0;
  g.pumpOn = pumpRelayOn ? 1 : 0;
  g.autoMode = autoMode() ? 1 : 0;
  g.pumpFault = pumpDryRunFault ? 1 : 0;
  g.emergencyOpen = mainSwitchOff() ? 1 : 0;  // 0 when SW1 cannot be read, as the pump control assumes
  g.pumpReason = (uint8_t)pumpReason;
  g.flowRateLpm = flowRatePacketLpm();
  g.flowTotalLitres = flowTotalLitres;
  g.sensorCount = rs485Bus.deviceCount();
  static ModbusSensorDevice devs[MSB_MAX_DEVICES];
  uint8_t n = rs485Bus.snapshot(devs);
  for (uint8_t i = 0; i < n; i++) if (devs[i].status == MSB_STATUS_MISSING) g.sensorsMissing++;
  g.latitude = langleyData.latitude;
  g.longitude = langleyData.longitude;
  g.altitude = langleyData.altitude;
  g.batteryHot = batteryHot ? 1 : 0;
  g.batteryAlarmC = batteryAlarmC;
  g.chargeStage = (uint8_t)chargeStage;  // 2026-12-10: so the Teleonome can show bulk / absorption / float
  g.notFitted = (pumpFitted ? 0 : 1) | (flowFitted ? 0 : 2);  // Annabelle then leaves them off this unit's card
  return g;
}

// sleepSeconds > 0 marks the pre-sleep packet: Annabelle then holds weather replies and device
// commands for the moment this unit listens after its VitalSigns (see listenForReplies()).
uint8_t sendLangleyData(long sleepSeconds = 0) {
  if (!loraActive) return LORA_INIT_FAILED;
  statusLeds[1] = CRGB::White;  // sending (blue on LED 1 means relay mode)
  ledsShow();

  readSensorData();          // freshest possible reading right before it goes over the air
  langleyData.sleepTime = sleepSeconds;
  langleyData.wifiStatus = wifiStatusCode();
  langleyData.opMode = weatherIsFresh() ? 0x02 : 0x00;  // bit 1, same as Daffodil's opMode

  // GloriaData since 2026-11-26: Annabelle showed Gloria as a Langley while it sent LangleyData.
  // langleyData stays the in-memory state the web page and serial use; this copies it out.
  GloriaData dataToSend = buildGloriaData();
  dataToSend.checksum = 0;
  dataToSend.checksum = calculateChecksum(dataToSend);

  if (debug) {
    Serial.print("Sending LoRa update, battV=");
    Serial.print(dataToSend.batteryVoltage);
    Serial.print(" checksum=0x");
    Serial.println(dataToSend.checksum, HEX);
  }

  LoRa_txMode();

  uint8_t result = LORA_OK;
  int retries = 0;
  bool keepGoing = true;
  while (keepGoing) {
    LoRaError cadResult = performCAD();

    if (cadResult == LORA_OK) {
      LoRa.beginPacket();
      LoRa.write((uint8_t *)&dataToSend, sizeof(dataToSend));
      vitalSigns.beginTx(foundBatteryMonitor ? langleyTxSample : nullptr,
                         foundSolarMonitor ? (int16_t)(solarMonitor.getShuntVoltage_mV() / VALENTINO_SHUNT_OHMS) : -1);
      bool txOk = LoRa.endPacket(false);
      vitalSigns.endTx(txOk);
      result = txOk ? LORA_OK : LORA_TX_FAILED;
      keepGoing = false;
    } else if (cadResult == LORA_CHANNEL_BUSY) {
      int backoff = random(MIN_BACKOFF * (1 << retries), MAX_BACKOFF * (1 << retries));
      if (debug) Serial.println("Busy, waiting " + String(backoff) + "ms");
      delay(backoff);
      retries++;
      keepGoing = (retries < MAX_RETRIES);
      if (!keepGoing) result = LORA_MAX_RETRIES_REACHED;
    } else {
      result = cadResult;
      keepGoing = false;
    }
  }

  if (result != LORA_OK) errorManager.setLoRaError((LoRaError)result, avgRssi);
  else flowPacketSent();  // the next packet averages the flow from here

  LoRa_rxMode();
  statusLeds[1] = relay.on ? CRGB::Blue : CRGB::Green;
  ledsShow();

  return result;
}

// BQ24650 STAT pins are open-drain LEDs fed from the charger's VREF: about 0 V = no input power,
// about 2.5 V = asserted (LED lit), about 3.3 V = released
ChargerState decodeCharger(float stat1, float stat2) {
  auto level = [](float v) { return v < STAT_UNPOWERED_MAX_VOLTS ? 0 : (v < STAT_ASSERTED_MAX_VOLTS ? 1 : 2); };
  int s1 = level(stat1), s2 = level(stat2);
  if (s1 == 0 && s2 == 0) return CHARGER_NO_INPUT;
  if (s1 == 1 && s2 == 2) return CHARGER_CHARGING;
  if (s1 == 2 && s2 == 1) return CHARGER_COMPLETE;
  if (s1 == 2 && s2 == 2) return CHARGER_SUSPENDED;
  return CHARGER_INVALID;
}

void updateChargeStage() {
  if (chargerState == CHARGER_COMPLETE) {  // LiFePO4 only: termination on, STAT2 lit
    chargeStage = STAGE_COMPLETE;
    return;
  }
  if (chargerState != CHARGER_CHARGING) {
    chargeStage = STAGE_NONE;
    lowCurrentSinceMs = 0;
    return;
  }
  if (langleyData.batteryVoltage < chargeRegulationVolts() - CHARGE_CV_MARGIN_VOLTS) {
    chargeStage = STAGE_BULK;  // constant current: as much as J7 (or the panel) allows
    lowCurrentSinceMs = 0;
    return;
  }
  float floatMa = FLOAT_CURRENT_FRACTION * BATTERY_CAPACITY_MAH;
  bool lowCurrent = langleyData.batteryCurrentMa < floatMa;
  if (lowCurrent && lowCurrentSinceMs == 0) lowCurrentSinceMs = millis();
  // Leave float only when the current clearly rises again (a load or a cloud passing), so a little
  // noise around the threshold does not make it flicker
  if (!lowCurrent && (chargeStage != STAGE_FLOAT || langleyData.batteryCurrentMa > 2 * floatMa)) lowCurrentSinceMs = 0;
  bool settled = lowCurrentSinceMs != 0 && millis() - lowCurrentSinceMs >= FLOAT_SETTLE_MS;
  // LiFePO4 has no float: it stays in constant voltage until the charger terminates
  if (settled && langleyData.batteryChemistry == CHEM_LEAD_ACID) chargeStage = STAGE_FLOAT;
  else if (chargeStage != STAGE_FLOAT || lowCurrentSinceMs == 0) chargeStage = STAGE_ABSORPTION;
}

// Fills the web Power panel (the bolt under the cog), same shape as Daffodil.ino's fillPowerData().
// Runs on the web server task, so it only copies values loop() has already read.
void fillPowerData(JsonDocument &json) {
  unsigned long nowMs = millis();
  json["capacityMah"] = BATTERY_CAPACITY_MAH;
  json["uptimeSec"] = nowMs / 1000;
  json["chemistry"] = langleyData.batteryChemistry;
  JsonObject live = json["live"].to<JsonObject>();
  live["batteryV"] = langleyData.batteryVoltage;
  live["batteryMa"] = langleyData.batteryCurrentMa;  // positive = charging
  live["panelV"] = langleyData.solarVoltage;
  live["panelMa"] = langleyData.solarCurrentMa;
  live["socPercent"] = batteryPowerManager ? batteryPowerManager->stateOfCharge(langleyData.batteryVoltage) : -1;
  live["operatingStatus"] = langleyData.operatingStatus;
  long weatherAge = haveWeatherForecast ? langleyData.secondsTime - lastWeatherForecastSeconds : -1;
  live["weatherAgeSec"] = (weatherAge < 0 || weatherAge >= 9999) ? 9999 : weatherAge;  // 9999 = never received, as Daffodil
  long now = codeTimeNow();
  live["wifiOnDemandSec"] = (wifiOnDemandUntil != 0 && now < (long)wifiOnDemandUntil) ? (long)wifiOnDemandUntil - now : 0;
  live["chargerState"] = (int)chargerState;
  live["chargeStage"] = (int)chargeStage;
  live["chargeVolts"] = chargeRegulationVolts();
  live["chargeVoltsSet"] = chargeVoltsSet;  // 0 = by chemistry
  live["stat1V"] = stat1Volts;
  live["stat2V"] = stat2Volts;
  if (batteryThermistorPresent) live["batteryTempC"] = batteryThermistorC;
  live["boardTempC"] = langleyData.temperature;
  live["rtcBatV"] = langleyData.rtcBatVolt;
  live["pumpRelay"] = pumpRelayOn;
  live["emergencyClosed"] = emergencyClosed;
  live["configRaw"] = configLadderRaw;
  live["usingSolarPower"] = usingSolarPower;  // config DIP switch 5
  live["function"] = gloriaFunction;

  VitalSignsRecord r;
  bool have;
  unsigned long builtMs;
  portENTER_CRITICAL(&lastVitalSignsMux);
  have = haveLastVitalSigns;
  r = lastVitalSigns;
  builtMs = lastVitalSignsBuiltMs;
  portEXIT_CRITICAL(&lastVitalSignsMux);
  if (!have) return;  // none built since this boot yet
  JsonObject v = json["vital"].to<JsonObject>();
  uint32_t nowSec = langleyData.secondsTime;
  v["ageSec"] = (nowMs - builtMs) / 1000;
  v["firmwareBuild"] = r.firmwareBuild;
  v["resetCount"] = r.resetCount;
  v["lastResetReason"] = r.lastResetReason;
  v["lastResetAgoSec"] = (r.lastResetTime && nowSec > r.lastResetTime) ? nowSec - r.lastResetTime : 0;
  v["wakeCount"] = r.wakeCount;
  v["earlyWakeCount"] = r.earlyWakeCount;
  v["commaWakeCount"] = r.commaWakeCount;
  v["awakeSec"] = r.awakeSecondsTotal;
  v["sleptSec"] = r.sleptSecondsTotal;
  v["wakeV"] = r.wakeVoltage_mV / 1000.0;
  v["minV"] = r.minVoltageSinceReport_mV / 1000.0;
  v["txMs"] = r.txDurationMs;
  v["txPeakMa"] = r.txBatteryPeak_mA;
  v["txMinV"] = r.txMinVoltage_mV / 1000.0;
  v["loraTxFails"] = r.loraTxFailCount;
  v["seq"] = r.seq;
  v["chargeInMah"] = r.chargeIn_cmAh / 100.0;
  v["dischargeOutMah"] = r.dischargeOut_cmAh / 100.0;
  v["panelInWh"] = r.panelIn_dmWh / 10000.0;
}

// MCP9808 board temperature (Valentino Build 3), read directly over I2C
bool readMcp9808Register(uint8_t reg, uint16_t &value) {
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

// Reads the battery-chemistry jumper JP3 (GPIO39) and maps it to a BatteryChemistry. Valentino
// Build 3: R16 pulls the pin up to 3V3 and JP3 shorts it to GND. The same net drives the BQ24650
// TERM_EN pin, so the jumper sets the charger's behaviour as well:
//   JP3 open   -> HIGH -> LiFePO4   (charge termination on)
//   JP3 fitted -> LOW  -> lead-acid (termination off, float)
// This is the OPPOSITE of Build 1, where LOW meant LiFePO4. GPIO39 is input-only, so firmware can
// read the jumper but not change the charger mode.
BatteryChemistry detectBatteryChemistry() {
  BatteryChemistry chemistry = (digitalRead(CHEMISTRY_PIN) == LOW) ? CHEM_LEAD_ACID : CHEM_LIFEPO4;
  if (debug) Serial.println(chemistry == CHEM_LIFEPO4 ? "Chemistry-ID: LiFePO4" : "Chemistry-ID: lead-acid");
  return chemistry;
}

// Matches the Adafruit INA219 getBusVoltage_V() calculation exactly (register 0x02, uint16_t,
// bits 15:3, 4 mV per LSB) without needing the full library begin()/calibration - used for the
// quick pre-boot COMMA recheck in setup(), same approach as Daffodil.ino's quickReadBusVoltage().
float quickReadBusVoltage() {
  Wire.beginTransmission(INA219_BATTERY_ADDR);
  Wire.write(0x02);  // INA219 bus voltage register
  if (Wire.endTransmission() != 0) return -1;
  Wire.requestFrom(INA219_BATTERY_ADDR, 2);
  if (Wire.available() < 2) return -1;
  uint16_t raw = ((uint16_t)Wire.read() << 8) | (uint8_t)Wire.read();
  return (int16_t)((raw >> 3) * 4) * 0.001f;
}

// ============================================================
// Setup
// ============================================================
// "Sensor found" bits for VitalSignsRecord.i2cDeviceMask. Bits 0, 1 and 4 are Valentino's and mean
// the same as on Langley. Bits 2 and 3 were Langley's energizer INA219 and fence ADC; on Gloria they
// are U1 and U2 (Annabelle still labels them the Langley way). Bit 5 = OLED.
uint8_t buildI2CStatusMask() {
  uint8_t mask = 0;
  if (foundSolarMonitor)      mask |= 0x01;
  if (foundBatteryMonitor)    mask |= 0x02;
  if (foundShieldConfigADC)   mask |= 0x04;
  if (foundShieldSensorADC)   mask |= 0x08;
  if (foundBoardTempSensor)   mask |= 0x10;
  if (foundOled)              mask |= 0x20;
  if (foundConfigExpander)    mask |= 0x40;  // rev 2 config DIP / SW1 expander
  return mask;
}

// One packet with CAD + back-off, like sendVitalSigns(). Leaves the radio listening.
uint8_t loraSendPacket(const uint8_t *bytes, size_t len) {
  if (!loraActive) return LORA_INIT_FAILED;
  LoRa_txMode();
  uint8_t result = LORA_OK;
  int retries = 0;
  bool keepGoing = true;
  while (keepGoing) {
    LoRaError cadResult = performCAD();
    if (cadResult == LORA_OK) {
      LoRa.beginPacket();
      LoRa.write(bytes, len);
      result = LoRa.endPacket(false) ? LORA_OK : LORA_TX_FAILED;
      keepGoing = false;
    } else if (cadResult == LORA_CHANNEL_BUSY) {
      delay(random(MIN_BACKOFF * (1 << retries), MAX_BACKOFF * (1 << retries)));
      retries++;
      keepGoing = (retries < MAX_RETRIES);
      if (!keepGoing) result = LORA_MAX_RETRIES_REACHED;
    } else {
      result = cadResult;
      keepGoing = false;
    }
  }
  LoRa_rxMode();
  return result;
}

// RS485 sensor readings to Annabelle (2026-11-26): one SensorSampleRecord per identified sensor that answered
// recently, every sensorSampleMinutes (and soon after the first good reading). The rain sensor is also sent on
// its own (rainOnly, see sendRainSample): when rain starts, every RAIN_SEND_MS while it lasts, and when it is over;
// its total and today are Gloria's, not the sensor's own count (see rainUpdate). A sensor with role "Soil test" (a bench
// test of bought soil) is sent as SAMPLE_TEST, so it is never taken for the reference site.
// Converters (2027-01-01): what is on each terminal goes in the record's layout. Flow and temperature terminals are
// sent unless their main-screen card was unticked; a pressure terminal only when its card is ticked, because one with
// nothing connected reads like a sensor. With a tank depth set the water level is sent instead of kPa, and for the
// ultrasonic the level next to its distance. Same sums as tankLevel() / waterLevel() in web/index.js - keep in step.
// The sensors of a round go SENSOR_SAMPLE_GAP_MS apart (2027-01-01): a second apart, one busy moment on the channel
// lost several of TopShed's four at once.
#define SENSOR_SAMPLE_GAP_MS 5000UL
#define SENSOR_SAMPLE_FIRST_MS (60UL * 1000UL)  // first samples a minute after boot, once the sensors were read
uint32_t lastSensorSamplesMs = 0;
uint16_t sensorSampleId = 0;

// false = nothing on this converter to send
static bool converterSample(const ModbusSensorDevice &d, SensorSampleRecord &r) {
  for (uint8_t k = 0; k < SENSOR_SAMPLE_VALUES; k++) r.values[k] = NAN;
  r.layout = 0;
  for (uint8_t t = 0; t < MSB_CONVERTER_TERMINALS; t++) {
    const ModbusConverterTerminal &m = d.conv.t[t];
    CardSetting c = cardSettingOf(d.address, t + 1);
    if (m.type == MSB_CT_NONE || c.show == 0 || (m.type == MSB_CT_ANALOG && c.show != 1)) continue;
    float a = NAN, b = NAN;
    for (uint8_t k = 0; k < d.convValueCount; k++) {  // this terminal's values
      if (d.convValueRef[k] / MSB_CV_KINDS != t) continue;
      if (d.convValueRef[k] % MSB_CV_KINDS == MSB_CV_LITRES) b = d.values[k];
      else a = d.values[k];
    }
    uint8_t code = m.type == MSB_CT_FLOW ? SAMPLE_PAIR_FLOW : m.type == MSB_CT_DS18B20 ? SAMPLE_PAIR_TEMPERATURE : SAMPLE_PAIR_PRESSURE;
    if (m.type == MSB_CT_ANALOG) {
      if (m.ratio < 500 || m.ratio > 9500) a = NAN;  // unplugged or broken: no reading, not a full tank
      if (c.tank > 0) {
        code = SAMPLE_PAIR_LEVEL;
        if (!isnan(a)) {
          float cm = max(0.0f, max(0.0f, a * 10.197f) + c.offset / 10.0f);
          b = constrain(cm / (c.tank / 10.0f) * 100.0f, 0.0f, 100.0f);
          a = cm;
        }
      }
    }
    r.layout |= (uint16_t)code << (t * 4);
    r.values[t * 2] = a;
    r.values[t * 2 + 1] = b;
  }
  r.valueCount = SENSOR_SAMPLE_VALUES;
  return r.layout != 0;
}

static void ultrasonicLevel(const ModbusSensorDevice &d, SensorSampleRecord &r) {  // DYPA02_VALUES: distance mm, air temperature
  CardSetting c = cardSettingOf(d.address, 0);
  if (c.empty <= 0) return;
  r.layout = (uint16_t)SAMPLE_PAIR_LEVEL << 4;  // values 2 and 3
  r.valueCount = 4;
  if (isnan(d.values[0])) return;
  r.values[2] = max(0.0f, (c.empty - d.values[0]) / 10.0f);
  if (c.full > 0 && c.full < c.empty) r.values[3] = constrain((c.empty - d.values[0]) / (c.empty - c.full) * 100.0f, 0.0f, 100.0f);
}

// onlyAddress > 0: that sensor alone
void sendSensorSamples(bool rainOnly = false, uint8_t onlyAddress = 0) {
  if (!loraActive) return;
  uint32_t now = millis();
  static ModbusSensorDevice devs[MSB_MAX_DEVICES];
  uint8_t n = rs485Bus.snapshot(devs);
  for (uint8_t i = 0; i < n; i++) {
    const ModbusSensorDevice &d = devs[i];
    if (onlyAddress && d.address != onlyAddress) continue;
    if (d.driver < 0 || d.status != MSB_STATUS_OK || d.lastOkMs == 0 || now - d.lastOkMs > 60000UL) continue;
    const ModbusSensorDriver &drv = MODBUS_SENSOR_DRIVERS[d.driver];
    bool isRain = strcmp(drv.id, "irrain") == 0;
    if (rainOnly && !isRain) continue;
    SensorSampleRecord r;
    memset(&r, 0, sizeof(r));
    r.recordType = SENSOR_SAMPLE_TYPE;
    r.version = SENSOR_SAMPLE_VERSION;
    memcpy(r.devicename, langleyData.devicename, sizeof(r.devicename));
    memcpy(r.serialnumberarray, langleyData.serialnumberarray, sizeof(r.serialnumberarray));
    // when it was read, real epoch time (as GloriaData.secondsTime); the TOTP at the code time
    long age = (long)((now - d.lastOkMs) / 1000);
    r.secondsTime = timeManager.getCurrentTimeInSeconds(currentTimerRecord) - age;
    r.totpcode = secretManager.generateCodeAt(codeTimeNow());
    r.kind = d.role == MSB_ROLE_SOIL_TEST ? SAMPLE_TEST : SAMPLE_MONITOR;
    r.role = d.role;
    strncpy(r.driver, drv.id, sizeof(r.driver) - 1);
    r.sensorAddress = d.address;
    r.valueCount = min((int)modbusValueCount(d), SENSOR_SAMPLE_VALUES);
    for (uint8_t k = 0; k < SENSOR_SAMPLE_VALUES; k++) r.values[k] = k < r.valueCount ? d.values[k] : NAN;
    if (modbusIsConverter(d)) {
      if (!converterSample(d, r)) continue;
    } else if (strcmp(drv.id, "dypa02") == 0) {
      ultrasonicLevel(d, r);
    }
    r.sampleId = ++sensorSampleId;
    if (isRain) {  // IRRAIN_VALUES: rain, today, rate, rain10, rain60, wet
      r.values[0] = rain.total / 10.0f;
      r.values[1] = rain.today / 10.0f;
      r.values[2] = rainRate();
      r.values[3] = rainLastMinutes(10) / 10.0f;
      r.values[4] = rainLastMinutes(60) / 10.0f;
      r.values[5] = rainingNow() ? 1 : 0;
    }
    r.latitude = langleyData.latitude;
    r.longitude = langleyData.longitude;
    r.altitude = langleyData.altitude;
    r.hdop = 0;  // the configured site, not a GPS fix
    r.checksum = 0;
    r.checksum = calculateChecksum(r);
    delay(VITAL_SIGNS_GAP_MS);  // Annabelle has one LoRa FIFO: space the packets out
    uint8_t res = loraSendPacket((const uint8_t *)&r, sizeof(r));
    if (debug) Serial.printf("Sensor sample #%u %s#%u (%s) sent: %s\n", r.sampleId, drv.id, d.address,
                             modbusSensorRoleName(d.role), res == LORA_OK ? "ok" : "failed");
  }
}

// Every second from loop(): starts a round every sensorSampleMinutes and sends its sensors one at a time. Gloria is
// awake in every mode but COMMA, so the setting holds at night and under cloud too; only a low battery (SLEEP) keeps
// to 10 minutes or slower.
void serviceSensorSamples(bool lowBattery) {
  static uint8_t queue[MSB_MAX_DEVICES];
  static uint8_t queued = 0, next = 0;
  static uint32_t sentMs = 0, gapMs = 0;
  uint32_t now = millis();
  if (next >= queued) {
    uint32_t minutes = sensorSampleMinutes;
    if (lowBattery && minutes < 10) minutes = 10;
    if (lastSensorSamplesMs == 0 ? now <= SENSOR_SAMPLE_FIRST_MS : now - lastSensorSamplesMs < minutes * 60000UL) return;
    lastSensorSamplesMs = now ? now : 1;
    static ModbusSensorDevice devs[MSB_MAX_DEVICES];
    queued = rs485Bus.snapshot(devs);
    next = 0;
    for (uint8_t i = 0; i < queued; i++) queue[i] = devs[i].address;
  } else if (now - sentMs < gapMs) {
    return;
  }
  if (next >= queued) return;  // no sensors
  sendSensorSamples(false, queue[next++]);
  sentMs = millis();
  gapMs = SENSOR_SAMPLE_GAP_MS + random(0, 3000);
}

// Every second from loop(): a rain sample when rain starts, every RAIN_SEND_MS while it lasts, and when it is over
void sendRainSample() {
  static bool was = false;
  static uint32_t sentMs = 0;
  bool now = rainingNow();
  if (now == was && !(now && millis() - sentMs >= RAIN_SEND_MS)) return;
  was = now;
  sentMs = millis();
  sendSensorSamples(true);
}

// Sends the VitalSignsRecord VITAL_SIGNS_GAP_MS after the data packet (Annabelle has one LoRa
// FIFO). Same CAD + backoff as sendLangleyData(), without the TX summary hooks - each record
// reports the DATA packet's transmit.
void sendVitalSigns() {
  if (!loraActive) return;
  VitalSignsRecord record = vitalSigns.buildRecord(langleyData.serialnumberarray, FIRMWARE_BUILD, buildI2CStatusMask());
  portENTER_CRITICAL(&lastVitalSignsMux);
  lastVitalSigns = record;
  haveLastVitalSigns = true;
  lastVitalSignsBuiltMs = millis();
  portEXIT_CRITICAL(&lastVitalSignsMux);
  record.totpcode = secretManager.generateCode();
  record.checksum = 0;
  record.checksum = calculateChecksum(record);
  delay(VITAL_SIGNS_GAP_MS);
  LoRa_txMode();
  uint8_t result = LORA_OK;
  int retries = 0;
  bool keepGoing = true;
  while (keepGoing) {
    LoRaError cadResult = performCAD();
    if (cadResult == LORA_OK) {
      LoRa.beginPacket();
      LoRa.write((uint8_t *)&record, sizeof(record));
      result = LoRa.endPacket(false) ? LORA_OK : LORA_TX_FAILED;
      keepGoing = false;
    } else if (cadResult == LORA_CHANNEL_BUSY) {
      delay(random(MIN_BACKOFF * (1 << retries), MAX_BACKOFF * (1 << retries)));
      retries++;
      keepGoing = (retries < MAX_RETRIES);
      if (!keepGoing) result = LORA_MAX_RETRIES_REACHED;
    } else {
      result = cadResult;
      keepGoing = false;
    }
  }
  LoRa_rxMode();
  if (result == LORA_OK) vitalSigns.markSent();
  lastVitalSignsMs = millis();
}

void setup() {
  vitalSigns.captureBoot();  // reset reason + wake cause only, no I/O
  Serial.begin(115200);
  delay(100);

  // Pump relay off and the shield rail off before anything else. A deep sleep holds both pins
  // (gpio_deep_sleep_hold_en), so release the holds first or digitalWrite has no effect.
  gpio_hold_dis((gpio_num_t)PUMP_RELAY_PIN);
  gpio_hold_dis((gpio_num_t)SHIELD_POWER_PIN);
  pinMode(PUMP_RELAY_PIN, OUTPUT);
  setPumpRelay(false);
  pinMode(SHIELD_POWER_PIN, OUTPUT);
  digitalWrite(SHIELD_POWER_PIN, SHIELD_POWER_OFF);

  if (debug) Serial.printf("Gloria v%d starting... (built %s %s)\n", FIRMWARE_VERSION, __DATE__, __TIME__);
  if (debug) {
    Serial.printf("GloriaData size=%u  SensorSampleRecord size=%u\n", (unsigned)sizeof(GloriaData), (unsigned)sizeof(SensorSampleRecord));
  }

  pinMode(WATCHDOG_DONE, OUTPUT);
  digitalWrite(WATCHDOG_DONE, LOW);
  // The TPL5010 only sends WAKE if it got a DONE during the interval, otherwise it pulses RSTn -
  // pet once here so a slow boot cannot run into the first interval (found on Build 3, 2026-10-21)
  digitalWrite(WATCHDOG_DONE, HIGH);
  delayMicroseconds(100);
  digitalWrite(WATCHDOG_DONE, LOW);
  pinMode(WATCHDOG_WAKE, INPUT);

  pinMode(START_PIN, INPUT);  // pull-ups are on the shield (R11, R3)
  pinMode(MODE_PIN, INPUT);
  pinMode(SENSOR_J3P2_PIN, INPUT);
  pinMode(SENSOR_J3P1_PIN, INPUT);
  pinMode(SENSOR_J6P2_PIN, INPUT);
  pinMode(SENSOR_J6P1_PIN, INPUT);
  pinMode(CHEMISTRY_PIN, INPUT);  // JP3 - see detectBatteryChemistry()

  // ---- Device identity / config ----
  secretManager.getDeviceSensorConfig(langleyData.devicename, langleyData.deviceshortname, sensor1name, sensor2name,
                                      timezone, latitude, longitude, altitude, minimumEfficiencyForLed, minimumEfficiencyForWifi);
  // getDeviceSensorConfig() leaves timezone as the Preferences default "NoData" unless it was
  // ever explicitly set (SetDeviceSensorConfig, or now SetTimezone) - TimeUtils::parseTimezone
  // never got called at all here previously, so baseOffset stayed at its static default of 0
  // and every epoch computed from the RTC treated local wall-clock time as if it were UTC
  // (same bug found and fixed in Daffodil.ino). Fall back to a sane default only if nothing
  // valid has actually been configured, so a real SetTimezone selection persists across reboots.
  if(timezone=="" || timezone=="NoData"){
    timezone = "AEST-10AEDT,M10.1.0,M4.1.0/3";
  }
  TimeUtils::parseTimezone(timezone);
  langleyData.latitude = (float)latitude;
  langleyData.longitude = (float)longitude;
  langleyData.altitude = (float)altitude;
  // Fence topology mapping - see conversation 2026-07-26. Own NVS namespace, set via SetParent#.
  secretManager.getTopologyConfig(langleyData.parentShortname, langleyData.branchLabel);
  if (debug) {
    Serial.print("devicename=");
    Serial.println(langleyData.devicename);
  }

  // ---- Solar / battery power management ----
  // Constructed before Wire/RTC below - neither SolarInfo's nor BatteryPowerManager's constructor
  // touches I2C, so this can happen early enough for the pre-boot COMMA recheck (right after
  // resetI2CDevices() below) to use batteryPowerManager->commaVoltage() without needing the rest
  // of setup() (RTC, INA219 begin(), LoRa) to run first.
  solarInfo = new SolarInfo(Serial, latitude, longitude, altitude);
  BatteryChemistry chemistry = detectBatteryChemistry();
  langleyData.batteryChemistry = (uint8_t)chemistry;  // sent over LoRa - see LangleyData.h
  batteryPowerManager = new BatteryPowerManager(chemistry, BATTERY_CAPACITY_MAH, *solarInfo);

  Wire.end();
  delay(10);  // Give the bus a moment to settle
  Wire.begin();
  Wire.setClock(I2C_CLOCK_HZ);
  resetI2CDevices();

  // ---- Pre-boot COMMA recheck ----
  // Mirrors Daffodil.ino's rtc_comma_mode handling: if we went to sleep critically low, do a
  // cheap direct-register voltage read before paying for a full boot (RTC/INA219/LoRa init).
  // Still critical -> pet the watchdog and go straight back to sleep; recovered -> clear the
  // flag and fall through to a normal boot. Self-healing, not a permanent latch.
  if (rtc_comma_mode) {
    float _qv = quickReadBusVoltage();
    if (_qv < 0 || _qv < batteryPowerManager->commaVoltage()) {
      if (debug) { Serial.printf("COMMA: %.2fV - returning to sleep.\n", _qv); Serial.flush(); }
      vitalSigns.recordBoot(0);  // RTC not started yet on this path
      vitalSigns.recordCommaWake(_qv, 0, 600);
      digitalWrite(WATCHDOG_DONE, HIGH);
      delayMicroseconds(100);
      digitalWrite(WATCHDOG_DONE, LOW);
      gpio_deep_sleep_hold_en();
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
      esp_sleep_enable_timer_wakeup(600ULL * 1000000ULL);  // recheck in 10 min
      esp_deep_sleep_start();
    }
    if (debug) { Serial.printf("COMMA exiting: voltage recovered to %.2fV\n", _qv); Serial.flush(); }
    rtc_comma_mode = false;
  }

  // ---- RTC ----
  pinMode(RTC_CLK_OUT, INPUT_PULLUP);  // set up interrupt pin
  digitalWrite(RTC_CLK_OUT, HIGH);     // turn on pullup resistors
  // attach interrupt to set_tick_tock callback on rising edge of INT0
  attachInterrupt(digitalPinToInterrupt(RTC_CLK_OUT), clockTick, RISING);

  timeManager.start();
  timeManager.PCF8563osc1Hz();
  currentTimerRecord = timeManager.now();
  vitalSigns.recordBoot(timeManager.getCurrentTimeInSeconds(currentTimerRecord));
  vitalSigns.recordWakeVoltage(quickReadBusVoltage());  // before LoRa/WiFi add any load
  hourlySolarPowerData = solarInfo->calculateActualPower(currentTimerRecord);

  // ---- Gloria shield ADCs U1 / U2 ----
  // V50_SW on first: with it off U1 and U2 do not answer (seen at every boot until 2026-11-27, when this check ran
  // before the "Shield rail" step below). The rail is switched on again there; setShieldPower is idempotent.
  // After a power-up or a reset (not a deep-sleep wake) the rail is held off 1 s first, I2C lines low, so a reset
  // also clears a frozen OLED (see shieldRailOffWithI2cLow). Adds 1 s to those boots only.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_UNDEFINED) shieldRailOffWithI2cLow(OLED_POWER_OFF_MS);
  setShieldPower(true);
  delay(100);

  // ---- Current/power monitors ----
  // After V50_SW, like U1 / U2: 2026-11-30 both INA219s were NOT FOUND at boot (rail still off), yet I2CScan found
  // them at 0x40 / 0x41 minutes later. Retried once a minute in loop() if missed.
  inaMonitorsBegin(debug);

  foundConfigExpander = configExpanderBegin();
  shieldAdcsBegin(debug);
  if (debug) Serial.printf("Config expander 0x%02X %s\n", CONFIG_EXPANDER_ADDR, foundConfigExpander ? "OK" : "not fitted (rev 1 ladder)");
  decodeConfigSwitch();  // function (switches 1-4) and usingSolarPower (switch 5)

  // ---- Valentino ADS1115 (RTC coin cell; also thermistor and charger STAT on AIN0/2/3) ----
  foundValentinoADC = valentinoADC.begin();
  valentinoADC.setGain(VALENTINO_ADS_GAIN_4V096);
  if (debug) Serial.println(foundValentinoADC ? "Valentino ADS1115 OK" : "Valentino ADS1115 NOT FOUND");

  // ---- Onboard temperature ----
  foundBoardTempSensor = mcp9808Present();
  if (debug) Serial.println(foundBoardTempSensor ? "MCP9808 OK" : "MCP9808 NOT FOUND");
  // Unique per-device ID. Build 1 used the DS18B20's ROM address; Build 3 has no DS18B20, so it
  // is the ESP32's factory MAC (6 bytes, the last two stay 0). Without this,
  // langleyData.serialnumberarray stays all-zero and the telepathon's "Serial Number" is blank.
  // A unit moved to a Build 3 board therefore reports a new serial number.
  DeviceSerial::fill(langleyData.serialnumberarray);  // the efuse MAC (2026-10-30)

  // ---- Pump rule and flow meter ----
  pumpRuleLoad();
  flowTotalLoad();
  rainLoad();
  batteryAlarmLoad();
  chargeVoltsLoad();
  oledScreenSecondsLoad();
  sensorSampleMinutesLoad();
  wifiAtNightLoad();
  mainCardsLoad();  // pumpFitted / flowFitted
  if (debug) Serial.println("Pump rule: " + pumpRuleToJson(pumpRule));
  // Only one function so far (0000x); an unassigned position still runs it, so the no-flow protection keeps its meter
  flowPinLoad();
  attachInterrupt(digitalPinToInterrupt(flowPin), flowPulseISR, FALLING);
  if (debug) Serial.printf("Flow meter on GPIO%u%s\n", flowPin, rs485Enabled() ? "" : " - RS485 sensors off (GPIO32 is their TX)");
  // RS485 sensors on GPIO33/32/18. A deep-sleep wake reads the remembered sensors and scans later.
  rs485Bus.debug = debug;
  if (rs485Enabled()) rs485Bus.begin(esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_UNDEFINED);
  pollGloriaInputs();  // so autoMode() reads the switch from the start
  delay(SWITCH_DEBOUNCE_MS + 5);
  pollGloriaInputs();

  // ---- Shield rail, OLED and status LEDs ----
  setShieldPower(true);
  delay(250);  // let V50_SW and the OLED module's own supply settle (was 100 ms; see oledReinitOnce())
  foundOled = oledBegin();
  if (debug) Serial.println(foundOled ? "OLED OK" : "OLED NOT FOUND");
  FastLED.addLeds<WS2812, LED_DATA_PIN, GRB>(statusLeds, NUM_STATUS_LEDS);
  FastLED.setBrightness(LED_BRIGHTNESS_MAX);
  FastLED.clear();
  ledsShow();
  showSplash();

  // ---- LoRa ----
  SPI.begin(SCK, MISO, MOSI);
  pinMode(LoRa_SS, OUTPUT);
  pinMode(LORA_RESET, OUTPUT);
  pinMode(LORA_DIO0, INPUT);
  digitalWrite(LoRa_SS, HIGH);
  LoRa.setPins(LoRa_SS, LORA_RESET, LORA_DIO0);
  if (!LoRa.begin(433E6)) {
    if (debug) Serial.println("Starting LoRa failed!");
    errorManager.setLoRaError(LORA_INIT_FAILED);
  } else {
    loraActive = true;
    LoRa.setSPIFrequency(1000000);
    LoRa.setTxPower(5);
    LoRa.setSpreadingFactor(9);
    LoRa.setSignalBandwidth(125E3);
    LoRa.enableCrc();
    attachInterrupt(digitalPinToInterrupt(LORA_DIO0), onLoraDio0, RISING);  // see onLoraDio0()
    if (debug) Serial.println("LoRa OK");
    // relay: stamps the shortname (e.g. "LWES"), else the first 8 characters of the device name
    relay.begin(langleyData.deviceshortname[0] ? langleyData.deviceshortname : langleyData.devicename, relaySend, relayBusy);
    relayLoadSettings();
    LoRa_rxMode();  // idle in receive mode between sends
  }

  displayTimer.start();
  sendTimer.start();

  // Show initial hardware state without waiting for the first RTC tick
  updateOperatingMode();
  updateDisplays();
  updateStatusLed();

  if (debug) Serial.println("setup complete");
}

// How long a duty-cycling unit sleeps between wakes - also how often one awake only for the relay
// sends its own packet (2026-11-11), so the relay doesn't make Langley talk more than it would asleep.
long dutyCycleSeconds() {
  if (batteryPowerManager == nullptr) return 1800L;
  long seconds = (long)batteryPowerManager->calculateSleepSeconds(currentTimerRecord, hourlySolarPowerData);
  // TEMPORARY - overnight battery-sizing calibration run (see conversation 2026-07-14).
  // calculateSleepSeconds()'s night formula (the "450" constant) was tuned for Daffodil's
  // small battery, not Langley's 7Ah lead-acid. Overriding to a fixed 3-minute cadence for
  // one night so we get a uniform, fine-grained voltage-sag + coulomb-counted mAh dataset to
  // build a real capacity-aware budget formula from. Remove this override once that's done.
  if (hourlySolarPowerData.efficiency <= 0.3) seconds = 180L;
  return seconds;
}

void goToSleep() {
  // Only on-demand WiFi ending, or the serial goToSleep command, gets here with WiFi up - take it
  // down before the final LoRa send so it can't load the rail during TX (same as Daffodil)
  if (wifiRunning) stopWifi();
  flowTotalSave();  // deep sleep loses RAM: keep the litres counted since the last 10-minute save
  if (rainChanged) rainSave();
  readSensorData();

  bool isComma = (langleyData.operatingStatus == OPERATING_STATUS_COMMA);

  long seconds_sleep;
  if (isComma) {
    // Fixed short recheck cadence while critically low, same as Daffodil.ino's rtc_comma_mode -
    // calculateSleepSeconds()'s day/night formula isn't meant for this case.
    rtc_comma_mode = true;
    seconds_sleep = 600L;
  } else {
    seconds_sleep = dutyCycleSeconds();
  }

  // Overnight mAh accumulator (calibration run - see conversation 2026-07-14). Armed on the
  // first sleep after sunset, frozen again once daytime efficiency resumes. Each cycle adds the
  // awake part - the current measured moments ago by readSensorData() times the time awake
  // since this wake (millis(), every wake is a fresh boot) - plus the sleep part, the upcoming
  // sleep at SLEEP_CURRENT_MA. Counting the awake current (~50 mA with LoRa) over the whole
  // sleep, as before, overstated the 2026-10-21 night about tenfold (494 mAh). The awake part
  // only counts while actually discharging (batteryCurrentMa < 0 - Valentino convention,
  // positive = charging).
  if (!isComma) {
    if (hourlySolarPowerData.efficiency > 0.3) {
      overnightTrackingActive = false;
    } else {
      if (!overnightTrackingActive) {
        overnightMah = 0.0f;
        overnightTrackingActive = true;
        if (debug) Serial.println("Overnight mAh tracking armed (sunset)");
      }
      if (langleyData.batteryCurrentMa < 0) {
        float awakeHours = (millis() / 1000.0f) / 3600.0f;
        overnightMah += (-langleyData.batteryCurrentMa) * awakeHours;
      }
      overnightMah += SLEEP_CURRENT_MA * (seconds_sleep / 3600.0f);
    }
  }
  langleyData.overnightMah = overnightMah;

  uint64_t sleep_time_us = (uint64_t)seconds_sleep * 1000000ULL;
  if (debug) Serial.printf("Sleeping for %ld seconds\n", seconds_sleep);

  // Preserve CLOUDY/NO_LED/COMMA in the transmitted status (they already explain why we're
  // sleeping) - only fall back to a generic SLEEP label if goToSleep() was reached some other
  // way (e.g. the manual serial command while still in FULL_MODE).
  if (langleyData.operatingStatus != OPERATING_STATUS_COMMA &&
      langleyData.operatingStatus != OPERATING_STATUS_CLOUDY &&
      langleyData.operatingStatus != OPERATING_STATUS_NO_LED) {
    langleyData.operatingStatus = OPERATING_STATUS_SLEEP;
  }

  if (loraActive) {
    // Battery critically low - skip the heartbeat send to preserve what charge remains (matches
    // the same skip already done for the regular sendTimer path in loop()).
    if (!isComma) sendLangleyData(seconds_sleep);
    // Close this awake cycle first so the record includes it. Skipped in COMMA (running totals
    // carry over to the first pulse after recovery) - except right after a real reset.
    vitalSigns.recordSleep(timeManager.getCurrentTimeInSeconds(timeManager.now()), (uint32_t)seconds_sleep);
    if (!isComma || vitalSigns.resetReportPending()) {
      sendVitalSigns();
      listenForReplies();  // stale-forecast reply and/or a WiFi command - see listenForReplies()
      sendPendingLinkAck(true);  // a ping heard in that window: answer before sleeping
    }
    // WiFi on demand arrived in that window: wake again in 1 s and stay awake for it (loop() skips
    // sleep while wifiOnDemandAllowed()). The VitalSigns and overnight mAh just recorded already
    // counted the full planned sleep - a rare few minutes overstated, accepted (same as Daffodil).
    if (wifiOnDemandAllowed()) {
      seconds_sleep = 1;
      sleep_time_us = 1000000ULL;
    }
    LoRa.sleep();
  }

  // The WS2812 strip latches its last colour while it has power (Langley, 2026-10-21), and the OLED
  // holds its last frame: clear both, then switch V50_SW off for the sleep. The pump relay is off
  // while asleep (GPIO17 low, held by gpio_deep_sleep_hold_en below) - no pump logic yet.
  setShieldPower(false);
  setPumpRelay(false);

  // Safe-state SPI pins so LoRa stays deselected during sleep
  pinMode(MISO, INPUT_PULLDOWN);
  pinMode(MOSI, INPUT_PULLDOWN);
  pinMode(SCK, INPUT_PULLDOWN);
  pinMode(LoRa_SS, INPUT_PULLUP);

  gpio_deep_sleep_hold_en();

  if (debug) {
    Serial.println("Entering deep sleep.");
    Serial.flush();
  }

  // Pet watchdog immediately before sleeping to get a fresh window on wakeup
  digitalWrite(WATCHDOG_DONE, HIGH);
  delayMicroseconds(100);
  digitalWrite(WATCHDOG_DONE, LOW);

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_timer_wakeup(sleep_time_us);
  esp_deep_sleep_start();
}

// ============================================================
// Main loop
// ============================================================
void loop() {
  if (loraDio0Fired) {
    loraDio0Fired = false;
    // Copy it out and listen again immediately - see loraRxBuf. A packet still waiting to be
    // processed is replaced by the newer one.
    int n = loraCopyPacket();
    if (n == sizeof(DeviceCommandRecord)) {
      // A command or Paula's ping: handled now, not on the 1 s tick (2026-11-03). loraRxBuf holds one
      // packet, and Annabelle answers a ping 150 ms after it - that answer replaced the ping before the
      // tick ran, so Langley_W never answered a ping. Handling one is only a code check.
      processLoraPacket(n);
    } else if (n > 0) {
      loraPacketSize = n;
      loraReceived = true;
    }
  }
  sendPendingLinkAck(false);  // Paula's ping, answered in this unit's slot (handlePing)
  relay.service(loraDio0Fired);  // packets waiting to be relayed whose time has come
  relayApplyWebRequest();        // the web page's Relay switch

  pollGloriaInputs();  // START and AUTO/MANUAL, debounced
  if (rs485Enabled()) rs485Bus.poll();  // RS485 sensors, non-blocking (off when the flow meter has GPIO32)
  if (flowPinRestartPending) {
    flowTotalSave();
    if (rainChanged) rainSave();
    Serial.printf("Flow meter moved to GPIO%u: restarting\n", flowPin == RS485_TX_PIN ? SENSOR_J6P1_PIN : RS485_TX_PIN);
    delay(1500);  // the web page gets its answer first
    ESP.restart();
  }

  // Valentino PCB has no pull-up on RTC_CLK_OUT (GPIO34 is input-only, internal pull-up
  // silently ignored). Fall back to millis() so the 1Hz cadence works regardless.
  static unsigned long lastTickMs = 0;
  unsigned long nowMs = millis();
  blinkPumpFaultLed();  // LED 8 flashes at 500 ms, faster than the per-second block below

  if (clockTicked || (nowMs - lastTickMs >= 1000)) {
    lastTickMs = nowMs;

    portENTER_CRITICAL(&mux);
    clockTicked = false;
    portEXIT_CRITICAL(&mux);

    currentTimerRecord = timeManager.now();  // single per-second RTC read, reused by everything below

    if (loraReceived) {
      loraReceived = false;
      processLoraPacket(loraPacketSize);  // from loraRxBuf - the radio has been listening since it was copied out
    }

    updateFlow();
    // U1 / U2 missed at boot: look again once a minute while the shield rail is on (shieldAdcsBegin)
    static uint32_t shieldAdcRetryMs = 0;
    if ((!foundShieldConfigADC || !foundShieldSensorADC) && shieldPowered && nowMs - shieldAdcRetryMs >= 60000UL) {
      shieldAdcRetryMs = nowMs;
      shieldAdcsBegin(debug);
    }
    // INA219s missed at boot: same once-a-minute retry. Until they answer, solar and battery read 0
    static uint32_t inaRetryMs = 0;
    if ((!foundSolarMonitor || !foundBatteryMonitor) && shieldPowered && nowMs - inaRetryMs >= 60000UL) {
      inaRetryMs = nowMs;
      inaMonitorsBegin(debug);
    }
    oledReinitOnce();
    readGloriaShield();  // SW1 for the no-flow check, every second
    pumpApplyWebChanges();
    pumpControl();
    rainUpdate();

    displayTimer.tick();
    sendTimer.tick();

    if (displayTimer.status()) {
      displayTimer.reset();
      readSensorData();
      batteryAlarmUpdate();
      updateOperatingMode();
      manageWifi();
      updateDisplays();
      updateStatusLed();
    }

    // The sleep decision runs every second (2026-11-11 - it used to wait for the send timer, which
    // was fine at 10 s but would keep a duty-cycling unit up for a whole minute at 60 s). From 10 s
    // after boot, so the first readings and operating mode are in.
    // Only COMMA sleeps (goToSleep() never returns). SLEEP/CLOUDY/NO_LED stay awake and dark (awakeDark) and
    // send every dutyCycleSeconds(), as often as Langley would from its wakes. FULL_MODE sends every
    // loraSendIntervalSeconds.
    if (millis() >= 10000UL) {
      bool isComma = (langleyData.operatingStatus == OPERATING_STATUS_COMMA);
      bool isDutyCycleStatus = (isComma ||
                                langleyData.operatingStatus == OPERATING_STATUS_SLEEP ||
                                langleyData.operatingStatus == OPERATING_STATUS_CLOUDY ||
                                langleyData.operatingStatus == OPERATING_STATUS_NO_LED);
      bool awakeWindowElapsed = millis() >= (uint32_t)AWAKE_WINDOW_SECONDS * 1000UL;
      // The LEDs and OLED follow the operating mode alone (2026-12-09): dark in SLEEP / CLOUDY / NO_LED (night, low
      // light, low battery). Until then AUTO, a running pump or WiFi on demand cleared the duty-cycle status before
      // the dark decision, so a unit in AUTO stayed lit all night and NO_LED never blanked them. Those now only keep
      // the FULL_MODE send rate (darkSlowSend below).
      bool darkByMode = isDutyCycleStatus && !isComma;
      // WiFi on demand keeps it awake. Its floor is above sleepingVoltage(), so a low battery
      // still sleeps, and COMMA always does.
      if (wifiOnDemandAllowed()) isDutyCycleStatus = false;
      // AUTO has to stay awake to hear the rule's devices, and the relay only holds while awake. A low
      // battery (SLEEP, COMMA) still sleeps - pumpControl() has turned the pump off then.
      bool lowBattery = isComma || langleyData.operatingStatus == OPERATING_STATUS_SLEEP;
      if ((autoMode() || pumpRelayOn) && !lowBattery) isDutyCycleStatus = false;
      // Gloria never sleeps except in COMMA (2026-11-25, see awakeDark): where Langley would duty-cycle,
      // stay awake with the LEDs and OLED off, sending every dutyCycleSeconds() as it would have asleep.
      // Not shieldPower: the OLED is on the I2C bus, and unpowered it would drag SDA/SCL down.
      bool darkBefore = awakeDark;
      awakeDark = darkByMode;
      // sends every dutyCycleSeconds() as it would have asleep, unless AUTO / pump / WiFi on demand cleared it above
      bool darkSlowSend = isDutyCycleStatus && !isComma;
      if (darkSlowSend) isDutyCycleStatus = false;
      relayDark = awakeDark && relay.on;
      if (awakeDark != darkBefore) {
        if (foundOled && shieldPowered) {
          if (awakeDark) display.clearDisplay(), display.display();
          display.ssd1306_command(awakeDark ? SSD1306_DISPLAYOFF : SSD1306_DISPLAYON);
        }
        if (awakeDark) FastLED.clear(true);
      }
      static uint32_t darkSentMs = 0;
      if (!darkSlowSend) darkSentMs = 0;

      bool sendNow = false;
      if (isComma) {
        // Critically low - don't wait out the full awake window, sleep immediately (goToSleep()
        // itself skips the LoRa send in this case to preserve what charge remains).
        goToSleep();
      } else if (isDutyCycleStatus && awakeWindowElapsed) {
        goToSleep();
      } else if (darkSlowSend) {
        if (darkSentMs == 0 || millis() - darkSentMs >= (uint32_t)dutyCycleSeconds() * 1000UL) {
          darkSentMs = millis();
          sendNow = true;
        }
      } else if (sendTimer.status()) {
        sendTimer.reset();
        sendNow = !isDutyCycleStatus;  // a duty-cycling wake sends from goToSleep()
      }
      // Battery over-temperature: send at once when it starts or ends, and at least every 5 min while hot, whatever
      // the operating mode (COMMA has gone to sleep above and never gets here).
      if (batteryHotSendDue || (batteryHot && millis() - batteryHotSentMs >= BATTERY_HOT_RESEND_MS)) sendNow = true;
      if (sendNow) {
        batteryHotSendDue = false;
        batteryHotSentMs = millis();
        sendLangleyData();
        // FULL_MODE never reaches goToSleep(), where vital signs are normally sent. millis()
        // restarts on every wake, so a duty-cycling unit never gets past the first check.
        if (millis() > VITAL_SIGNS_AWAKE_INTERVAL_MS && millis() - lastVitalSignsMs > VITAL_SIGNS_AWAKE_INTERVAL_MS) {
          sendVitalSigns();
        }
      }
      serviceSensorSamples(lowBattery);
      sendRainSample();
    }
  }


  if (Serial.available() != 0) {
    String command = Serial.readString();
    command.trim();

    if (command.startsWith("Relay")) {
      // Relay#1 / Relay#0 / Relay#1#<dBm> / Relay - see the relay section; kept across sleeps
      relay.applyCommand(generalFunctions.getValue(command, '#', 1), generalFunctions.getValue(command, '#', 2));
      {  // Relay#1#<dBm>#<min volts>
        String v = generalFunctions.getValue(command, '#', 3);
        v.trim();
        if (v.length() && v.toFloat() >= 9.0f && v.toFloat() <= 15.0f) relayMinVolts = v.toFloat();
      }
      relaySaveSettings();
      Serial.print("RELAY ");
      relay.printJson(Serial);
      Serial.println();
      Serial.println(F("Ok-Relay"));
    } else if (command.startsWith("SetPumpRule")) {
      // SetPumpRule#<json> - see GloriaPumpRule.h
      String json = command.substring(command.indexOf('#') + 1);
      String e = pumpRuleSet(json);
      if (e.length()) Serial.println("Failure-SetPumpRule-" + e);
      else {
        Serial.println(pumpRuleToJson(pumpRule));
        Serial.println(F("Ok-SetPumpRule"));
      }
    } else if (command.startsWith("GetPumpRule")) {
      Serial.println(pumpRuleToJson(pumpRule));
      Serial.println(F("Ok-GetPumpRule"));
    } else if (command.startsWith("GetPumpStatus")) {
      printPumpStatus();
      Serial.println(F("Ok-GetPumpStatus"));
    } else if (command.startsWith("GetHeardDevices")) {
      printHeardDevices();
      Serial.println(F("Ok-GetHeardDevices"));
    } else if (command.startsWith("ClearPumpFault")) {
      pumpDryRunFault = false;
      pumpSet(false, PUMP_IDLE);
      Serial.println(F("Ok-ClearPumpFault"));
    } else if (command.startsWith("PumpRelay")) {
      // PumpRelay#on / PumpRelay#off - by hand, as START in MANUAL (cutoff time and battery minimum
      // apply; in AUTO the rule takes over again within a second). "Relay" is Langley's LoRa relay mode.
      bool on = generalFunctions.getValue(command, '#', 1) == "on";
      pumpSet(on, on ? PUMP_ON_MANUAL : PUMP_IDLE);
      readGloriaShield();
      Serial.printf("Pump relay output %s, SW1 %s\n", pumpRelayOn ? "ON" : "off",
                    foundSw1Sense ? (emergencyClosed ? "closed" : "OPEN - relay cannot close") : "not readable (U1 missing)");
      Serial.println(F("Ok-PumpRelay"));
    } else if (command.startsWith("SweepConfig")) {
      sweepCommand(generalFunctions.getValue(command, '#', 1));
    } else if (command.equalsIgnoreCase("Next")) {
      sweepNext();
    } else if (command.startsWith("GetSensors")) {
      rs485Bus.printStatus(Serial);
      Serial.println(F("Ok-GetSensors"));
    } else if (command.startsWith("ScanSensors")) {
      bool full = generalFunctions.getValue(command, '#', 1) == "full";
      rs485Bus.requestScan(full);
      Serial.println(full ? F("Ok-ScanSensors full scan of 1-247 started (about 2 min), see GetSensors")
                          : F("Ok-ScanSensors quick scan started, see GetSensors"));
    } else if (command.startsWith("ForgetSensor")) {
      rs485Bus.requestForget((uint8_t)generalFunctions.getValue(command, '#', 1).toInt());
      Serial.println(F("Ok-ForgetSensor (found again at the next scan if it is still plugged in)"));
    } else if (command.startsWith("SendSensorSamples")) {
      sendSensorSamples();
      Serial.println(F("Ok-SendSensorSamples"));
    } else if (command.startsWith("SensorRole")) {
      String r = generalFunctions.getValue(command, '#', 2);
      int8_t role = modbusSensorRoleFromId(r.c_str());
      const char *e = role < 0 ? "role must be other, rain, soilref or soiltest"
                               : rs485Bus.requestSetRole((uint8_t)generalFunctions.getValue(command, '#', 1).toInt(), role);
      if (e) Serial.printf("Failure-SensorRole %s\n", e);
      else Serial.printf("Ok-SensorRole %s\n", r.c_str());
    } else if (command.startsWith("SensorAddress")) {
      // SensorAddress#<n>#<new>[#<register>#<function>], register / function in decimal or 0x hex
      String reg = generalFunctions.getValue(command, '#', 3), fn = generalFunctions.getValue(command, '#', 4);
      const char *e = rs485Bus.requestSetAddress((uint8_t)generalFunctions.getValue(command, '#', 1).toInt(),
                                                 (uint8_t)generalFunctions.getValue(command, '#', 2).toInt(),
                                                 reg.length() ? (uint16_t)strtol(reg.c_str(), nullptr, 0) : MSB_NO_REGISTER,
                                                 fn.length() ? (uint8_t)strtol(fn.c_str(), nullptr, 0) : 0);
      if (e) Serial.printf("Failure-SensorAddress %s\n", e);
      else Serial.println(F("Ok-SensorAddress started, see GetSensors for the result"));
    } else if (command.startsWith("SetRemoteFlowQ") || command.startsWith("SetRemotePressureRange")) {
      // SetRemoteFlowQ#<address>#<terminal 1-4>#<q>, SetRemotePressureRange#<address>#<terminal>#<kPa at 4.5 V>
      bool flowQ = command.startsWith("SetRemoteFlowQ");
      float x = generalFunctions.getValue(command, '#', 3).toFloat();
      const char *e = rs485Bus.requestConverterSetting((uint8_t)generalFunctions.getValue(command, '#', 1).toInt(),
                                                       (uint8_t)generalFunctions.getValue(command, '#', 2).toInt(),
                                                       flowQ ? x : NAN, flowQ ? NAN : x);
      if (e) Serial.printf("Failure-%s %s\n", flowQ ? "SetRemoteFlowQ" : "SetRemotePressureRange", e);
      else Serial.printf("Ok-%s %.3f\n", flowQ ? "SetRemoteFlowQ" : "SetRemotePressureRange", x);
    } else if (command.startsWith("SetChargeVolts")) {
      // SetChargeVolts#<13.6|14.2|14.9|0>: the voltage JP7/JP8 set, 0 = by chemistry (lead-acid 14.2, LiFePO4 13.6)
      float v;
      String e = chargeVoltsCheck(generalFunctions.getValue(command, '#', 1), v);
      if (e.length()) Serial.printf("Failure-SetChargeVolts %s\n", e.c_str());
      else {
        chargeVoltsSave(v);
        Serial.printf("Ok-SetChargeVolts %.1f\n", chargeRegulationVolts());
      }
    } else if (command.startsWith("SetBatteryAlarm")) {
      // SetBatteryAlarm#<C>: the battery over-temperature alarm, 20 to 80 C, 0 = off
      float v;
      String e = batteryAlarmCheck(generalFunctions.getValue(command, '#', 1), v);
      if (e.length()) Serial.printf("Failure-SetBatteryAlarm %s\n", e.c_str());
      else {
        batteryAlarmSet(v);
        batteryAlarmUpdate();
        Serial.printf("Ok-SetBatteryAlarm %.1f\n", v);
      }
    } else if (command.startsWith("ResetFlowTotal")) {
      flowTotalReset();
      Serial.println(F("Ok-ResetFlowTotal"));
    } else if (command.startsWith("ResetRain")) {
      rainResetPending = true;  // the next tick applies it
      Serial.println(F("Ok-ResetRain"));
    } else if (command.startsWith("GetRain")) {
      Serial.printf("Rain rate %.1f mm/h, last 10 min %.1f mm, last hour %.1f mm\n", rainRate(), rainLastMinutes(10) / 10.0f,
                    rainLastMinutes(60) / 10.0f);
      Serial.printf("Rain today %.1f mm, yesterday %.1f mm, total %.1f mm, %s\n", rain.today / 10.0f, rain.yesterday / 10.0f,
                    rain.total / 10.0f, rainingNow() ? "raining" : "not raining");
      Serial.println(F("Ok-GetRain"));
    } else if (command.startsWith("SetFlowPin")) {
      // SetFlowPin#23|32: the flow meter's GPIO (32 turns the RS485 sensors off); restarts to apply it
      String e = flowPinSet(generalFunctions.getValue(command, '#', 1));
      if (e.length()) Serial.printf("Failure-SetFlowPin %s\n", e.c_str());
      else Serial.printf("Ok-SetFlowPin %s\n", generalFunctions.getValue(command, '#', 1).c_str());
    } else if (command.startsWith("SetFlowQ")) {
      // SetFlowQ#<q>: Gloria's own flow meter on GPIO23, pulses/s per L/min
      String e = flowWebSetQ(generalFunctions.getValue(command, '#', 1));
      if (e.length()) Serial.printf("Failure-SetFlowQ %s\n", e.c_str());
      else Serial.printf("Ok-SetFlowQ %.3f\n", flowQNow());
    } else if (command.startsWith("CalibrateFlowStart") || command.startsWith("CalibrateFlowStop") || command.startsWith("CalibrateFlowCancel")) {
      // Gloria's own flow meter: CalibrateFlowStart, run water into a bucket, CalibrateFlowStop#<litres>; CalibrateFlowCancel
      const char *action = command.startsWith("CalibrateFlowStart") ? "start" : command.startsWith("CalibrateFlowStop") ? "stop" : "cancel";
      String e = flowWebCalibrate(action, generalFunctions.getValue(command, '#', 1));
      if (e.length()) Serial.printf("Failure-CalibrateFlow %s\n", e.c_str());
      else if (!strcmp(action, "stop")) Serial.printf("Ok-CalibrateFlowStop %s\n", flowCalMsg);
      else Serial.printf("Ok-CalibrateFlow %s\n", action);
    } else if (command.startsWith("CalibrateRemoteFlowStart") || command.startsWith("CalibrateRemoteFlowStop")) {
      // CalibrateRemoteFlowStart#<address>#<terminal 1-4>, CalibrateRemoteFlowStop#<address>#<terminal>#<mL>
      bool stop = command.startsWith("CalibrateRemoteFlowStop");
      const char *e = rs485Bus.requestCalibration((uint8_t)generalFunctions.getValue(command, '#', 1).toInt(),
                                                  (uint8_t)generalFunctions.getValue(command, '#', 2).toInt(), stop,
                                                  stop ? generalFunctions.getValue(command, '#', 3).toFloat() : 0);
      const char *name = stop ? "CalibrateRemoteFlowStop" : "CalibrateRemoteFlowStart";
      if (e) Serial.printf("Failure-%s %s\n", name, e);
      else Serial.printf("Ok-%s, see GetSensors for the result\n", name);
    } else if (command.startsWith("SensorAutoAddress")) {
      rs485Bus.setAutoAddress(generalFunctions.getValue(command, '#', 1) != "off");
      Serial.printf("Ok-SensorAutoAddress %s\n", rs485Bus.autoAddress ? "on" : "off");
    } else if (command.startsWith("I2CScan")) {
      i2cScan();
      Serial.println(F("Ok-I2CScan"));
    } else if (command.startsWith("OledPowerCycle")) {
      // OledPowerCycle: V50_SW (OLED + LEDs) off 1 s with the I2C lines low, then on, OLED started and redrawn.
      // For a frozen OLED (white haze, screen not changing, OledTest does nothing) - what a full power-off cured.
      if (!shieldPowered) {
        Serial.println(F("Failure-OledPowerCycle shield rail is off (asleep / dark), nothing to do"));
      } else {
        oledPowerCycle();
        Serial.printf("Ok-OledPowerCycle OLED %s\n", foundOled ? "OK" : "NOT FOUND");
      }
    } else if (command.startsWith("OledTest")) {
      // OledTest#on: every pixel lit at full contrast, whatever is in the display RAM (SSD1309 0xA5), to tell a dead
      // panel / panel-voltage booster (stays black) from a drawing problem (lights white). OledTest#off goes back.
      // Added 2026-11-30: OLED answered on I2C ("OLED OK", re-init OK, VCC 4.9 V) but the screen was black.
      bool on = generalFunctions.getValue(command, '#', 1) != "off";
      if (!foundOled || !shieldPowered) {
        Serial.printf("Failure-OledTest OLED %s, shield rail %s\n", foundOled ? "found" : "NOT FOUND", shieldPowered ? "on" : "off");
      } else {
        if (on) {
          display.ssd1306_command(SSD1306_DISPLAYON);
          display.ssd1306_command(SSD1306_SETCONTRAST);
          display.ssd1306_command(0xFF);
          display.ssd1306_command(SSD1306_DISPLAYALLON);
        } else {
          display.ssd1306_command(SSD1306_DISPLAYALLON_RESUME);
          display.ssd1306_command(SSD1306_SETCONTRAST);
          display.ssd1306_command(0xCF);  // Adafruit_SSD1306's begin() value for SSD1306_SWITCHCAPVCC
          if (awakeDark) display.ssd1306_command(SSD1306_DISPLAYOFF);
          else updateDisplays();
        }
        Serial.printf("Ok-OledTest %s\n", on ? "on (all pixels should be white)" : "off");
      }
    } else if (command.startsWith("GetGloriaShield")) {
      readGloriaShield();
      Serial.printf("relay %s  SW1 %s (coil %.2f V)  mode pin %s  START %s  config raw %d\n", pumpRelayOn ? "ON" : "off",
                    emergencyClosed ? "closed" : "OPEN", coilNodeVolts, modeSwitchLow ? "LOW" : "HIGH", startPressed ? "pressed" : "released",
                    configLadderRaw);
      Serial.printf("analog J3.2 %.3f  J3.1 %.3f  J6.2 %.3f  J6.1 %.3f V   digital %u %u %u %u\n", shieldSensorVolts[0], shieldSensorVolts[1],
                    shieldSensorVolts[2], shieldSensorVolts[3], shieldDigital[0], shieldDigital[1], shieldDigital[2], shieldDigital[3]);
      Serial.printf("config DIP %s (%s) at boot, %s, %s\n", configPositionText(configPosition).c_str(),
                    foundConfigExpander ? "expander" : foundShieldConfigADC ? (cswTableFromSweep ? "ladder, swept table" : "ladder, default table") : "not read",
                    gloriaFunction == GLORIA_FUN_FLOW_RAIN ? "flow meter + RS485 sensors" : "unassigned", usingSolarPower ? "solar" : "not solar");
      Serial.println(F("Ok-GetGloriaShield"));
    } else if (command.startsWith("Ping")) {
      Serial.println(F("Ok-Ping"));
    } else if (command.startsWith("debug")) {
      debug = (generalFunctions.getValue(command, '#', 1).toInt() > 0);
      rs485Bus.debug = debug;
      Serial.println("Ok-debug");
      Serial.flush();
    } else if (command.startsWith("goToSleep")) {
      Serial.println("Going to sleep...");
      goToSleep();
    } else if (command.startsWith("SetTime")) {
      timeManager.setTime(command);
      Serial.println("Ok-SetTime");
      Serial.flush();
    } else if (command.startsWith("GetTime")) {
      timeManager.printTimeToSerial(currentTimerRecord);
      Serial.flush();
      Serial.println("Ok-GetTime");
      Serial.flush();
    } else if (command.startsWith("SetDeviceSensorConfig")) {
      //SetDeviceSensorConfig#TopTank#TOPT#Flow#Tank#AEST-10AEDT,M10.1.0,M4.1.0/3#-37.13305556#144.47472222#410#20#50#
      //SetDeviceSensorConfig#Langley_West#LWES#Fence#NA#AEST-10AEDT,M10.1.0,M4.1.0/3#-37.13305556#144.47472222#410#20#50#
      
      String _dn = generalFunctions.getValue(command, '#', 1);
      String _sn = generalFunctions.getValue(command, '#', 2);
      String _s1 = generalFunctions.getValue(command, '#', 3);
      String _s2 = generalFunctions.getValue(command, '#', 4);
      timezone = generalFunctions.getValue(command, '#', 5);
      latitude = generalFunctions.stringToDouble(generalFunctions.getValue(command, '#', 6));
      longitude = generalFunctions.stringToDouble(generalFunctions.getValue(command, '#', 7));
      altitude = generalFunctions.stringToDouble(generalFunctions.getValue(command, '#', 8));
      minimumEfficiencyForLed = generalFunctions.getValue(command, '#', 9).toInt();
      minimumEfficiencyForWifi = generalFunctions.getValue(command, '#', 10).toInt();
      _dn.toCharArray(langleyData.devicename, sizeof(langleyData.devicename));
      _sn.toCharArray(langleyData.deviceshortname, sizeof(langleyData.deviceshortname));
      _s1.toCharArray(sensor1name, sizeof(sensor1name));
      _s2.toCharArray(sensor2name, sizeof(sensor2name));
      secretManager.saveDeviceSensorConfig(_dn, _sn, _s1, _s2, timezone,
                                           latitude, longitude, altitude,
                                           minimumEfficiencyForLed, minimumEfficiencyForWifi);
      Serial.println(F("Ok-SetDeviceSensorConfig"));
    } else if (command.startsWith("GetDeviceSensorConfig")) {
      Serial.print(langleyData.devicename);
      Serial.print("#");
      Serial.print(langleyData.deviceshortname);
      Serial.print("#");
      Serial.print(sensor1name);
      Serial.print("#");
      Serial.print(sensor2name);
      Serial.print("#");
      Serial.print(timezone);
      Serial.print("#");
      Serial.print(latitude, 8);
      Serial.print("#");
      Serial.print(longitude, 8);
      Serial.print("#");
      Serial.print(altitude, 2);
      Serial.print("#");
      Serial.print(minimumEfficiencyForLed);
      Serial.print("#");
      Serial.print(minimumEfficiencyForWifi);
      Serial.print("#");
      Serial.println(F("Ok-GetDeviceSensorConfig"));
    } else if (command.startsWith("SetDeviceName")) {
      generalFunctions.getValue(command, '#', 1).toCharArray(langleyData.devicename, sizeof(langleyData.devicename));
      Serial.println(F("Ok-SetDeviceName"));
    } else if (command.startsWith("SetDeviceShortName")) {
      String sn = generalFunctions.getValue(command, '#', 1);
      sn.toCharArray(langleyData.deviceshortname, sizeof(langleyData.deviceshortname));
      Serial.println(F("Ok-SetDeviceShortName"));
    } else if (command.startsWith("SetTimezone")) {
      // SetTimezone#AEST-10AEDT,M10.1.0,M4.1.0/3
      String tz = generalFunctions.getValue(command, '#', 1);
      secretManager.setTimeZone(tz);
      TimeUtils::parseTimezone(tz);
      Serial.println(F("Ok-SetTimezone"));
    } else if (command.startsWith("SetParent")) {
      // SetParent#<parentShortname>#<branchLabel>#
      // parentShortname: the deviceshortname of the unit immediately upstream toward the
      // energizer. Blank ("SetParent###") marks this unit as the id-0/energizer node itself.
      // branchLabel: single letter, only needed on a node that is one of several children of
      // the same parent (a real Y-split) - leave blank to inherit the parent's label unchanged.
      // See LangleyData.h for the full scheme.
      String _psn = generalFunctions.getValue(command, '#', 1);
      String _bl = generalFunctions.getValue(command, '#', 2);
      _psn.toCharArray(langleyData.parentShortname, sizeof(langleyData.parentShortname));
      _bl.toCharArray(langleyData.branchLabel, sizeof(langleyData.branchLabel));
      secretManager.saveTopologyConfig(_psn, _bl);
      Serial.println(F("Ok-SetParent"));
    } else if (command.startsWith("GetParent")) {
      Serial.print(langleyData.parentShortname);
      Serial.print("#");
      Serial.print(langleyData.branchLabel);
      Serial.print("#");
      Serial.println(F("Ok-GetParent"));
    } else if (command.startsWith("SetGroupId")) {
      String grpId = generalFunctions.getValue(command, '#', 1);
      secretManager.setGroupIdentifier(grpId);
      Serial.println(F("Ok-SetGroupId"));
    } else if (command.startsWith("SetSecret")) {
      String secret = generalFunctions.getValue(command, '#', 1);
      int numberDigits = generalFunctions.getValue(command, '#', 2).toInt();
      int periodSeconds = generalFunctions.getValue(command, '#', 3).toInt();
      secretManager.saveSecret(secret, numberDigits, periodSeconds);
      Serial.println("Ok-SetSecret");
      Serial.flush();
    } else if (command.startsWith("GetSecret")) {
      Serial.println(secretManager.readSecret());
      Serial.println("Ok-GetSecret");
      Serial.flush();
    } else if (command.startsWith("SetProductDefinition")) {
      // SetProductDefinition#<name>#<powerSource>#<battery>#<pcbs>#<firmware>
      String pdName = generalFunctions.getValue(command, '#', 1);
      String pdPowerSource = generalFunctions.getValue(command, '#', 2);
      String pdBattery = generalFunctions.getValue(command, '#', 3);
      String pdPcbs = generalFunctions.getValue(command, '#', 4);
      String pdFirmware = generalFunctions.getValue(command, '#', 5);
      secretManager.saveProductDefinition(pdName, pdPowerSource, pdBattery, pdPcbs, pdFirmware);
      Serial.println("Ok-SetProductDefinition");
      Serial.flush();
    } else if (command.startsWith("GetProductDefinition")) {
      String pdName, pdPowerSource, pdBattery, pdPcbs, pdFirmware;
      secretManager.getProductDefinition(pdName, pdPowerSource, pdBattery, pdPcbs, pdFirmware);
      unsigned long commissionDate = secretManager.getCommissionDate();
      // 1704067200 = 2024-01-01 - anything before that is the RTC's power-on/reset default
      // (e.g. year 2000), not a real commission date. Treat it the same as never-set and
      // recapture, instead of permanently keeping whatever garbage the RTC had the first
      // time this was called (e.g. before SetTime had ever actually run correctly).
      if (commissionDate < 1704067200UL) {
        commissionDate = timeManager.getCurrentTimeInSeconds(timeManager.now());
        secretManager.setCommissionDate(commissionDate);
      }
      // Same response format as Daffodil's so the backend parser doesn't need to branch.
      String pdSSID = secretManager.getSSID();
      String pdWifiPassword = secretManager.getWifiPassword();
      String pdSoftAPSSID = secretManager.getSoftAPSSID();
      String pdSoftAPPassword = secretManager.getSoftAPPASS();
      String pdHostName = secretManager.getHostName();
      String pdStationMode = secretManager.getStationMode() ? "Station" : "AccessPoint";
      unsigned long pdCurrentTime = timeManager.getCurrentTimeInSeconds(timeManager.now());
      String pdDeviceName = String(langleyData.devicename);
      String pdDeviceShortName = String(langleyData.deviceshortname);
      char pdSerialNumberBuf[13];
      snprintf(pdSerialNumberBuf, sizeof(pdSerialNumberBuf), "%012llx", ESP.getEfuseMac());
      String pdSerialNumber = String(pdSerialNumberBuf);
      Serial.println("Ok-GetProductDefinition#" + pdName + "#" + pdPowerSource + "#" + pdBattery + "#" + pdPcbs + "#" + pdFirmware + "#" + String(commissionDate) + "#" + pdSSID + "#" + pdWifiPassword + "#" + pdSoftAPSSID + "#" + pdSoftAPPassword + "#" + pdHostName + "#" + pdStationMode + "#" + String(pdCurrentTime) + "#" + pdDeviceName + "#" + pdDeviceShortName + "#" + pdSerialNumber);
      Serial.flush();
    } else if (command.startsWith("GetCommandCode")) {
      long code = secretManager.generateCode();
      if (code < 100000) Serial.print("0");
      Serial.println(code);
      Serial.flush();
    } else if (command.startsWith("GetHourlySolarPowerData")) {
      HourlySolarPowerData hspd = solarInfo->calculateActualPower(currentTimerRecord);
      Serial.print("efficiency=");
      Serial.println(hspd.efficiency);
      Serial.print("actualPower=");
      Serial.println(hspd.actualPower);
      Serial.print("irradiance=");
      Serial.println(hspd.irradiance);
      Serial.print("temperature=");
      Serial.println(hspd.temperature);
    } else if (command.startsWith("GetDailySolarPowerSchedule")) {
      DailySolarPowerSchedule schedules[48];
      solarInfo->calculateDailySolarPowerSchedule(schedules, currentTimerRecord);
      for (int i = 0; i < 48; i++) {
        Serial.print(schedules[i].time);
        Serial.print(",");
        Serial.print(TimeUtils::epochToString(schedules[i].time));
        Serial.print(",");
        Serial.print(schedules[i].efficiency);
        Serial.print(",");
        Serial.println(schedules[i].power);
      }
      Serial.println("Ok-DailySolarPowerSchedule");
      Serial.flush();
    } else if (command.startsWith("ConfigWifiSTA")) {
      // ConfigWifiSTA#ssid#password#hostname#
      String ssid = generalFunctions.getValue(command, '#', 1);
      String password = generalFunctions.getValue(command, '#', 2);
      String hostname = generalFunctions.getValue(command, '#', 3);
      wifiManager.configWifiSTA(ssid, password, hostname);
      // configWifiSTA() connects immediately - don't leave the radio on if WiFi isn't supposed to be up
      if (!wifiRunning) {
        wifiManager.stop();
        WiFi.disconnect(true);
      }
      Serial.println("Ok-ConfigWifiSTA");
    } else if (command.startsWith("ConfigWifiAP")) {
      // ConfigWifiAP#soft_ap_ssid#soft_ap_password#hostname#
      String soft_ap_ssid = generalFunctions.getValue(command, '#', 1);
      String soft_ap_password = generalFunctions.getValue(command, '#', 2);
      String hostname = generalFunctions.getValue(command, '#', 3);
      bool stat = wifiManager.configWifiAP(soft_ap_ssid, soft_ap_password, hostname);
      Serial.print("ConfigWifiAP result=");
      Serial.println(stat);
      if (!wifiRunning) {
        wifiManager.stop();
        WiFi.disconnect(true);
      }
      Serial.println("Ok-ConfigWifiAP");
    } else if (command.startsWith("GetIpAddress")) {
      Serial.println(ipAddress);
      Serial.println("Ok-GetIpAddress");
      Serial.flush();
    } else if (command.startsWith("RestartWifi")) {
      startWifi();
      Serial.println("Ok-RestartWifi");
      Serial.flush();
    } else if (command.startsWith("SetWifiNight")) {
      // SetWifiNight#0 / SetWifiNight#1 - same as the WiFi Config panel's At night switch
      String e = wifiAtNightSet(generalFunctions.getValue(command, '#', 1));
      if (e.length()) Serial.println("Failure-SetWifiNight-" + e);
      else Serial.println(wifiAtNight ? F("Ok-SetWifiNight-on") : F("Ok-SetWifiNight-off"));
      Serial.flush();
    } else if (command.startsWith("GetWifiNight")) {
      Serial.println(wifiAtNight ? F("on") : F("off"));
      Serial.println(F("Ok-GetWifiNight"));
      Serial.flush();
    } else {
      Serial.println("Failure-Command Not Found-" + command);
      Serial.flush();
    }
  }

  // Pet the TPL5010 hardware watchdog every loop iteration
  digitalWrite(WATCHDOG_DONE, HIGH);
  delayMicroseconds(100);
  digitalWrite(WATCHDOG_DONE, LOW);
}
