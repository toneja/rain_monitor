/*
  Rain monitor / ZEPHIRuS sampler
  -------------------------------
  Detects and measures rainfall and tracks leaf wetness, to record the
  conditions that favor fungal disease spread in a vineyard. Rain comes from two
  sources that back each other up: a tipping bucket gauge (millimeters, but only
  in 0.1 mm steps) and a leaf wetness sensor (responds to the lightest rain and
  drizzle, but gives no millimeters). Each sample is logged to SD, shown on the
  OLED, and summarized to Bluetooth peripherals.

  (Formerly the "leaf wetness logger", versions 1-10. Old versions are in archive/.)

  Two builds, chosen by ZEPHIRUS_SAMPLER near the top of the sketch:
    1 (default)  ZEPHIRuS sampler. Two fan-motor samplers, switched by a MOSFET board on
                 WB_IO4 (fan 1) and WB_IO5 (fan 2), run ONE AT A TIME (they cannot both get
                 enough power), taking turns after each rain. A fan runs for up to 6 hours
                 when it has been dry for two hours and the air is above freezing. Conditions and run times are logged to
                 SAMPnnnn.CSV. Bluetooth is not compiled in.
    0            Rain monitor with the Bluetooth broadcast described below. No sampler.
  The sampler and Bluetooth code both stay in the sketch; the flag chooses which is built.

  Hardware : RAK4631 core (nRF52840) or RAK3312 core (ESP32-S3), PHYTOS31 leaf wetness sensor read through an
             Adafruit ADS1115 16-bit ADC (product 1085), Adafruit SHT31-D air
             sensor (optional, see below), RAK1906 (BME680), RAK1921 OLED,
             RAK13009 Qwiic connector, RAK15002 microSD, u-blox GNSS module (I2C),
             Texas Electronics TR-525M tipping bucket rain gauge
  Libraries: Adafruit ADS1X15, U8g2, Adafruit SHT31, Adafruit BME680
             (+ Adafruit Unified Sensor), SparkFun u-blox GNSS; SD.h is built in.
             RAK4631: bluefruit.h is built in.
             RAK3312: NimBLE-Arduino 2.x (Library Manager), board "RAKwireless RAK3112";
             WiFi.h and WebServer.h are built in.
             The sketch picks the right code for the board it is compiled for;
             the parts that differ are marked BOARD DIFFERENCES.

  Wiring:
    PHYTOS31  supply -> 3V3_S,  ground -> GND,  signal -> ADS1115 A0
    ADS1115   VDD -> 3V3_S,  GND -> GND,  SDA/SCL -> the WisBlock I2C bus (address 0x48)
              The ADS1115 board connects to the base board through a RAK13009 Qwiic
              connector (Qwiic cable: black GND, red 3.3 V, blue SDA, yellow SCL).
    SHT31-D   Qwiic cable wires soldered to the SHT31-D board (GND, 3.3 V -> VIN,
              SDA, SCL) and joined to the same four ADS1115 pins, so both share the
              I2C bus (SHT31 address 0x44 with ADR left unconnected)
    TR-525M   one reed switch lead -> WB_IO3,  the other -> GND  (polarity does not matter)
    RAK15002  card-detect switch on WB_IO6 (low when a card is inserted); no extra wiring
    Samplers  (ZEPHIRUS_SAMPLER 1) 4-way MOSFET switch: channel 1 input -> WB_IO4,
              channel 2 input -> WB_IO5, GND shared. A fan motor on each channel,
              powered from the battery, not from the WisBlock. A pin is driven
              HIGH to run its motor (see SAMPLER_ON_LEVEL); never both at once; fit a pull-down resistor on
              each input so the motors stay off while the core is resetting.

  How rain and wetness are judged (two separate questions, both answered every 10 s):

    "Is the leaf wet?"   Level test. The sensor reading is compared with a dry
                         baseline that the sketch learns for itself. Wet when it
                         is WET_ON_MV above the baseline, dry again below
                         WET_OFF_MV. The baseline creeps along with slow drift
                         while the leaf is dry and is frozen while it is wet.

    "Is water arriving?" Rate test. Any of these counts as a rain signal:
                           - the reading rose by RAIN_RISE_MV or more in 10 minutes
                           - the reading has been zig-zagging: over the last minute
                             it has moved at least RAIN_ACTIVITY_MV per sample more
                             than its net change (drops landing and running off)
                           - the rain gauge tipped
                         Dew and temperature drift are far slower and smoother
                         than that. Rain stays "active" for RAIN_HOLD_MS after
                         the last signal.

  Resulting states:
    DRY   leaf is at its baseline
    RAIN  wet, and rain was detected within the last RAIN_HOLD_MS
    WET   wet, rain was detected earlier in this wet period but not recently
    DEW   wet, and no rain at all has been detected during this wet period

  This replaces the 15-minute-average method of v6/v7. Light rain on a tilted
  sensor raises the signal by only a few millivolts in small steps, which
  averaging over 15 minutes hides. See the README for what the logs showed.

  Every SAMPLE_INTERVAL_MS the sketch reads the sensor and the air sensor, and
  sends one CSV row to the SD card (and Serial when DEBUG is 1), and updates
  the OLED.

  Bluetooth (ZEPHIRUS_SAMPLER 0 only): the logger is a BLE central. It scans for devices that offer the
  Nordic UART service, connects to up to MAX_PERIPHERALS of them, and after every
  sample sends each one a single line:

      raining,rain_24h_mm,seconds_since_last_rain      e.g.  0,2.5,7200

    raining                1 while the state is RAIN, otherwise 0
    rain_24h_mm            gauge rainfall over the last 24 hours (since power-on
                           if the logger has run for less than that)
    seconds_since_last_rain
                           seconds since the last rain signal (the same value as
                           since_rain_s in the CSV and the OLED); -1 if no rain
                           has been seen since power-on. It keeps counting while
                           raining is still 1, because RAIN stays active for
                           RAIN_HOLD_MS after the last signal.

  Air sensor: the shielded SHT31-D is used for temperature and humidity whenever
  it is present and answering. If it is missing, or stops answering, the BME680
  (which sits inside the sealed box, so reads warmer and less representative air)
  is used instead, and the sketch checks again for the SHT31 every minute. The
  sensor used is shown on the OLED (SHT or BME) and in the air_sensor CSV column.

  Web server (RAK3312 only): the user button (WB_SW1) turns on a Wi-Fi network (no
  password) and a web page where the CSV files and the diary can be downloaded.
  It is off at start-up and switches itself off after WIFI_AUTO_OFF_MINUTES
  without use. To save battery the RAK3312 scans for Bluetooth receivers for
  only the first BLE_SCAN_MINUTES after start-up.

  Diary: besides the CSV file, a plain-language text file RAINLOG.TXT is added to
  on the SD card: a block at every start-up (time, why it restarted, GPS location,
  which sensors work, which CSV file is being written), a note about once an hour,
  and a line whenever something notable happens. It is never erased.

  Degree-days: the air temperature above DEGREE_DAY_BASE_C (0 degC) is added up
  continuously and logged as degree_days (cumulative since power-on). It is not
  saved across resets.

  GPS: startup waits (showing a message on the OLED) until the GPS has the date
  and time, so every row has a timestamp. The GPS is the biggest power draw, so
  once it has a fix it is put to sleep and the timestamps come from the internal
  clock. Every GPS_RESYNC_MINUTES it wakes for a minute or two to correct that
  clock (the clock drifts about a second a day), then sleeps again.
*/

#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <Adafruit_ADS1X15.h>
#include <U8g2lib.h>
#include <Adafruit_BME680.h>
#include <Adafruit_SHT31.h>
#include <stdarg.h>
#include <SparkFun_u-blox_GNSS_Arduino_Library.h>


// =============================================================================
//  Build flags
// =============================================================================

// 1: ZEPHIRuS sampler build. The sampler code is built and Bluetooth is NOT.
// 0: Rain monitor build. Bluetooth broadcast is built and the sampler is NOT.
#define ZEPHIRUS_SAMPLER 1

#define USE_BLUETOOTH (!ZEPHIRUS_SAMPLER)

// 1: use Serial (status messages and every CSV row, 115200 baud).
// 0: Serial is never started or used at all.
#define DEBUG 1


// =============================================================================
//  BOARD DIFFERENCES: RAK4631 (nRF52840) and RAK3312 (ESP32-S3)
// =============================================================================

#if defined(ARDUINO_ARCH_ESP32)
#define BOARD_RAK3312 1
#if USE_BLUETOOTH
#include <NimBLEDevice.h>
#endif
#include <WiFi.h>
#include <WebServer.h>

// WisBlock IO pins. The board package normally defines these; the values are
// the ESP32-S3 GPIOs from the RAK3312 datasheet, used only if it does not.
#ifndef WB_IO1
#define WB_IO1 21
#endif
#ifndef WB_IO2
#define WB_IO2 14  // also enables the 3V3_S rail
#endif
#ifndef WB_IO3
#define WB_IO3 41
#endif
#ifndef WB_IO4
#define WB_IO4 42  // sampler motor 1 (ZEPHIRuS build)
#endif
#ifndef WB_IO5
#define WB_IO5 38  // sampler motor 2 (ZEPHIRuS build)
#endif
#ifndef WB_IO6
#define WB_IO6 39
#endif

// The user button on the RAK19001 base board (the WB_SW1 pin) switches Wi-Fi and
// the web server on and off. RAK documents SW1 only for the RAK4631 and RAK11200
// cores, so if the RAK3312 board package does not define WB_SW1, the sketch falls
// back to WB_IO1 (GPIO 21): wire a push button between WB_IO1 and GND, or change
// the pin below. (WB_IO4 and WB_IO5 are the sampler motors in the ZEPHIRuS build.)
#ifndef WB_SW1
#define WB_SW1 WB_IO1
#endif

const int WIFI_BUTTON_PIN = WB_SW1;
const int WIFI_BUTTON_PRESSED = LOW;  // the pin reads this while the button is held
const uint32_t BUTTON_DEBOUNCE_MS = 50;
const uint32_t WIFI_AUTO_OFF_MINUTES = 30;  // Wi-Fi switches itself off after this long without use (0 = never)
const uint32_t BLE_SCAN_MINUTES = 5;        // scan for Bluetooth receivers only this long after start-up (0 = always)

// RAK15002 on the WisBlock SPI bus. The ESP32 needs the SPI pins named.
const int SD_SPI_CS = 12;
const int SD_SPI_SCK = 13;
const int SD_SPI_MISO = 10;
const int SD_SPI_MOSI = 11;

#define LOG_OPEN_MODE FILE_APPEND  // on the ESP32, FILE_WRITE would erase the file
const uint32_t CPU_MHZ = 80;       // lower than the 240 default: saves power, BLE still works
#else
#define BOARD_RAK4631 1
#if USE_BLUETOOTH
#include <bluefruit.h>
#endif

#define LOG_OPEN_MODE FILE_WRITE  // on the nRF52, FILE_WRITE appends
#endif

#ifndef IRAM_ATTR
#define IRAM_ATTR  // only the ESP32 needs interrupt handlers in RAM
#endif


#if DEBUG
#define DEBUG_PRINT(x) Serial.print(x)
#define DEBUG_PRINTLN(x) Serial.println(x)
#else
#define DEBUG_PRINT(x) ((void)0)
#define DEBUG_PRINTLN(x) ((void)0)
#endif


// =============================================================================
//  Configuration
// =============================================================================

// ---- Pins, addresses and names ----
const int SENSOR_POWER_PIN = WB_IO2;      // enables the 3V3_S power rail
const uint8_t BME680_I2C_ADDRESS = 0x76;  // RAK1906
const uint8_t SHT31_I2C_ADDRESS = 0x44;   // Adafruit SHT31-D (0x45 if its ADR pin is tied high)
const uint8_t OLED_I2C_ADDRESS = 0x3C;    // RAK1921, only used to check that it is there
const uint32_t SHT_RETRY_MS = 60000;      // how often to look again for a missing SHT31
// Each boot (or card insertion) starts a new log file: RAIN0001.CSV, RAIN0002.CSV, ... (8.3 names work on any SD library).
const char* LOG_FILE_PATTERN = "/RAIN%04d.CSV";  // the ESP32 needs the leading /
const int MAX_LOG_FILES = 9999;
const char* NOTES_FILE = "/RAINLOG.TXT";   // the diary: one file for all boots
const uint32_t NOTES_STATUS_MINUTES = 60;  // how often a status note is added to the diary
#if ZEPHIRUS_SAMPLER
const char* FIRMWARE_NAME = "ZEPHIRuS sampler";
#else
const char* FIRMWARE_NAME = "Rain Monitor";
#endif
const int MAX_PERIPHERALS = 4;               // BLE devices the logger will stay connected to
const int RAIN_GAUGE_PIN = WB_IO3;           // TR-525M reed switch to GND
const int SD_DETECT_PIN = WB_IO6;            // RAK15002 card-detect switch: LOW = card inserted
const uint32_t SD_DETECT_DEBOUNCE_MS = 500;  // card-detect must hold steady this long to count
const uint32_t SD_RETRY_MS = 5000;           // between attempts to start logging on a present card

// ---- ZEPHIRuS sampler (ZEPHIRUS_SAMPLER 1) ----
#if ZEPHIRUS_SAMPLER
const int SAMPLER_PIN_COUNT = 2;
const int SAMPLER_PINS[SAMPLER_PIN_COUNT] = { WB_IO4, WB_IO5 };  // MOSFET inputs: fan 1 on WB_IO4, fan 2 on WB_IO5. Only one runs at a time
const int SAMPLER_ON_LEVEL = HIGH;                               // the level that switches a motor on
const float SAMPLER_MIN_RAIN_24H_MM = 2.5f;                      // start only if at least this much rain fell in the last 24 hours...
const uint32_t SAMPLER_MIN_DRY_MINUTES = 120;                    // ...and it has not rained for this long
const uint32_t SAMPLER_MAX_RUN_MINUTES = 360;                    // run at most this long (refilled by the next rain)
const float SAMPLER_FREEZING_C = 0.0f;                           // stop at or below this (SHT31 reading)
const float SAMPLER_BME_BUFFER_C = 3.0f;                         // added to the limit when only the BME680 (inside the box) is available
const float SAMPLER_WARM_MARGIN_C = 0.5f;                        // more than the limit is needed to START, so the motors do not chatter
#endif

// ---- Timing ----
const uint32_t SAMPLE_INTERVAL_MS = 10000;  // one reading (and one CSV row) per sample
// ---- ADS1115 ----
// GAIN_TWO = +/-2.048 V range. The PHYTOS31 can output up to about half its
// supply voltage (~1.65 V), so GAIN_FOUR (+/-1.024 V) would clip.
const int LEAF_ADC_CHANNEL = 0;
const adsGain_t ADC_GAIN = GAIN_TWO;
const int ADC_AVERAGING_SAMPLES = 8;

// ---- Rain gauge ----
const float RAIN_GAUGE_MM_PER_TIP = 0.1f;  // TR-525M: 0.1 mm (0.004 in) per tip
const float DEGREE_DAY_BASE_C = 0.0f;      // degree-days count temperature above this
const int RAIN_HISTORY_HOURS = 24;         // window for the rain_24h_mm value

// GPS power saving
const uint32_t GPS_RESYNC_MINUTES = 360;    // how often the GPS wakes to correct the clock
const uint32_t GPS_RETRY_MINUTES = 30;      // if a wake-up found no fix, try again after this
const uint32_t GPS_SYNC_TIMEOUT_S = 180;    // give up on a wake-up after this long
const uint32_t GPS_MAX_CLOCK_ERROR_S = 60;  // a GPS time further off than this is stale data
const uint32_t TIP_DEBOUNCE_MS = 50;        // ignore closures this soon after a counted tip
                                            // (the switch stays closed ~135 ms per tip)

// ---- Is the leaf wet? (level test, millivolts above the dry baseline) ----
const float WET_ON_MV = 20.0f;           // wet once this far above baseline
const float WET_OFF_MV = 15.0f;          // dry again below this (hysteresis against flicker)
const float WET_START_MV = 3.0f;         // wet period is back-dated to when the signal was last this close
const float BASELINE_FOLLOW_MV = 8.0f;   // while dry, drift smaller than this is followed...
const float BASELINE_SMOOTHING = 0.05f;  // ...slowly (fraction per sample)
const float DRY_FALLBACK_MV = 350.0f;    // baseline if the logger powers up on an already wet leaf

// ---- Is water arriving? (rate test) ----
const int RISE_WINDOW_SAMPLES = 60;              // 60 x 10 s = 10 minutes
const float RAIN_RISE_MV = 4.0f;                 // rise within the window that counts as rain
const int ZIGZAG_SAMPLES = 6;                    // 6 x 10 s = 1 minute: how recent the zig-zag must be
const float RAIN_ACTIVITY_MV = 0.3f;             // zig-zag per sample over that minute that counts as rain
const uint32_t RAIN_HOLD_MS = 30UL * 60 * 1000;  // rain stays "active" this long after the last signal


// =============================================================================
//  Data types
// =============================================================================

enum WetState { STATE_DRY,
                STATE_DEW,
                STATE_RAIN,
                STATE_WET };

struct LeafWetness {
  WetState state = STATE_DRY;
  float baselineMv = 0;    // dry level
  float riseMv = 0;        // change over the last RISE_WINDOW_SAMPLES samples
  float activityMv = 0;    // zig-zag per sample over the last minute (movement beyond the net change)
  uint8_t rainSignal = 0;  // this sample: bit 0 = leaf (rise or activity), bit 1 = gauge tip
  bool wet = false;
  bool everWet = false;
  bool everRained = false;
  bool rainThisWet = false;  // rain seen during the current wet period
  uint32_t wetStartMs = 0;
  uint32_t lastNearBaseMs = 0;  // last time the signal was within WET_START_MV of baseline
  uint32_t lastWetEndMs = 0;
  uint32_t lastRainMs = 0;             // last rain signal from the leaf or the gauge
  uint32_t totalWetMs = 0;             // completed wet periods only
  float history[RISE_WINDOW_SAMPLES];  // ring buffer of recent readings
  int historyNext = 0;                 // slot that holds the oldest reading
};

enum AirSource { AIR_NONE,
                 AIR_BME680,
                 AIR_SHT31 };

struct AirReading {
  bool valid;
  AirSource source;  // which sensor the numbers came from
  float temperatureC;
  float humidityPercent;
  float dewPointC;
};

struct GpsPosition {
  bool valid;
  int32_t latitudeE7;  // degrees x 10,000,000
  int32_t longitudeE7;
  int32_t altitudeMm;   // above mean sea level
  uint32_t accuracyMm;  // horizontal accuracy estimate
  uint8_t satellites;
};

struct UtcTime {
  bool valid;  // false if the GPS has lost the date and time
  int year, month, day, hour, minute, second;
};

struct RainGauge {
  uint32_t tipsNow;    // tips since the previous sample
  uint32_t tipsTotal;  // tips since power-on
  bool everTipped;
  uint32_t lastTipMs;  // millis() of the most recent tip
};

// Gauge tips counted in one-hour slots, for a rolling 24-hour total.
struct RainHistory {
  uint16_t tipsPerSlot[RAIN_HISTORY_HOURS];
  int currentSlot;
  uint32_t slotStartMs;
};

// Running total of degree-days: 1 degree-day = 1 degC above DEGREE_DAY_BASE_C for 24 hours.
struct DegreeDays {
  double total;  // since power-on
  uint32_t lastMs;
  bool started;
};

#if ZEPHIRUS_SAMPLER
enum SamplerStop { STOP_NONE,
                   STOP_TIME_UP,
                   STOP_RAIN,
                   STOP_COLD,
                   STOP_NO_TEMP };

// What the sampler decision was based on at the latest sample.
struct SamplerConditions {
  bool notRaining = false;
  bool enoughRain = false;     // 24 h rain total is high enough
  bool dryLongEnough = false;  // long enough since the last rain signal
  bool warmEnough = false;     // above the temperature limit
  bool budgetLeft = false;     // run time not used up
  float rain24hMm = 0;
  long sinceRainS = -1;  // -1: no rain seen since power-on
  float tempC = NAN;
  float tempLimitC = 0;
};

struct SamplerState {
  bool running = false;
  bool everRan = false;
  uint32_t runStartMs = 0;
  int fan = 0;                           // the fan running now, or the one that ran last: 0 (none yet), 1 or 2
  uint32_t fanRunMs[2] = { 0, 0 };       // completed run time of fan 1 and fan 2 since power-on
  uint32_t fanLastStopMs[2] = { 0, 0 };  // when each fan last stopped (0: not yet)
  uint32_t budgetUsedMs = 0;             // run time since the last rain signal
  uint32_t totalRunMs = 0;               // completed runs since power-on
  int runs = 0;
  uint32_t lastRunMs = 0;
  uint32_t lastStopMs = 0;
  SamplerStop lastStop = STOP_NONE;
};
#endif

// All values in seconds, ready for logging and display.
struct Durations {
  uint32_t wetFor;     // 0 when dry
  uint32_t dryFor;     // 0 when wet or never wet
  uint32_t sinceRain;  // 0 when no rain seen
  uint32_t totalWet;   // includes the current wet period
};


// =============================================================================
//  Global objects and state
// =============================================================================

Adafruit_ADS1115 adc;                                              // ADS1115
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R2, U8X8_PIN_NONE);  // RAK1921, rotated 180 degrees
Adafruit_BME680 airSensor(&Wire);                                  // RAK1906 (BME680)
Adafruit_SHT31 shtSensor(&Wire);                                   // SHT31-D
SFE_UBLOX_GNSS gnss;                                               // GPS

LeafWetness wetness;
RainHistory rainHistory;  // zero-initialized: empty history, first slot starts at power-on
DegreeDays degreeDays;    // zero-initialized: nothing accumulated yet

// Written by the rain gauge interrupt, read with interrupts off (see readRainGauge).
volatile uint32_t tipCount = 0;
volatile uint32_t lastTipTimeMs = 0;
uint32_t tipsAtLastSample = 0;
bool bmeReady = false;      // the BME680 answered at start-up
bool shtReady = false;      // the SHT31 is present and answering
uint32_t shtLastTryMs = 0;  // when we last looked for it
AirReading lastAir = { false, AIR_NONE, NAN, NAN, NAN };
AirSource lastLoggedAirSource = AIR_NONE;  // for noticing a change of sensor
bool oledPresent = false;
bool sdPresentAtStart = false;
bool bluetoothStarted = false;
GpsPosition gpsPosition = { false, 0, 0, 0, 0, 0 };
bool diaryStartupDone = false;  // the start-up block has been written
uint32_t sdRemovedEpoch = 0;    // when the card was taken out (0 = not known)
WetState lastLoggedState = STATE_DRY;
int lastLoggedPeripherals = 0;
uint32_t lastDiaryStatusMs = 0;

// Defined in the diary section further down.
void diaryEvent(const char* format, ...);
void diaryCardReady();
void drawRow(int row, const char* text);
#if ZEPHIRUS_SAMPLER
void samplerStatusText(char* out, size_t outSize, uint32_t nowMs);
#endif
void describePosition(char* out, size_t outSize);
bool gnssReady = false;
bool clockIsSet = false;  // true once the GPS has set the internal clock
uint32_t clockEpoch = 0;  // seconds since 1970 (UTC) at clockSetMs
uint32_t clockSetMs = 0;  // millis() when the clock was last set
bool gnssAsleep = false;
uint32_t gnssWakeMs = 0;         // millis() when the sleeping GPS should wake
uint32_t gnssAwakeSinceMs = 0;   // millis() when the current wake-up began
bool sdCardReady = false;        // a log file is open for appending
bool sdCardInserted = false;     // debounced state of the card-detect switch
bool sdDetectRaw = false;        // latest raw reading of the switch
uint32_t sdDetectChangedMs = 0;  // when the raw reading last changed
uint32_t sdLastTryMs = 0;        // when we last tried to start logging
char logFileName[16] = "";       // chosen at startup by chooseNewLogFileName()
uint32_t lastSampleMs = 0;


// =============================================================================
//  Small helpers
// =============================================================================

uint32_t secondsBetween(uint32_t laterMs, uint32_t earlierMs) {
  return (laterMs - earlierMs) / 1000;  // unsigned math survives millis() rollover
}

// Formats seconds as "45s", "12m 05s", "3h 20m" or "2d 04h".
void formatDuration(uint32_t seconds, char* out, size_t outSize) {
  unsigned long s = seconds;
  if (s >= 86400) snprintf(out, outSize, "%lud %02luh", s / 86400, (s % 86400) / 3600);
  else if (s >= 3600) snprintf(out, outSize, "%luh %02lum", s / 3600, (s % 3600) / 60);
  else if (s >= 60) snprintf(out, outSize, "%lum %02lus", s / 60, s % 60);
  else snprintf(out, outSize, "%lus", s);
}

// Formats GPS time as "2026-10-08,14:03:09" (the CSV date and time columns),
// or just "," when there is no valid time yet.
void formatTimestamp(const UtcTime& t, char* out, size_t outSize) {
  if (!t.valid) {
    snprintf(out, outSize, ",");
    return;
  }
  snprintf(out, outSize, "%04d-%02d-%02d,%02d:%02d:%02d",
           t.year, t.month, t.day, t.hour, t.minute, t.second);
}

// Dew point from temperature and relative humidity (Magnus formula).
float dewPointC(float temperatureC, float humidityPercent) {
  const float A = 17.62f;
  const float B = 243.12f;
  float g = log(humidityPercent / 100.0f) + A * temperatureC / (B + temperatureC);
  return B * g / (A - g);
}

const char* stateName(WetState state) {
  switch (state) {
    case STATE_DEW: return "DEW";
    case STATE_RAIN: return "RAIN";
    case STATE_WET: return "WET";  // wet, but not shaped like dew or heavy rain
    default: return "DRY";
  }
}

const char* airSourceName(AirSource source) {
  return source == AIR_SHT31 ? "SHT31" : source == AIR_BME680 ? "BME680"
                                                              : "none";
}

bool isWet(const LeafWetness& w) {
  return w.wet;
}

// Reports a fatal startup problem forever (the logger is useless without it).
// Shown on the OLED, and on Serial in debug builds.
void haltWithError(const char* message) {
  oled.clearBuffer();
  oled.drawStr(0, 9, message);
  oled.sendBuffer();
  while (true) {
    DEBUG_PRINTLN(message);
    delay(2000);
  }
}


// =============================================================================
//  Sensor reading
// =============================================================================

float readLeafMv() {
  float sum = 0;
  for (int i = 0; i < ADC_AVERAGING_SAMPLES; i++) {
    sum += adc.computeVolts(adc.readADC_SingleEnded(LEAF_ADC_CHANNEL));
  }
  return sum / ADC_AVERAGING_SAMPLES * 1000.0f;
}

// Values a working sensor could plausibly give. Anything else is treated as a fault.
bool airValuesAreSane(float temperatureC, float humidityPercent) {
  bool isNumber = temperatureC == temperatureC && humidityPercent == humidityPercent;  // false for NaN
  return isNumber && temperatureC >= -40 && temperatureC <= 85 && humidityPercent >= 0 && humidityPercent <= 100.5;
}

// Reads the SHT31 if it is there and working, otherwise the BME680.
AirReading readAir(uint32_t nowMs) {
  AirReading air = { false, AIR_NONE, NAN, NAN, NAN };

  // A missing SHT31 is looked for again from time to time, so one that was
  // plugged in later, or that recovered, is picked up without a restart.
  if (!shtReady && nowMs - shtLastTryMs >= SHT_RETRY_MS) {
    shtLastTryMs = nowMs;
    shtReady = shtSensor.begin(SHT31_I2C_ADDRESS);
  }

  if (shtReady) {
    float t = shtSensor.readTemperature();
    float rh = shtSensor.readHumidity();
    if (airValuesAreSane(t, rh)) {
      air.valid = true;
      air.source = AIR_SHT31;
      air.temperatureC = t;
      air.humidityPercent = rh;
    } else {
      shtReady = false;  // stopped answering: use the BME680 for now
      shtLastTryMs = nowMs;
    }
  }

  if (!air.valid && bmeReady && airSensor.performReading() && airValuesAreSane(airSensor.temperature, airSensor.humidity)) {
    air.valid = true;
    air.source = AIR_BME680;
    air.temperatureC = airSensor.temperature;
    air.humidityPercent = airSensor.humidity;
  }

  if (air.valid) air.dewPointC = dewPointC(air.temperatureC, air.humidityPercent);
  return air;
}

// Runs on every closure of the rain gauge switch. Keep it short: no Serial here.
void IRAM_ATTR onRainGaugeTip() {
  uint32_t nowMs = millis();
  bool isBounce = tipCount > 0 && (nowMs - lastTipTimeMs) < TIP_DEBOUNCE_MS;
  if (isBounce) return;

  tipCount++;
  lastTipTimeMs = nowMs;
}

RainGauge readRainGauge() {
  noInterrupts();  // so a tip can't land between the two reads
  uint32_t total = tipCount;
  uint32_t last = lastTipTimeMs;
  interrupts();

  RainGauge g;
  g.tipsTotal = total;
  g.tipsNow = total - tipsAtLastSample;
  g.everTipped = total > 0;
  g.lastTipMs = last;
  tipsAtLastSample = total;
  return g;
}

float rainfallMm(const RainGauge& g) {
  return g.tipsTotal * RAIN_GAUGE_MM_PER_TIP;
}

// Days since 1970-01-01 for a calendar date (standard civil-date arithmetic).
int32_t daysFromDate(int y, int m, int d) {
  y -= (m <= 2);
  int32_t era = (y >= 0 ? y : y - 399) / 400;
  int32_t yoe = y - era * 400;
  int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// The reverse of daysFromDate().
void dateFromDays(int32_t z, int& y, int& m, int& d) {
  z += 719468;
  int32_t era = (z >= 0 ? z : z - 146096) / 146097;
  int32_t doe = z - era * 146097;
  int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int32_t mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp + (mp < 10 ? 3 : -9);
  y = yoe + era * 400 + (m <= 2);
}

// Seconds since 1970 according to the internal clock (valid once clockIsSet).
uint32_t clockNowEpoch() {
  return clockEpoch + (millis() - clockSetMs) / 1000;
}

UtcTime utcFromEpoch(uint32_t epoch) {
  UtcTime t = { false, 0, 0, 0, 0, 0, 0 };
  uint32_t secondOfDay = epoch % 86400;
  dateFromDays(epoch / 86400, t.year, t.month, t.day);
  t.valid = true;
  t.hour = secondOfDay / 3600;
  t.minute = (secondOfDay % 3600) / 60;
  t.second = secondOfDay % 60;
  return t;
}

UtcTime readUtcTime() {
  if (!clockIsSet) return { false, 0, 0, 0, 0, 0, 0 };
  return utcFromEpoch(clockNowEpoch());
}


// =============================================================================
//  Wetness tracking
// =============================================================================

void markRain(LeafWetness& w, uint32_t nowMs) {
  w.everRained = true;
  w.rainThisWet = true;
  w.lastRainMs = nowMs;
}

// The wet period is back-dated to when the signal began to leave the baseline,
// which is earlier than when it crossed WET_ON_MV.
void startWetPeriod(LeafWetness& w, uint32_t startMs) {
  w.wet = true;
  w.everWet = true;
  w.wetStartMs = startMs;
  w.rainThisWet = false;
}

void endWetPeriod(LeafWetness& w, float leafMv, uint32_t nowMs) {
  w.totalWetMs += nowMs - w.wetStartMs;
  w.lastWetEndMs = nowMs;
  w.wet = false;
  w.baselineMv = leafMv;  // re-learn the dry level from where it settled
}

// Stores the reading and returns how much it changed over the window.
float updateRise(LeafWetness& w, float leafMv) {
  float oldest = w.history[w.historyNext];
  w.history[w.historyNext] = leafMv;
  w.historyNext = (w.historyNext + 1) % RISE_WINDOW_SAMPLES;
  return leafMv - oldest;
}

bool rainIsActive(const LeafWetness& w, uint32_t nowMs) {
  return w.everRained && (nowMs - w.lastRainMs) < RAIN_HOLD_MS;
}

// How much the reading has been zig-zagging over the last minute: the distance
// it traveled minus its net change, averaged per sample. Drops landing and
// running off make it jump up and down, which gives 0.3 mV or more in rain.
// A smooth rise or fall, such as a leaf drying, travels exactly as far as its
// net change, so it scores zero however fast it moves. The window is short on
// purpose: a longer one would keep reporting rain for minutes after it stopped.
float windowActivity(const LeafWetness& w) {
  int newest = (w.historyNext + RISE_WINDOW_SAMPLES - 1) % RISE_WINDOW_SAMPLES;
  float traveled = 0;
  for (int i = 0; i < ZIGZAG_SAMPLES - 1; i++) {
    float later = w.history[(newest - i + RISE_WINDOW_SAMPLES) % RISE_WINDOW_SAMPLES];
    float earlier = w.history[(newest - i - 1 + RISE_WINDOW_SAMPLES) % RISE_WINDOW_SAMPLES];
    traveled += fabs(later - earlier);
  }
  float first = w.history[(newest - (ZIGZAG_SAMPLES - 1) + RISE_WINDOW_SAMPLES) % RISE_WINDOW_SAMPLES];
  return (traveled - fabs(w.history[newest] - first)) / (ZIGZAG_SAMPLES - 1);
}

WetState chooseState(const LeafWetness& w, uint32_t nowMs) {
  if (!w.wet) return STATE_DRY;
  if (rainIsActive(w, nowMs)) return STATE_RAIN;
  if (w.rainThisWet) return STATE_WET;
  return STATE_DEW;
}

// Handles one reading (and the gauge tips since the last one).
void addSample(LeafWetness& w, float leafMv, uint32_t tipsNow, uint32_t nowMs) {
  // Rate test: is water arriving?
  w.riseMv = updateRise(w, leafMv);
  w.activityMv = windowActivity(w);
  bool leafSaysRain = w.riseMv >= RAIN_RISE_MV || w.activityMv >= RAIN_ACTIVITY_MV;
  w.rainSignal = (leafSaysRain ? 1 : 0) | (tipsNow > 0 ? 2 : 0);
  if (w.rainSignal) markRain(w, nowMs);

  // Level test: is the leaf wet?
  float aboveMv = leafMv - w.baselineMv;
  if (!w.wet) {
    if (aboveMv < WET_START_MV) w.lastNearBaseMs = nowMs;
    if (aboveMv >= WET_ON_MV) {
      startWetPeriod(w, w.lastNearBaseMs);
      if (w.rainSignal) w.rainThisWet = true;
    } else if (fabs(aboveMv) < BASELINE_FOLLOW_MV && !rainIsActive(w, nowMs)) {
      w.baselineMv += BASELINE_SMOOTHING * aboveMv;  // follow slow drift while dry, never during rain
    }
  } else {
    if (leafMv < w.baselineMv) w.baselineMv = leafMv;  // only matters after a wet boot
    if (aboveMv < WET_OFF_MV) endWetPeriod(w, leafMv, nowMs);
  }

  w.state = chooseState(w, nowMs);
}

// First reading after power-up: use it as the baseline, unless the leaf is
// already clearly wet, in which case fall back to a typical dry level. The cause
// of that wetness is unknown, so it is labeled WET rather than DEW.
void initializeWetness(LeafWetness& w, float firstMv, uint32_t nowMs) {
  for (int i = 0; i < RISE_WINDOW_SAMPLES; i++) w.history[i] = firstMv;
  w.baselineMv = firstMv;
  w.lastNearBaseMs = nowMs;

  if (firstMv - DRY_FALLBACK_MV >= WET_ON_MV) {
    w.baselineMv = DRY_FALLBACK_MV;
    startWetPeriod(w, nowMs);
    w.rainThisWet = true;
    w.state = STATE_WET;
  }
}

Durations computeDurations(const LeafWetness& w, uint32_t nowMs) {
  Durations d;
  d.wetFor = isWet(w) ? secondsBetween(nowMs, w.wetStartMs) : 0;
  d.dryFor = (!isWet(w) && w.everWet) ? secondsBetween(nowMs, w.lastWetEndMs) : 0;
  d.sinceRain = w.everRained ? secondsBetween(nowMs, w.lastRainMs) : 0;

  uint32_t currentWetMs = isWet(w) ? (nowMs - w.wetStartMs) : 0;
  d.totalWet = (w.totalWetMs + currentWetMs) / 1000;
  return d;
}

// Adds the latest tips to the current hour, moving on to a fresh slot (and
// forgetting the oldest hour) each time an hour passes.
void updateRainHistory(RainHistory& h, uint32_t tipsNow, uint32_t nowMs) {
  const uint32_t HOUR_MS = 3600000UL;
  while (nowMs - h.slotStartMs >= HOUR_MS) {
    h.currentSlot = (h.currentSlot + 1) % RAIN_HISTORY_HOURS;
    h.tipsPerSlot[h.currentSlot] = 0;
    h.slotStartMs += HOUR_MS;
  }
  h.tipsPerSlot[h.currentSlot] += tipsNow;
}

// Adds the heat since the previous sample: degrees above the base, times the
// time elapsed in days. Integrating every sample needs no daily minimum and
// maximum, and no day boundary. Samples without a valid temperature add nothing.
void addDegreeDays(DegreeDays& dd, const AirReading& air, uint32_t nowMs) {
  const double MS_PER_DAY = 86400000.0;
  if (dd.started && air.valid && air.temperatureC > DEGREE_DAY_BASE_C) {
    dd.total += (air.temperatureC - DEGREE_DAY_BASE_C) * (nowMs - dd.lastMs) / MS_PER_DAY;
  }
  dd.lastMs = nowMs;
  dd.started = true;
}

float rainLast24hMm(const RainHistory& h) {
  uint32_t tips = 0;
  for (int i = 0; i < RAIN_HISTORY_HOURS; i++) tips += h.tipsPerSlot[i];
  return tips * RAIN_GAUGE_MM_PER_TIP;
}

// Seconds since the last rain signal (leaf or gauge), or -1 if none since power-on.
long secondsSinceLastRain(const LeafWetness& w, uint32_t nowMs) {
  if (!w.everRained) return -1;
  return (long)((nowMs - w.lastRainMs) / 1000);
}


// =============================================================================
//  Bluetooth (BOARD DIFFERENCES: the two stacks work differently)
// =============================================================================
//
// The rest of the sketch only uses these four functions:
//   startBluetooth()              start scanning for peripherals
//   maintainBluetooth()           called every loop
//   connectedPeripheralCount()    how many peripherals are connected
//   broadcastToPeripherals(msg)   send one line to each of them
//
// In the ZEPHIRuS sampler build (ZEPHIRUS_SAMPLER 1) none of this is built: the four
// functions are empty and no Bluetooth library is needed.

#if !USE_BLUETOOTH

int connectedPeripheralCount() {
  return 0;
}
void maintainBluetooth() {}
void broadcastToPeripherals(const char*) {}
void startBluetooth() {}

#elif defined(BOARD_RAK3312)

// ---- RAK3312: NimBLE-Arduino 2.x ----
// Unlike the nRF52 stack, NimBLE connects from our own code, not from inside the
// scan callback, so a connection attempt (up to 5 s) happens in maintainBluetooth().

const char* UART_SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";  // Nordic UART
const char* UART_RX_UUID = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";       // we write here

#if defined(CONFIG_BT_NIMBLE_MAX_CONNECTIONS)
const int PERIPHERAL_SLOTS = MAX_PERIPHERALS < CONFIG_BT_NIMBLE_MAX_CONNECTIONS
                               ? MAX_PERIPHERALS
                               : CONFIG_BT_NIMBLE_MAX_CONNECTIONS;
#else
const int PERIPHERAL_SLOTS = MAX_PERIPHERALS;
#endif

bool bleScanningDone = false;  // the scan time is up: no more scanning until a restart
uint32_t bleScanStartMs = 0;
NimBLEClient* peripheralClient[MAX_PERIPHERALS];  // one per slot, created when first needed
NimBLEAddress uartCandidate;                      // a device found by the scan...
volatile bool uartCandidateFound = false;         // ...waiting for maintainBluetooth() to connect

int connectedPeripheralCount() {
  int count = 0;
  for (int i = 0; i < PERIPHERAL_SLOTS; i++) {
    if (peripheralClient[i] && peripheralClient[i]->isConnected()) count++;
  }
  return count;
}

NimBLERemoteCharacteristic* uartRxCharacteristic(NimBLEClient* client) {
  NimBLERemoteService* service = client->getService(UART_SERVICE_UUID);
  return service ? service->getCharacteristic(UART_RX_UUID) : nullptr;
}

// Remembers the first device that offers the UART service, then stops the scan.
class UartScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    bool hasRoom = connectedPeripheralCount() < PERIPHERAL_SLOTS;
    if (!uartCandidateFound && hasRoom && device->isAdvertisingService(NimBLEUUID(UART_SERVICE_UUID))) {
      uartCandidate = device->getAddress();
      uartCandidateFound = true;
      NimBLEDevice::getScan()->stop();
    }
  }
} uartScanCallbacks;

void connectToCandidate() {
  for (int i = 0; i < PERIPHERAL_SLOTS; i++) {
    if (peripheralClient[i] && peripheralClient[i]->isConnected()) continue;  // slot in use
    if (!peripheralClient[i]) peripheralClient[i] = NimBLEDevice::createClient();

    NimBLEClient* client = peripheralClient[i];
    client->setConnectTimeout(5000);  // milliseconds
    if (client->connect(uartCandidate) && uartRxCharacteristic(client)) {
      DEBUG_PRINTLN("# BLE peripheral connected");
    } else {
      client->disconnect();  // no usable UART service: let go
      DEBUG_PRINTLN("# BLE connection failed");
    }
    return;
  }
}

void maintainBluetooth() {
  if (uartCandidateFound) {
    uartCandidateFound = false;
    connectToCandidate();
  }
  if (bleScanningDone) return;

  // Scanning keeps the radio busy, so it stops for good after BLE_SCAN_MINUTES.
  NimBLEScan* scan = NimBLEDevice::getScan();
  bool timeIsUp = BLE_SCAN_MINUTES > 0 && millis() - bleScanStartMs >= BLE_SCAN_MINUTES * 60UL * 1000UL;
  if (timeIsUp) {
    scan->stop();
    bleScanningDone = true;
    DEBUG_PRINTLN("# BLE scanning stopped");
    diaryEvent("Bluetooth scanning stopped after %lu minutes to save battery. %d receiver(s) connected. "
               "A receiver that disconnects now will not be found again until the monitor restarts.",
               (unsigned long)BLE_SCAN_MINUTES, connectedPeripheralCount());
    return;
  }

  // Scan whenever there is room for another peripheral (also after one drops out).
  if (connectedPeripheralCount() < PERIPHERAL_SLOTS && !scan->isScanning()) {
    scan->start(0, false);  // 0 = scan until stopped
  }
}

void broadcastToPeripherals(const char* message) {
  char line[40];
  int length = snprintf(line, sizeof line, "%s\r\n", message);  // same line ending as the RAK4631

  for (int i = 0; i < PERIPHERAL_SLOTS; i++) {
    if (!peripheralClient[i] || !peripheralClient[i]->isConnected()) continue;
    NimBLERemoteCharacteristic* rx = uartRxCharacteristic(peripheralClient[i]);
    if (rx) rx->writeValue((const uint8_t*)line, length, !rx->canWriteNoResponse());
  }
}

void startBluetooth() {
  bluetoothStarted = true;
  NimBLEDevice::init("");     // a central: we do not advertise
  NimBLEDevice::setPower(8);  // dBm

  if (PERIPHERAL_SLOTS < MAX_PERIPHERALS) {
    DEBUG_PRINTLN("# NimBLE is limited to fewer connections: raise CONFIG_BT_NIMBLE_MAX_CONNECTIONS in nimconfig.h");
  }

  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(&uartScanCallbacks, false);
  scan->setActiveScan(false);
  scan->setInterval(100);  // milliseconds: scan 50 ms of every 100 ms
  scan->setWindow(50);
  bleScanStartMs = millis();
  scan->start(0, false);
}

#else

// ---- RAK4631: Bluefruit (nRF52840) ----

BLEClientUart peripheralUart[MAX_PERIPHERALS];  // one per connected peripheral

int connectedPeripheralCount() {
  return (int)Bluefruit.Central.connected();
}

// Called for every advertising packet seen while scanning. Connects to devices
// that offer the Nordic UART service, until MAX_PERIPHERALS are connected.
void onScanReport(ble_gap_evt_adv_report_t* report) {
  bool hasRoom = Bluefruit.Central.connected() < MAX_PERIPHERALS;
  bool offersUart = Bluefruit.Scanner.checkReportForService(report, peripheralUart[0]);
  if (hasRoom && offersUart) Bluefruit.Central.connect(report);
  else Bluefruit.Scanner.resume();
}

// Connection handles count from 0, so a handle doubles as the slot number.
void onPeripheralConnect(uint16_t connHandle) {
  bool slotOk = connHandle < MAX_PERIPHERALS;
  if (!slotOk || !peripheralUart[connHandle].discover(connHandle)) {
    Bluefruit.disconnect(connHandle);  // no usable UART service: let go
    return;
  }
  DEBUG_PRINTLN("# BLE peripheral connected");
  if (Bluefruit.Central.connected() < MAX_PERIPHERALS) Bluefruit.Scanner.start(0);  // look for more
}

void onPeripheralDisconnect(uint16_t connHandle, uint8_t reason) {
  (void)connHandle;
  (void)reason;
  DEBUG_PRINTLN("# BLE peripheral disconnected");  // the scanner restarts itself
}

void maintainBluetooth() {
  // Nothing to do: the Bluefruit stack reconnects and rescans by itself.
}

void broadcastToPeripherals(const char* message) {
  for (int i = 0; i < MAX_PERIPHERALS; i++) {
    if (peripheralUart[i].discovered()) peripheralUart[i].println(message);
  }
}

void startBluetooth() {
  // 0 peripheral connections (we do not advertise), MAX_PERIPHERALS central ones.
  if (!Bluefruit.begin(0, MAX_PERIPHERALS)) {
    DEBUG_PRINTLN("# Bluetooth failed to start");
    return;
  }
  bluetoothStarted = true;
  Bluefruit.setTxPower(8);

  for (int i = 0; i < MAX_PERIPHERALS; i++) peripheralUart[i].begin();
  Bluefruit.Central.setConnectCallback(onPeripheralConnect);
  Bluefruit.Central.setDisconnectCallback(onPeripheralDisconnect);

  Bluefruit.Scanner.setRxCallback(onScanReport);
  Bluefruit.Scanner.restartOnDisconnect(true);
  Bluefruit.Scanner.setInterval(160, 80);  // units of 0.625 ms: scan 50 ms of every 100 ms
  Bluefruit.Scanner.useActiveScan(false);
  Bluefruit.Scanner.start(0);  // scan forever
}

#endif


// =============================================================================
//  Logging (Serial + SD card)
// =============================================================================

// mv = leaf reading now. above_base_mv = mv minus the dry baseline.
// rise10m_mv = change over the last 10 minutes. activity_mv =
// zig-zag over the last minute (see windowActivity). rain_sig: 0 none, 1 leaf,
// 2 gauge tip, 3 both. tips = gauge tips since the previous row; tips_total and
// rain_mm count from power-on. air_sensor says where temp_c and rh_pct came
// from: SHT31, BME680 (fallback) or none.
const char* CSV_HEADER =
  "date,time,uptime_s,mv,state,baseline_mv,above_base_mv,rise10m_mv,activity_mv,rain_sig,"
  "wet_dur_s,since_wet_s,since_rain_s,wet_total_s,temp_c,rh_pct,dewpt_c,"
  "tips,tips_total,rain_mm,since_tip_s,degree_days,air_sensor";

void formatCsvRow(char* out, size_t outSize, uint32_t nowMs, const UtcTime& utc,
                  float leafMv, const LeafWetness& w, const AirReading& air,
                  const Durations& d, const RainGauge& gauge, double degreeDaysTotal) {
  char timestamp[24];
  formatTimestamp(utc, timestamp, sizeof timestamp);
  unsigned long sinceTip = gauge.everTipped ? secondsBetween(nowMs, gauge.lastTipMs) : 0;

  snprintf(out, outSize,
           "%s,%lu,%.1f,%s,%.1f,%.1f,%.1f,%.2f,%u,%lu,%lu,%lu,%lu,%.1f,%.1f,%.1f,%lu,%lu,%.1f,%lu,%.2f,%s",
           timestamp, (unsigned long)(nowMs / 1000),
           leafMv, stateName(w.state), w.baselineMv, leafMv - w.baselineMv, w.riseMv, w.activityMv,
           (unsigned)w.rainSignal,
           (unsigned long)d.wetFor, (unsigned long)d.dryFor,
           (unsigned long)d.sinceRain, (unsigned long)d.totalWet,
           air.temperatureC, air.humidityPercent, air.dewPointC,
           (unsigned long)gauge.tipsNow, (unsigned long)gauge.tipsTotal,
           rainfallMm(gauge), sinceTip, degreeDaysTotal, airSourceName(air.source));
}

// "raining,rain_24h_mm,seconds_since_last_rain", e.g. "0,2.5,7200".
void formatBroadcast(char* out, size_t outSize, const LeafWetness& w,
                     const RainHistory& h, uint32_t nowMs) {
  snprintf(out, outSize, "%d,%.1f,%ld",
           w.state == STATE_RAIN ? 1 : 0,
           rainLast24hMm(h),
           secondsSinceLastRain(w, nowMs));
}

// Sends the line to every peripheral that is connected and has the UART service.

// Opens and closes the file on every write so a power cut can't corrupt it.
bool appendToFile(const char* name, const char* line) {
  File file = SD.open(name, LOG_OPEN_MODE);  // opens for appending
  if (!file) return false;
  file.println(line);
  file.close();
  return true;
}

bool appendToLogFile(const char* line) {
  return appendToFile(logFileName, line);
}

void logLine(const char* line) {
  DEBUG_PRINTLN(line);

  if (sdCardReady && !appendToLogFile(line)) {
    sdCardReady = false;
    DEBUG_PRINTLN("# SD write failed");
  }
}


// =============================================================================
//  Diary file (RAINLOG.TXT): plain-language notes for people, not for programs
// =============================================================================

void formatReadableTime(const UtcTime& t, char* out, size_t outSize) {
  if (!t.valid) {
    snprintf(out, outSize, "time not known");
    return;
  }
  snprintf(out, outSize, "%04d-%02d-%02d %02d:%02d:%02d UTC",
           t.year, t.month, t.day, t.hour, t.minute, t.second);
}

// Adds one line to the diary (and echoes it on Serial in debug builds).
// Does nothing to the file while there is no card.
void diaryLine(const char* format, ...) {
  char line[420];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof line, format, args);
  va_end(args);

  DEBUG_PRINT("# diary: ");
  DEBUG_PRINTLN(line);
  if (!sdCardReady) return;

  File file = SD.open(NOTES_FILE, LOG_OPEN_MODE);
  if (!file) return;
  file.println(line);
  file.close();
}

// A diary line that starts with the time: "[2026-12-01 08:12:44 UTC] ..."
void diaryEvent(const char* format, ...) {
  char message[360];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof message, format, args);
  va_end(args);

  char when[32];
  formatReadableTime(readUtcTime(), when, sizeof when);
  diaryLine("[%s] %s", when, message);
}

// e.g. "38.40123 N, 122.81234 W, 85 m above sea level, accurate to about 3 m"
void describePosition(char* out, size_t outSize) {
  if (!gpsPosition.valid) {
    snprintf(out, outSize, "not available (the GPS has not reported a position)");
    return;
  }
  double lat = gpsPosition.latitudeE7 / 1e7;
  double lon = gpsPosition.longitudeE7 / 1e7;
  snprintf(out, outSize, "%.5f %c, %.5f %c, %ld m above sea level, accurate to about %lu m",
           fabs(lat), lat >= 0 ? 'N' : 'S', fabs(lon), lon >= 0 ? 'E' : 'W',
           (long)(gpsPosition.altitudeMm / 1000), (unsigned long)((gpsPosition.accuracyMm + 500) / 1000));
}

bool i2cDevicePresent(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

// Best guess at why the processor started (not every board can tell).
const char* restartReason() {
#if defined(BOARD_RAK3312)
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power was switched on or reconnected";
    case ESP_RST_BROWNOUT: return "the power dipped too low (weak battery or supply?)";
    case ESP_RST_SW: return "the software restarted itself";
    case ESP_RST_PANIC: return "the software crashed";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "the watchdog timer reset it (the software hung)";
    case ESP_RST_EXT: return "the reset button was pressed";
    default: return "unknown";
  }
#else
  uint32_t reasons = NRF_POWER->RESETREAS;
  NRF_POWER->RESETREAS = reasons;  // clear it for next time
  if (reasons == 0) return "power was switched on or reconnected";
  if (reasons & POWER_RESETREAS_DOG_Msk) return "the watchdog timer reset it (the software hung)";
  if (reasons & POWER_RESETREAS_LOCKUP_Msk) return "the software crashed";
  if (reasons & POWER_RESETREAS_SREQ_Msk) return "the software restarted itself";
  if (reasons & POWER_RESETREAS_RESETPIN_Msk) return "the reset button was pressed";
  return "unknown";
#endif
}

const char* stateMeaning(WetState state) {
  switch (state) {
    case STATE_RAIN: return "rain is falling, or fell very recently";
    case STATE_WET: return "the leaf is still wet; it rained earlier, but not recently";
    case STATE_DEW: return "the leaf is wet but no rain was detected (dew or fog)";
    default: return "the leaf is dry";
  }
}

void describeAirSensor(const AirReading& air, char* out, size_t outSize) {
  if (!air.valid) {
    snprintf(out, outSize, "none: no air sensor is answering");
  } else if (air.source == AIR_SHT31) {
    snprintf(out, outSize, "SHT31 (the shielded sensor): %.1f C, %.0f %% humidity", air.temperatureC, air.humidityPercent);
  } else {
    snprintf(out, outSize, "BME680 (inside the box, so less accurate): %.1f C, %.0f %% humidity", air.temperatureC, air.humidityPercent);
  }
}

// Written once, the first time a card is ready after the monitor starts.
void writeStartupBlock() {
  char text[200];
  uint32_t bootEpoch = clockNowEpoch() - millis() / 1000;

  if (!SD.exists(NOTES_FILE)) {
    diaryLine("RAIN MONITOR DIARY");
    diaryLine("This is a plain-text diary kept by the Rain Monitor. An entry is added every");
    diaryLine("time the monitor starts, a short note about once an hour, and a line whenever");
    diaryLine("something notable happens (rain starts or stops, a sensor stops answering, the");
    diaryLine("memory card is taken out). It is never erased.");
    diaryLine("All times are UTC (\"Greenwich time\"), not local time.");
    diaryLine("The measurements themselves, one row every %lu seconds, are in the numbered",
              (unsigned long)(SAMPLE_INTERVAL_MS / 1000));
    diaryLine("RAINnnnn.CSV files. Each start-up entry below says which CSV file it is writing.");
    diaryLine("The CSV files open in Excel or in the Rain Monitor Viewer program.");
  }

  formatReadableTime(utcFromEpoch(bootEpoch), text, sizeof text);
  diaryLine("");
  diaryLine("==================================================================");
  diaryLine("RAIN MONITOR STARTED");
  diaryLine("  Started              : %s", text);
  diaryLine("  Why it started       : %s", restartReason());
  diaryLine("  Program              : %s for the %s, built %s %s", FIRMWARE_NAME,
#if defined(BOARD_RAK3312)
            "RAK3312",
#else
            "RAK4631",
#endif
            __DATE__, __TIME__);
  diaryLine("  Measurements go to   : %s  (one row every %lu seconds)", logFileName + 1,
            (unsigned long)(SAMPLE_INTERVAL_MS / 1000));
  if (!sdPresentAtStart) {
    diaryLine("  NOTE: no memory card was in at start-up. This entry was written when a card");
    diaryLine("        was inserted, so the status below is as of that moment.");
  }

  describePosition(text, sizeof text);
  diaryLine("  Location (GPS)       : %s", text);
  if (gpsPosition.valid) {
    diaryLine("                         %u satellites. Map: https://maps.google.com/?q=%.5f,%.5f",
              (unsigned)gpsPosition.satellites, gpsPosition.latitudeE7 / 1e7, gpsPosition.longitudeE7 / 1e7);
  }

  diaryLine("  Sensors:");
  diaryLine("    Leaf wetness       : working (reading %.0f mV)", readLeafMv());
  describeAirSensor(lastAir, text, sizeof text);
  diaryLine("    Air sensor in use  : %s", text);
  diaryLine("    SHT31 (shielded)   : %s", shtReady ? "working" : bmeReady ? "not found; the BME680 is covering for it"
                                                                           : "not found");
  diaryLine("    BME680 (in box)    : %s", bmeReady ? "working" : "not found");
  diaryLine("    Rain gauge         : %lu tips counted so far", (unsigned long)tipCount);
  diaryLine("    GPS                : working");
  diaryLine("    Display            : %s", oledPresent ? "detected" : "NOT detected");
  diaryLine("    Memory card        : working");
#if USE_BLUETOOTH
  diaryLine("    Bluetooth          : %s", bluetoothStarted ? "scanning for receivers" : "FAILED to start");
#else
  diaryLine("    Bluetooth          : not included in this build (ZEPHIRuS sampler)");
#endif
#if ZEPHIRUS_SAMPLER
  diaryLine("    Samplers           : 2 fan motors, switched off (fan 1 on pin %d, fan 2 on pin %d).", SAMPLER_PINS[0], SAMPLER_PINS[1]);
  diaryLine("                         Only one fan runs at a time; they take turns, one per rain.");
#endif
  diaryLine("  Settings:");
#if defined(BOARD_RAK3312)
  diaryLine("    Wi-Fi / web page   : off at start-up; the user button turns it on (it switches itself off");
  diaryLine("                         after %lu minutes without use).", (unsigned long)WIFI_AUTO_OFF_MINUTES);
#if USE_BLUETOOTH
  diaryLine("    Bluetooth scanning : for the first %lu minutes after start-up only, to save battery.",
            (unsigned long)BLE_SCAN_MINUTES);
#endif
#endif
#if ZEPHIRUS_SAMPLER
  diaryLine("    Samplers start     : (the next fan in turn) when it is not raining, at least %.1f mm of rain fell in the last 24 hours,",
            SAMPLER_MIN_RAIN_24H_MM);
  diaryLine("                         at least %lu minutes have passed since the last rain, and the air is above",
            (unsigned long)SAMPLER_MIN_DRY_MINUTES);
  diaryLine("                         freezing (%.1f C by the BME680 in the box, which reads warm).",
            SAMPLER_FREEZING_C + SAMPLER_BME_BUFFER_C);
  diaryLine("    Samplers stop      : after %lu minutes of running, if it starts to rain, or if the air",
            (unsigned long)SAMPLER_MAX_RUN_MINUTES);
  diaryLine("                         temperature reaches freezing or cannot be read.");
  diaryLine("    Sampler log        : SAMPnnnn.CSV, with the same number as the RAIN file");
#endif
  diaryLine("    Rain counts as \"active\" for %lu minutes after the last rain signal.",
            (unsigned long)(RAIN_HOLD_MS / 60000));
  diaryLine("==================================================================");
}

// Called whenever a log file has been started on a card.
void diaryCardReady() {
  if (!diaryStartupDone) {
    diaryStartupDone = true;
    writeStartupBlock();
    return;
  }
  if (sdRemovedEpoch != 0) {
    char removedAt[32];
    formatReadableTime(utcFromEpoch(sdRemovedEpoch), removedAt, sizeof removedAt);
    diaryEvent("Memory card put back (it was taken out at %s). Measurements now go to %s. "
               "Rows taken while it was out were not saved.",
               removedAt, logFileName + 1);
    sdRemovedEpoch = 0;
  } else {
    diaryEvent("Memory card started again. Measurements now go to %s.", logFileName + 1);
  }
}

// Called after every sample: notes anything that changed, plus an hourly summary.
void updateDiary(float leafMv, const AirReading& air, uint32_t nowMs) {
  if (air.source != lastLoggedAirSource) {
    char text[120];
    describeAirSensor(air, text, sizeof text);
    diaryEvent("Air sensor changed. Now using: %s.", text);
    lastLoggedAirSource = air.source;
  }

  if (wetness.state != lastLoggedState) {
    diaryEvent("Leaf state changed from %s to %s: %s.",
               stateName(lastLoggedState), stateName(wetness.state), stateMeaning(wetness.state));
    lastLoggedState = wetness.state;
  }

#if USE_BLUETOOTH
  int peripherals = connectedPeripheralCount();
  if (peripherals != lastLoggedPeripherals) {
    diaryEvent("Bluetooth receivers connected: %d (was %d).", peripherals, lastLoggedPeripherals);
    lastLoggedPeripherals = peripherals;
  }
#endif

  if (nowMs - lastDiaryStatusMs >= NOTES_STATUS_MINUTES * 60UL * 1000UL) {
    lastDiaryStatusMs = nowMs;
    char since[16], running[16], airText[120], lastRain[40], extra[140];
    formatDuration(nowMs / 1000, running, sizeof running);
    if (wetness.everRained) {
      formatDuration(secondsSinceLastRain(wetness, nowMs), since, sizeof since);
      snprintf(lastRain, sizeof lastRain, "%s ago", since);
    } else {
      snprintf(lastRain, sizeof lastRain, "none seen since start-up");
    }
    if (air.valid) snprintf(airText, sizeof airText, "air %.1f C, %.0f %% (%s)", air.temperatureC, air.humidityPercent, airSourceName(air.source));
    else snprintf(airText, sizeof airText, "no air reading");
#if ZEPHIRUS_SAMPLER
    samplerStatusText(extra, sizeof extra, nowMs);
#else
    snprintf(extra, sizeof extra, "receivers connected %d", connectedPeripheralCount());
#endif
    diaryEvent("Hourly check: leaf %s (%.0f mV); %s; rain in last 24 h %.1f mm; last rain: %s; "
               "%s; running for %s.",
               stateName(wetness.state), leafMv, airText, rainLast24hMm(rainHistory), lastRain,
               extra, running);
  }
}


// =============================================================================
//  Wi-Fi and web server (BOARD DIFFERENCES: RAK3312 only)
// =============================================================================
//
// The rest of the sketch only uses these:
//   maintainWifi()   called every loop: reads the button, serves web pages
//   wifiIsOn()       true while the network is up
//   wifiName         the network name, shown on the display

#if defined(BOARD_RAK3312)

WebServer webServer(80);
bool wifiOn = false;
bool wifiStopRequested = false;  // set by the web page's shut-down button
uint32_t wifiLastActivityMs = 0;
char wifiName[24] = "";
bool buttonRaw = false;  // debouncing of the Wi-Fi button
bool buttonStable = false;
uint32_t buttonChangedMs = 0;

bool wifiIsOn() {
  return wifiOn;
}

// Only the data files can be downloaded, never anything else on the card.
bool isDownloadableName(const char* name) {
  size_t length = strlen(name);
  if (length < 9 || length > 20 || strncasecmp(name, "RAIN", 4) != 0) return false;
  if (strchr(name, '/') || strchr(name, '\\') || strstr(name, "..")) return false;
  return strcasecmp(name + length - 4, ".CSV") == 0 || strcasecmp(name + length - 4, ".TXT") == 0;
}

void formatFileSize(size_t bytes, char* out, size_t outSize) {
  if (bytes >= 1024UL * 1024) snprintf(out, outSize, "%.1f MB", bytes / 1048576.0);
  else snprintf(out, outSize, "%u KB", (unsigned)((bytes + 1023) / 1024));
}

void sendFileRow(const char* name, size_t bytes) {
  char size[16], row[200];
  formatFileSize(bytes, size, sizeof size);
  snprintf(row, sizeof row, "<tr><td><a href=\"/download?file=%s\">%s</a></td><td>%s</td></tr>", name, name, size);
  webServer.sendContent(row);
}

void handleRoot() {
  wifiLastActivityMs = millis();
  char text[160], when[32];

  webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
  webServer.send(200, "text/html", "");
  webServer.sendContent(
    "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Rain Monitor</title><style>"
    "body{font-family:sans-serif;max-width:40em;margin:1em auto;padding:0 1em;line-height:1.4}"
    "td{padding:.2em 1em .2em 0}button{font-size:1em;padding:.6em 1em}.note{color:#555;font-size:.9em}"
    "</style></head><body><h1>Rain Monitor</h1>");

  // Where things stand right now
  uint32_t nowMs = millis();
  formatReadableTime(readUtcTime(), when, sizeof when);
  snprintf(text, sizeof text, "<p>%s<br>Leaf: <b>%s</b>", when, stateName(wetness.state));
  webServer.sendContent(text);
  if (lastAir.valid) {
    snprintf(text, sizeof text, "<br>Air: %.1f &deg;C, %.0f %% humidity (%s sensor)",
             lastAir.temperatureC, lastAir.humidityPercent, airSourceName(lastAir.source));
    webServer.sendContent(text);
  }
  snprintf(text, sizeof text, "<br>Rain in the last 24 hours: %.1f mm", rainLast24hMm(rainHistory));
  webServer.sendContent(text);
  if (wetness.everRained) {
    char since[16];
    formatDuration(secondsSinceLastRain(wetness, nowMs), since, sizeof since);
    snprintf(text, sizeof text, "<br>Last rain: %s ago</p>", since);
  } else {
    snprintf(text, sizeof text, "<br>Last rain: none seen since start-up</p>");
  }
  webServer.sendContent(text);

  // The files on the card
  webServer.sendContent("<h2>Data files</h2>");
  if (!sdCardReady) {
    webServer.sendContent("<p>There is no memory card in the monitor right now.</p>");
  } else {
    webServer.sendContent("<table>");
    File root = SD.open("/");
    for (File file = root.openNextFile(); file; file = root.openNextFile()) {
      const char* name = strrchr(file.name(), '/');
      name = name ? name + 1 : file.name();  // some versions return the full path
      if (!file.isDirectory() && isDownloadableName(name)) sendFileRow(name, file.size());
    }
    root.close();
    webServer.sendContent("</table><p class=\"note\">RAINLOG.TXT is the diary. The RAINnnnn.CSV files hold the measurements; "
                          "the newest is the one being written now.</p>");
  }

  char footer[320];
  snprintf(footer, sizeof footer,
           "<h2>Wi-Fi</h2><form method=\"post\" action=\"/shutdown\"><button>Turn off Wi-Fi and this page</button></form>"
           "<p class=\"note\">It turns on again with the button on the monitor, and it also turns off by itself "
           "after %lu minutes without use.</p></body></html>",
           (unsigned long)WIFI_AUTO_OFF_MINUTES);
  webServer.sendContent(footer);
  webServer.sendContent("");  // ends the page
}

void handleDownload() {
  wifiLastActivityMs = millis();
  String name = webServer.arg("file");
  if (!sdCardReady || !isDownloadableName(name.c_str())) {
    webServer.send(404, "text/plain", "No such file");
    return;
  }
  File file = SD.open(("/" + name).c_str(), FILE_READ);
  if (!file) {
    webServer.send(404, "text/plain", "No such file");
    return;
  }
  webServer.sendHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
  webServer.streamFile(file, name.endsWith(".TXT") || name.endsWith(".txt") ? "text/plain" : "text/csv");
  file.close();
  wifiLastActivityMs = millis();  // a long download is not "no activity"
}

void handleShutdown() {
  webServer.send(200, "text/html",
                 "<!doctype html><html><head><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"></head>"
                 "<body style=\"font-family:sans-serif\"><h1>Wi-Fi is turning off</h1>"
                 "<p>Press the button on the monitor to turn it on again.</p></body></html>");
  wifiStopRequested = true;  // done in maintainWifi(), after the reply is sent
}

void handleNotFound() {
  webServer.send(404, "text/plain", "Not found. Go to the home page.");
}

void startWifi(const char* reason) {
  if (wifiOn) return;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(wifiName, sizeof wifiName, "RainMonitor-%02X%02X", mac[4], mac[5]);  // unique per monitor

  WiFi.mode(WIFI_AP);
  WiFi.softAP(wifiName);  // no password: anyone in range can connect
  webServer.begin();
  wifiOn = true;
  wifiStopRequested = false;
  wifiLastActivityMs = millis();
  diaryEvent("Wi-Fi and web page turned on (%s). Connect to the network \"%s\" and open http://%s",
             reason, wifiName, WiFi.softAPIP().toString().c_str());
}

void stopWifi(const char* reason) {
  if (!wifiOn) return;
  webServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  wifiOn = false;
  diaryEvent("Wi-Fi and web page turned off (%s).", reason);
}

void prepareWebServer() {
  webServer.on("/", HTTP_GET, handleRoot);
  webServer.on("/download", HTTP_GET, handleDownload);
  webServer.on("/shutdown", HTTP_POST, handleShutdown);
  webServer.onNotFound(handleNotFound);
  pinMode(WIFI_BUTTON_PIN, INPUT_PULLUP);
}

void maintainWifi() {
  uint32_t nowMs = millis();

  // A press toggles Wi-Fi. The pin must read "pressed" steadily for BUTTON_DEBOUNCE_MS.
  bool raw = digitalRead(WIFI_BUTTON_PIN) == WIFI_BUTTON_PRESSED;
  if (raw != buttonRaw) {
    buttonRaw = raw;
    buttonChangedMs = nowMs;
  }
  if (raw != buttonStable && nowMs - buttonChangedMs >= BUTTON_DEBOUNCE_MS) {
    buttonStable = raw;
    if (buttonStable) {
      if (wifiOn) stopWifi("button pressed");
      else startWifi("button pressed");
    }
  }

  if (!wifiOn) return;
  webServer.handleClient();  // a download here pauses sampling until it ends

  if (wifiStopRequested) {
    delay(300);  // let the reply reach the browser
    stopWifi("shut-down button on the web page");
  } else if (WIFI_AUTO_OFF_MINUTES > 0 && millis() - wifiLastActivityMs >= WIFI_AUTO_OFF_MINUTES * 60UL * 1000UL) {
    stopWifi("no activity, to save battery");
  }
}

#else

// The RAK4631 has no Wi-Fi.
char wifiName[1] = "";
bool wifiIsOn() {
  return false;
}
void maintainWifi() {}
void prepareWebServer() {}

#endif


// =============================================================================
//  ZEPHIRuS sampler (two fan-motor samplers on a MOSFET switch)
// =============================================================================
//
// The rest of the sketch only uses these (all do nothing in the Bluetooth build):
//   initSamplerPins()          first thing at start-up: both motors off
//   updateSampler(air, nowMs)  every sample: start or stop the motors, returns the event
//   startSamplerLog()          start the SAMPnnnn.CSV file that goes with the RAINnnnn.CSV
//   logSamplerRow(...)         one row per sample
//   drawSamplerRow(...)        the OLED indicator
//   samplerStatusText(...)     one sentence for the diary
//
// Only ONE fan runs at a time. The first sampling after power-on uses fan 1; after
// each rain the other fan takes its turn. A run that the cold interrupts and that
// continues later (same rain, run time left in the budget) keeps its fan.
//
// The motor(s) start when ALL of these are true:
//   - it is not raining
//   - at least SAMPLER_MIN_RAIN_24H_MM of rain fell in the last 24 hours
//   - at least SAMPLER_MIN_DRY_MINUTES have passed since the last rain signal
//   - the air is above freezing (SHT31), or above SAMPLER_BME_BUFFER_C (BME680,
//     which sits inside the warm box); SAMPLER_WARM_MARGIN_C more is needed to
//     start than to keep running, so the motors do not chatter around freezing
//   - the run time allowed since the last rain has not been used up
// They stop when it starts to rain, when the temperature falls to the limit
// (or cannot be read), or after SAMPLER_MAX_RUN_MINUTES of running.
// Run time is counted against a budget that is refilled by the next rain, so a run
// that is cut short by the cold can continue later, and a finished run is not
// repeated until it has rained again.

#if ZEPHIRUS_SAMPLER

SamplerState sampler;
SamplerConditions samplerConditions;  // from the latest sample, for the display

// fan 0 = all off, 1 or 2 = only that fan on. The other is always switched off FIRST,
// so the two are never on at the same time, not even for an instant.
void switchFan(int fan) {
  for (int i = 0; i < SAMPLER_PIN_COUNT; i++) {
    if (i != fan - 1) digitalWrite(SAMPLER_PINS[i], !SAMPLER_ON_LEVEL);
  }
  if (fan >= 1 && fan <= SAMPLER_PIN_COUNT) digitalWrite(SAMPLER_PINS[fan - 1], SAMPLER_ON_LEVEL);
}

// Called first in setup(): the motors are off before anything slow (like the GPS wait) happens.
void initSamplerPins() {
  for (int i = 0; i < SAMPLER_PIN_COUNT; i++) {
    digitalWrite(SAMPLER_PINS[i], !SAMPLER_ON_LEVEL);  // set the level first so the pin never pulses
    pinMode(SAMPLER_PINS[i], OUTPUT);
  }
}

uint32_t samplerRunMs(uint32_t nowMs) {
  return sampler.running ? nowMs - sampler.runStartMs : 0;
}

const char* samplerStopName(SamplerStop why) {
  switch (why) {
    case STOP_TIME_UP: return "STOP_TIME_UP";
    case STOP_RAIN: return "STOP_RAIN";
    case STOP_COLD: return "STOP_COLD";
    case STOP_NO_TEMP: return "STOP_NO_TEMP";
    default: return "";
  }
}

const char* samplerStopMeaning(SamplerStop why) {
  switch (why) {
    case STOP_TIME_UP: return "the full run time was reached";
    case STOP_RAIN: return "it started to rain";
    case STOP_COLD: return "the air got too cold (freezing risk)";
    case STOP_NO_TEMP: return "the air temperature could not be read";
    default: return "unknown";
  }
}

// What the monitor is looking at right now. Pure function of the current readings.
SamplerConditions evaluateSampler(const AirReading& air, uint32_t nowMs) {
  SamplerConditions c;
  c.rain24hMm = rainLast24hMm(rainHistory);
  c.sinceRainS = secondsSinceLastRain(wetness, nowMs);
  c.tempC = air.valid ? air.temperatureC : NAN;

  bool rainingNow = wetness.state == STATE_RAIN || wetness.rainSignal != 0;
  c.notRaining = !rainingNow;
  c.enoughRain = c.rain24hMm >= SAMPLER_MIN_RAIN_24H_MM - 0.001f;
  c.dryLongEnough = c.sinceRainS < 0 || (uint32_t)c.sinceRainS >= SAMPLER_MIN_DRY_MINUTES * 60UL;

  // The BME680 is inside the enclosure and reads warmer than the air, so it must show more.
  float limit = SAMPLER_FREEZING_C + (air.source == AIR_BME680 ? SAMPLER_BME_BUFFER_C : 0.0f);
  if (!sampler.running) limit += SAMPLER_WARM_MARGIN_C;
  c.tempLimitC = limit;
  c.warmEnough = air.valid && air.temperatureC > limit;

  uint32_t usedMs = sampler.budgetUsedMs + samplerRunMs(nowMs);
  c.budgetLeft = usedMs < SAMPLER_MAX_RUN_MINUTES * 60000UL;
  return c;
}

// The first thing that is not as the samplers need it, in a few words (also written to the CSV).
const char* samplerWaitingFor(const SamplerConditions& c) {
  if (!c.notRaining) return "raining";
  if (!c.enoughRain) return "low 24h rain";
  if (!c.dryLongEnough) return "rain too recent";
  if (c.tempC != c.tempC) return "no air temp";
  if (!c.warmEnough) return "too cold";
  if (!c.budgetLeft) return "run limit used";
  return "ready";
}

// Which fan the next start will use: the other one after a rain, the same one when
// carrying on an interrupted run.
int nextFan() {
  if (sampler.fan == 0) return 1;
  if (sampler.budgetUsedMs > 0) return sampler.fan;
  return sampler.fan == 1 ? 2 : 1;
}

void startRun(const SamplerConditions& c, const AirReading& air, uint32_t nowMs) {
  sampler.fan = nextFan();
  sampler.running = true;
  sampler.runStartMs = nowMs;
  sampler.runs++;
  switchFan(sampler.fan);

  char since[16], longest[16];
  if (c.sinceRainS >= 0) formatDuration((uint32_t)c.sinceRainS, since, sizeof since);
  else snprintf(since, sizeof since, "never seen");
  formatDuration(SAMPLER_MAX_RUN_MINUTES * 60UL, longest, sizeof longest);
  diaryEvent("Sampler fan %d STARTED (run %d). Not raining; %.1f mm of rain in the last 24 hours (needs %.1f); "
             "last rain %s ago (needs %lu min); air %.1f C by the %s (must be above %.1f C). It runs for up to %s (the other fan is off).",
             sampler.fan, sampler.runs, c.rain24hMm, SAMPLER_MIN_RAIN_24H_MM, since,
             (unsigned long)SAMPLER_MIN_DRY_MINUTES, c.tempC,
             air.source == AIR_SHT31 ? "SHT31" : "BME680", c.tempLimitC, longest);
}

void endRun(SamplerStop why, uint32_t nowMs) {
  uint32_t ranMs = nowMs - sampler.runStartMs;
  switchFan(0);
  sampler.running = false;
  sampler.everRan = true;
  sampler.budgetUsedMs += ranMs;
  sampler.totalRunMs += ranMs;
  sampler.fanRunMs[sampler.fan - 1] += ranMs;
  sampler.fanLastStopMs[sampler.fan - 1] = nowMs;
  sampler.lastRunMs = ranMs;
  sampler.lastStopMs = nowMs;
  sampler.lastStop = why;

  char ran[16], total[16], f1[16], f2[16];
  formatDuration(ranMs / 1000, ran, sizeof ran);
  formatDuration(sampler.totalRunMs / 1000, total, sizeof total);
  formatDuration(sampler.fanRunMs[0] / 1000, f1, sizeof f1);
  formatDuration(sampler.fanRunMs[1] / 1000, f2, sizeof f2);
  diaryEvent("Sampler fan %d STOPPED after %s because %s. Run time since start-up: %s in %d run(s) (fan 1: %s, fan 2: %s).",
             sampler.fan, ran, samplerStopMeaning(why), total, sampler.runs, f1, f2);
}

// Runs once per sample, after the rain logic. Returns "START", a STOP_ name, or "".
const char* updateSampler(const AirReading& air, uint32_t nowMs) {
  SamplerConditions c = evaluateSampler(air, nowMs);
  const char* event = "";

  if (sampler.running) {
    SamplerStop why = STOP_NONE;
    if (!c.notRaining) why = STOP_RAIN;
    else if (!air.valid) why = STOP_NO_TEMP;
    else if (!c.warmEnough) why = STOP_COLD;
    else if (!c.budgetLeft) why = STOP_TIME_UP;
    if (why != STOP_NONE) {
      endRun(why, nowMs);
      event = samplerStopName(why);
    }
  } else if (c.notRaining && c.enoughRain && c.dryLongEnough && c.warmEnough && c.budgetLeft) {
    startRun(c, air, nowMs);
    event = "START";
  }

  if (wetness.rainSignal != 0) sampler.budgetUsedMs = 0;  // new rain: a full run is allowed again
  samplerConditions = c;
  return event;
}

bool samplerRunning() {
  return sampler.running;
}

// ---- SAMPnnnn.CSV: one row per sample, next to RAINnnnn.CSV with the same number ----

const char* SAMPLER_CSV_HEADER =
  "date,time,uptime_s,sampler,fan,event,waiting_for,not_raining,rain24h_ok,dry_long_ok,temp_ok,budget_ok,"
  "rain_24h_mm,since_rain_s,temp_c,temp_limit_c,air_sensor,run_s,budget_used_s,total_run_s,fan1_run_s,fan2_run_s,runs";

char samplerLogName[16] = "";

void startSamplerLog() {
  // "/RAIN0012.CSV" -> "/SAMP0012.CSV"
  snprintf(samplerLogName, sizeof samplerLogName, "/SAMP%s", logFileName + 5);
  if (!SD.exists(samplerLogName)) appendToFile(samplerLogName, SAMPLER_CSV_HEADER);
  DEBUG_PRINT("# Sampler log ");
  DEBUG_PRINTLN(samplerLogName);
}

void logSamplerRow(uint32_t nowMs, const UtcTime& utc, const AirReading& air, const char* event) {
  const SamplerConditions& c = samplerConditions;
  char timestamp[24], row[280];
  formatTimestamp(utc, timestamp, sizeof timestamp);
  unsigned long runS = samplerRunMs(nowMs) / 1000;
  unsigned long budgetS = (sampler.budgetUsedMs + samplerRunMs(nowMs)) / 1000;
  unsigned long totalS = (sampler.totalRunMs + samplerRunMs(nowMs)) / 1000;
  unsigned long fan1S = (sampler.fanRunMs[0] + (sampler.running && sampler.fan == 1 ? samplerRunMs(nowMs) : 0)) / 1000;
  unsigned long fan2S = (sampler.fanRunMs[1] + (sampler.running && sampler.fan == 2 ? samplerRunMs(nowMs) : 0)) / 1000;

  snprintf(row, sizeof row, "%s,%lu,%d,%d,%s,%s,%d,%d,%d,%d,%d,%.1f,%ld,%.1f,%.1f,%s,%lu,%lu,%lu,%lu,%lu,%d",
           timestamp, (unsigned long)(nowMs / 1000), sampler.running ? 1 : 0, sampler.running ? sampler.fan : 0, event,
           sampler.running ? "running" : samplerWaitingFor(c),
           c.notRaining, c.enoughRain, c.dryLongEnough, c.warmEnough, c.budgetLeft,
           c.rain24hMm, c.sinceRainS, c.tempC, c.tempLimitC, airSourceName(air.source),
           runS, budgetS, totalS, fan1S, fan2S, sampler.runs);

  DEBUG_PRINT("# sampler: ");
  DEBUG_PRINTLN(row);
  if (sdCardReady && samplerLogName[0] != '\0' && !appendToFile(samplerLogName, row)) {
    sdCardReady = false;
    DEBUG_PRINTLN("# SD write failed");
  }
}

// One sentence for the hourly diary note.
void samplerStatusText(char* out, size_t outSize, uint32_t nowMs) {
  char a[16], b[16], c[16];
  if (sampler.running) {
    formatDuration(samplerRunMs(nowMs) / 1000, a, sizeof a);
    formatDuration(SAMPLER_MAX_RUN_MINUTES * 60UL, b, sizeof b);
    snprintf(out, outSize, "sampler fan %d RUNNING for %s (limit %s)", sampler.fan, a, b);
  } else if (sampler.everRan) {
    formatDuration(sampler.lastRunMs / 1000, a, sizeof a);
    formatDuration((nowMs - sampler.lastStopMs) / 1000, b, sizeof b);
    formatDuration(sampler.totalRunMs / 1000, c, sizeof c);
    snprintf(out, outSize, "samplers off (last run: fan %d for %s, ended %s ago; %d run(s), %s in total; next fan %d; waiting: %s)",
             sampler.fan, a, b, sampler.runs, c, nextFan(), samplerWaitingFor(samplerConditions));
  } else {
    snprintf(out, outSize, "samplers off, no run yet (next fan 1; waiting: %s)", samplerWaitingFor(samplerConditions));
  }
}

// OLED row 3. While running it counts up ("SAMP F2 1h 12m /6h", F2 = fan 2); otherwise it
// rotates (one step per sample) through why it is waiting, which fan ran last and for
// how long, how long ago it ended, and which fan is next.
void drawSamplerRow(int row, uint32_t nowMs) {
  char text[40], a[12], b[12];
  if (sampler.running) {
    formatDuration(samplerRunMs(nowMs) / 1000, a, sizeof a);
    // The display is 21 characters wide, so the limit is shown as "6h" (or "90m").
    if (SAMPLER_MAX_RUN_MINUTES % 60 == 0) snprintf(b, sizeof b, "%luh", (unsigned long)(SAMPLER_MAX_RUN_MINUTES / 60));
    else snprintf(b, sizeof b, "%lum", (unsigned long)SAMPLER_MAX_RUN_MINUTES);
    snprintf(text, sizeof text, "SAMP F%d %s /%s", sampler.fan, a, b);
  } else {
    int steps = sampler.everRan ? 4 : 2;
    int step = (int)((nowMs / SAMPLE_INTERVAL_MS) % steps);
    if (step == 0) {
      snprintf(text, sizeof text, "Samp: %s", samplerWaitingFor(samplerConditions));
    } else if (step == steps - 1) {
      snprintf(text, sizeof text, "Next: fan %d", nextFan());
    } else if (step == 1) {
      formatDuration(sampler.lastRunMs / 1000, a, sizeof a);
      snprintf(text, sizeof text, "Last F%d ran %s", sampler.fan, a);
    } else {
      formatDuration((nowMs - sampler.lastStopMs) / 1000, a, sizeof a);
      snprintf(text, sizeof text, "Ended %s ago", a);
    }
  }
  drawRow(row, text);
}

#else

// Bluetooth build: no sampler.
void initSamplerPins() {}
const char* updateSampler(const AirReading&, uint32_t) {
  return "";
}
bool samplerRunning() {
  return false;
}
void startSamplerLog() {}
void logSamplerRow(uint32_t, const UtcTime&, const AirReading&, const char*) {}

#endif


// =============================================================================
//  Display (6 text rows, 10 px apart)
// =============================================================================

void drawRow(int row, const char* text) {
  const int FIRST_BASELINE_Y = 9;
  const int ROW_HEIGHT = 10;
  oled.drawStr(0, FIRST_BASELINE_Y + row * ROW_HEIGHT, text);
}

void drawDisplay(float leafMv, const AirReading& air, const UtcTime& utc,
                 const LeafWetness& w, const Durations& d,
                 const RainGauge& gauge, uint32_t nowMs) {
  char text[40];
  char duration[12];  // longest is "49710d 23h"

  oled.clearBuffer();

  // Row 0: wet/dry state, warnings for missing SD card or GPS time,
  // P<n> = number of connected Bluetooth peripherals (SMP instead while the
  // samplers are running in the ZEPHIRuS build), and which air sensor is
  // in use: SHT = SHT31 (shielded), BME = BME680 (in the box, fallback), or "--"
#if ZEPHIRUS_SAMPLER
  snprintf(text, sizeof text, "%s%s%s%s %s",
           stateName(w.state),
           sdCardReady ? "" : " !SD",
           utc.valid ? "" : " !GPS",
           samplerRunning() ? " SMP" : "",
           air.source == AIR_SHT31 ? "SHT" : air.source == AIR_BME680 ? "BME"
                                                                      : "--");
#else
  snprintf(text, sizeof text, "%s%s%s P%d %s",
           stateName(w.state),
           sdCardReady ? "" : " !SD",
           utc.valid ? "" : " !GPS",
           connectedPeripheralCount(),
           air.source == AIR_SHT31 ? "SHT" : air.source == AIR_BME680 ? "BME"
                                                                      : "--");
#endif
  drawRow(0, text);

  // Row 1: leaf reading and dry baseline
  snprintf(text, sizeof text, "%.0f mV base %.0f", leafMv, w.baselineMv);
  drawRow(1, text);

  // Row 2: air conditions
  if (air.valid) {
    snprintf(text, sizeof text, "%.1fC %.0f%% dp%.1f",
             air.temperatureC, air.humidityPercent, air.dewPointC);
  } else {
    snprintf(text, sizeof text, "No air sensor");
  }
  drawRow(2, text);

  // Row 3: the samplers (ZEPHIRuS build), otherwise how long it has been wet or dry
#if ZEPHIRUS_SAMPLER
  drawSamplerRow(3, nowMs);
#else
  if (isWet(w)) {
    formatDuration(d.wetFor, duration, sizeof duration);
    snprintf(text, sizeof text, "Wet for %s", duration);
  } else if (w.everWet) {
    formatDuration(d.dryFor, duration, sizeof duration);
    snprintf(text, sizeof text, "Dry for %s", duration);
  } else {
    snprintf(text, sizeof text, "Dry since boot");
  }
  drawRow(3, text);
#endif

  // While Wi-Fi is on, rows 4 and 5 say how to connect instead
  if (wifiIsOn()) {
    snprintf(text, sizeof text, "SSID %s", wifiName);
    drawRow(4, text);
    drawRow(5, "http://192.168.4.1");
    oled.sendBuffer();
    return;
  }

  // Row 4: time since rain was last detected (leaf rise or gauge tip)
  if (!w.everRained) {
    snprintf(text, sizeof text, "Rain: none seen");
  } else {
    formatDuration(d.sinceRain, duration, sizeof duration);
    snprintf(text, sizeof text, "Rain %s ago", duration);
  }
  drawRow(4, text);

  // Row 5: rain gauge total and time since its last tip
  if (!gauge.everTipped) {
    snprintf(text, sizeof text, "Gauge %.1fmm no tips", rainfallMm(gauge));
  } else {
    formatDuration(secondsBetween(nowMs, gauge.lastTipMs), duration, sizeof duration);
    snprintf(text, sizeof text, "Gauge %.1fmm %s", rainfallMm(gauge), duration);
  }
  drawRow(5, text);

  oled.sendBuffer();
}


// =============================================================================
//  Setup
// =============================================================================

#if DEBUG
void startDebugSerial() {
  Serial.begin(115200);
  uint32_t start = millis();
  while (!Serial && millis() - start < 3000) delay(10);  // wait up to 3 s for a monitor
}
#endif

void startSensorPower() {
  pinMode(SENSOR_POWER_PIN, OUTPUT);
  digitalWrite(SENSOR_POWER_PIN, HIGH);  // kept on: the ADC and OLED share this rail
  delay(300);
}

void startRainGauge() {
  pinMode(RAIN_GAUGE_PIN, INPUT_PULLUP);  // switch to GND pulls the pin low
  attachInterrupt(digitalPinToInterrupt(RAIN_GAUGE_PIN), onRainGaugeTip, FALLING);
}

void startAdc() {
  if (!adc.begin()) haltWithError("# ADS1115 not found");
  adc.setGain(ADC_GAIN);
}

void startDisplay() {
  oled.begin();
  oled.setFont(u8g2_font_6x10_tf);
}

void startAirSensor() {
  shtReady = shtSensor.begin(SHT31_I2C_ADDRESS);  // optional: the BME680 covers for it
  DEBUG_PRINTLN(shtReady ? "# SHT31 found" : "# SHT31 not found, using the BME680");

  bmeReady = airSensor.begin(BME680_I2C_ADDRESS);
  if (!bmeReady) {
    DEBUG_PRINTLN("# RAK1906 not found");
    return;
  }
  airSensor.setTemperatureOversampling(BME680_OS_8X);
  airSensor.setHumidityOversampling(BME680_OS_2X);
  airSensor.setGasHeater(0, 0);  // heater off: not needed, and avoids self-heating
}

// Shows the GPS wait screen: what we are waiting for, satellites seen, time so far.
void drawGpsWait(uint32_t waitedSeconds) {
  char text[28];
  char duration[12];

  oled.clearBuffer();
  drawRow(0, "Waiting for GPS fix");
  snprintf(text, sizeof text, "Satellites: %d", (int)gnss.getSIV());
  drawRow(2, text);
  formatDuration(waitedSeconds, duration, sizeof duration);
  snprintf(text, sizeof text, "Waiting %s", duration);
  drawRow(3, text);
  drawRow(5, "Needs a sky view");
  oled.sendBuffer();
}

void startGnss() {
  gnssReady = gnss.begin();
  if (!gnssReady) haltWithError("# GPS not found");  // every row needs a timestamp
  gnss.setI2COutput(COM_TYPE_UBX);                   // I2C: UBX messages only
  gnss.saveConfigSelective(VAL_CFG_SUBSEC_IOPORT);   // remember that setting
}

// True if the GPS currently reports a valid date and time. On success, epoch is
// that time in seconds since 1970.
bool readGpsEpoch(uint32_t& epoch) {
  if (!gnss.getDateValid() || !gnss.getTimeValid()) return false;
  int32_t days = daysFromDate(gnss.getYear(), gnss.getMonth(), gnss.getDay());
  epoch = (uint32_t)days * 86400UL + gnss.getHour() * 3600UL + gnss.getMinute() * 60UL + gnss.getSecond();
  return true;
}

// Remembers where the GPS says we are (for the diary file). The position is only
// refreshed when the GPS is awake, which is at start-up and at each clock re-sync.
void rememberGpsPosition() {
  if (gnss.getFixType() < 2) return;  // no usable position yet
  gpsPosition.latitudeE7 = gnss.getLatitude();
  gpsPosition.longitudeE7 = gnss.getLongitude();
  gpsPosition.altitudeMm = gnss.getAltitudeMSL();
  gpsPosition.accuracyMm = gnss.getHorizontalAccEst();
  gpsPosition.satellites = gnss.getSIV();
  gpsPosition.valid = true;
}

void setClock(uint32_t epoch) {
  clockEpoch = epoch;
  clockSetMs = millis();
  clockIsSet = true;
}

// Puts the GPS to sleep; it wakes itself after the given number of minutes.
void sleepGps(uint32_t minutes) {
  gnss.powerOff(minutes * 60UL * 1000UL);
  gnssAsleep = true;
  gnssWakeMs = millis() + minutes * 60UL * 1000UL;
  DEBUG_PRINT("# GPS asleep for ");
  DEBUG_PRINT(minutes);
  DEBUG_PRINTLN(" min");
}

// Runs every loop. When the GPS is due to wake, waits for it to report the time,
// corrects the internal clock, and puts it back to sleep.
void maintainGpsClock() {
  uint32_t nowMs = millis();

  if (gnssAsleep) {
    if ((int32_t)(nowMs - gnssWakeMs) < 0) return;
    gnssAsleep = false;
    gnssAwakeSinceMs = nowMs;
    gnss.setI2COutput(COM_TYPE_UBX);  // in case the sleep reset it
    DEBUG_PRINTLN("# GPS awake, waiting for time");
  }

  static uint32_t lastPollMs = 0;
  if (nowMs - lastPollMs < 1000) return;  // ask the GPS once a second
  lastPollMs = nowMs;

  uint32_t gpsEpoch;
  if (readGpsEpoch(gpsEpoch)) {
    // Data from before the sleep would be minutes or hours off, so a time far
    // from our own clock is stale and is ignored.
    uint32_t ourEpoch = clockNowEpoch();
    uint32_t error = gpsEpoch > ourEpoch ? gpsEpoch - ourEpoch : ourEpoch - gpsEpoch;
    if (error <= GPS_MAX_CLOCK_ERROR_S) {
      DEBUG_PRINT("# GPS clock sync, correction ");
      DEBUG_PRINT((long)gpsEpoch - (long)ourEpoch);
      DEBUG_PRINTLN(" s");
      setClock(gpsEpoch);
      rememberGpsPosition();
      diaryEvent("GPS re-synchronized the clock (it had drifted by %ld s).", (long)gpsEpoch - (long)ourEpoch);
      sleepGps(GPS_RESYNC_MINUTES);
      return;
    }
  }

  if (nowMs - gnssAwakeSinceMs > GPS_SYNC_TIMEOUT_S * 1000UL) {
    DEBUG_PRINTLN("# GPS found no time, will retry");
    diaryEvent("GPS could not find the time within %lu seconds (poor sky view?). Trying again in %lu minutes.",
               (unsigned long)GPS_SYNC_TIMEOUT_S, (unsigned long)GPS_RETRY_MINUTES);
    sleepGps(GPS_RETRY_MINUTES);
  }
}

// Finds the first unused file name so every boot gets a fresh file and earlier
// logs are never touched.
bool chooseNewLogFileName() {
  for (int n = 1; n <= MAX_LOG_FILES; n++) {
    snprintf(logFileName, sizeof logFileName, LOG_FILE_PATTERN, n);
    if (!SD.exists(logFileName)) return true;
  }
  return false;
}

// Blocks until the GPS knows the date and time. Nothing is logged until then.
// Then the internal clock is set from it and the GPS goes to sleep.
void waitForGpsFix() {
  uint32_t startMs = millis();
  uint32_t epoch;
  while (!readGpsEpoch(epoch)) {
    drawGpsWait(secondsBetween(millis(), startMs));
    DEBUG_PRINTLN("# Waiting for GPS fix");
    delay(1000);
  }
  for (int i = 0; i < 15 && gnss.getFixType() < 2; i++) {  // the time arrives before the position
    drawGpsWait(secondsBetween(millis(), startMs));
    delay(1000);
  }
  readGpsEpoch(epoch);  // a fresh time, after any extra wait
  setClock(epoch);
  rememberGpsPosition();
  sleepGps(GPS_RESYNC_MINUTES);
}

// RAK3312: the SPI pins must be named, and a card that was removed has to be
// unmounted before the next one can be mounted. RAK4631: SD.begin() does it all.
bool beginSdCard() {
#if defined(BOARD_RAK3312)
  SPI.begin(SD_SPI_SCK, SD_SPI_MISO, SD_SPI_MOSI, SD_SPI_CS);
  return SD.begin(SD_SPI_CS);
#else
  return SD.begin();
#endif
}

void endSdCard() {
#if defined(BOARD_RAK3312)
  SD.end();
#endif
}

bool readSdDetectSwitch() {
  return digitalRead(SD_DETECT_PIN) == LOW;
}

void startSdCard() {
  sdCardReady = beginSdCard();
  if (!sdCardReady) {
    DEBUG_PRINTLN("# SD card could not be started");
    return;
  }
  if (!chooseNewLogFileName()) {
    sdCardReady = false;
    DEBUG_PRINTLN("# No free log file name on SD card");
    return;
  }
  appendToLogFile(CSV_HEADER);
  DEBUG_PRINT("# Logging to ");
  DEBUG_PRINTLN(logFileName);
  startSamplerLog();
  diaryCardReady();
}

// Runs every loop. Follows the card-detect switch so a card can be inserted or
// removed at any time: removal stops writes at once, and a card inserted later
// (or one that failed to start) gets a new log file.
void maintainSdCard() {
  uint32_t nowMs = millis();

  bool raw = readSdDetectSwitch();
  if (raw != sdDetectRaw) {
    sdDetectRaw = raw;
    sdDetectChangedMs = nowMs;
  }
  if (raw != sdCardInserted && nowMs - sdDetectChangedMs >= SD_DETECT_DEBOUNCE_MS) {
    sdCardInserted = raw;
    sdCardReady = false;  // a different card, or none
    endSdCard();
    sdLastTryMs = nowMs - SD_RETRY_MS;  // try straight away
    if (!sdCardInserted) sdRemovedEpoch = clockIsSet ? clockNowEpoch() : 0;
    DEBUG_PRINTLN(sdCardInserted ? "# SD card inserted" : "# SD card removed");
  }

  if (sdCardInserted && !sdCardReady && nowMs - sdLastTryMs >= SD_RETRY_MS) {
    sdLastTryMs = nowMs;
    startSdCard();
  }
}

// Shown for a few seconds at the end of start-up so the end user can see what is working.
void showBootSummary() {
  char text[28];
  oled.clearBuffer();
  drawRow(0, FIRMWARE_NAME);

  if (lastAir.source == AIR_SHT31) snprintf(text, sizeof text, "Air: SHT31 (in use)");
  else if (lastAir.source == AIR_BME680) snprintf(text, sizeof text, "Air: BME680 (no SHT31)");
  else snprintf(text, sizeof text, "Air: no sensor found");
  drawRow(1, text);

  if (sdCardReady) snprintf(text, sizeof text, "SD: %s", logFileName + 1);
  else snprintf(text, sizeof text, "SD: no card");
  drawRow(2, text);

  if (gpsPosition.valid) snprintf(text, sizeof text, "GPS: %u satellites", (unsigned)gpsPosition.satellites);
  else snprintf(text, sizeof text, "GPS: time only");
  drawRow(3, text);

#if ZEPHIRUS_SAMPLER
  drawRow(4, "Samplers: off, ready");
#else
  drawRow(4, bluetoothStarted ? "BLE: scanning" : "BLE: failed");
#endif
  oled.sendBuffer();
  delay(4000);
}

void setup() {
  initSamplerPins();  // motors off before anything else, including the long GPS wait
#if defined(BOARD_RAK3312)
  setCpuFrequencyMhz(CPU_MHZ);
#endif
#if DEBUG
  startDebugSerial();
#endif

  startSensorPower();
  startRainGauge();
  Wire.begin();
  oledPresent = i2cDevicePresent(OLED_I2C_ADDRESS);
  startDisplay();  // before the ADC so a fatal ADC error can be shown on screen
  startAdc();
  startAirSensor();
  startGnss();
  waitForGpsFix();
  prepareWebServer();
  startBluetooth();
  initializeWetness(wetness, readLeafMv(), millis());

  // Everything the diary reports is now known, so the card can be started.
  lastAir = readAir(millis());
  lastLoggedAirSource = lastAir.source;
  lastLoggedState = wetness.state;
  lastDiaryStatusMs = millis();
  pinMode(SD_DETECT_PIN, INPUT_PULLUP);
  sdDetectRaw = sdCardInserted = sdPresentAtStart = readSdDetectSwitch();
  if (sdCardInserted) startSdCard();
  else DEBUG_PRINTLN("# No SD card; logging starts when one is inserted");

  showBootSummary();

  DEBUG_PRINTLN(CSV_HEADER);
}


// =============================================================================
//  Main loop
// =============================================================================

void loop() {
  maintainGpsClock();
  maintainSdCard();
  maintainBluetooth();
  maintainWifi();
  uint32_t nowMs = millis();
  if (nowMs - lastSampleMs < SAMPLE_INTERVAL_MS) return;
  lastSampleMs = nowMs;

  float leafMv = readLeafMv();
  AirReading air = readAir(nowMs);
  lastAir = air;
  UtcTime utc = readUtcTime();
  RainGauge gauge = readRainGauge();

  addDegreeDays(degreeDays, air, nowMs);

  addSample(wetness, leafMv, gauge.tipsNow, nowMs);
  updateRainHistory(rainHistory, gauge.tipsNow, nowMs);
  Durations durations = computeDurations(wetness, nowMs);
  const char* samplerEvent = updateSampler(air, nowMs);  // "" in the Bluetooth build
  updateDiary(leafMv, air, nowMs);

  char row[240];
  formatCsvRow(row, sizeof row, nowMs, utc, leafMv, wetness, air, durations, gauge, degreeDays.total);
  logLine(row);

  logSamplerRow(nowMs, utc, air, samplerEvent);

#if USE_BLUETOOTH
  char broadcast[32];
  formatBroadcast(broadcast, sizeof broadcast, wetness, rainHistory, nowMs);
  broadcastToPeripherals(broadcast);
  DEBUG_PRINT("# BLE tx: ");
  DEBUG_PRINTLN(broadcast);
#endif

  drawDisplay(leafMv, air, utc, wetness, durations, gauge, nowMs);
}
