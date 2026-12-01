/*
  Rain monitor
  ------------
  Detects and measures rainfall and tracks leaf wetness, to record the
  conditions that favor fungal disease spread in a vineyard. Rain comes from two
  sources that back each other up: a tipping bucket gauge (millimeters, but only
  in 0.1 mm steps) and a leaf wetness sensor (responds to the lightest rain and
  drizzle, but gives no millimeters). Each sample is logged to SD, shown on the
  OLED, and summarized to Bluetooth peripherals.

  (Formerly the "leaf wetness logger", versions 1-10. Old versions are in archive/.)

  Hardware : RAK4631 core (nRF52840) or RAK3312 core (ESP32-S3), PHYTOS31 leaf wetness sensor read through an
             Adafruit ADS1115 16-bit ADC, RAK1906 (BME680), RAK1921 OLED,
             RAK15002 microSD, u-blox GNSS module (I2C),
             Texas Electronics TR-525M tipping bucket rain gauge
  Libraries: Adafruit ADS1X15, U8g2, Adafruit BME680 (+ Adafruit Unified Sensor),
             SparkFun u-blox GNSS; SD.h is built in.
             RAK4631: bluefruit.h is built in.
             RAK3312: NimBLE-Arduino 2.x (Library Manager), board "RAKwireless RAK3112".
             The sketch picks the right code for the board it is compiled for;
             the parts that differ are marked BOARD DIFFERENCES.

  Wiring:
    PHYTOS31  supply -> 3V3_S,  ground -> GND,  signal -> ADS1115 A0
    ADS1115   VDD -> 3V3_S,  GND -> GND,  SDA/SCL -> the WisBlock I2C bus (address 0x48)
    TR-525M   one reed switch lead -> WB_IO3,  the other -> GND  (polarity does not matter)
    RAK15002  card-detect switch on WB_IO6 (low when a card is inserted); no extra wiring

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

  Bluetooth: the logger is a BLE central. It scans for devices that offer the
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
#include <SparkFun_u-blox_GNSS_Arduino_Library.h>


// =============================================================================
//  BOARD DIFFERENCES: RAK4631 (nRF52840) and RAK3312 (ESP32-S3)
// =============================================================================

#if defined(ARDUINO_ARCH_ESP32)
#define BOARD_RAK3312 1
#include <NimBLEDevice.h>

// WisBlock IO pins. The board package normally defines these; the values are
// the ESP32-S3 GPIOs from the RAK3312 datasheet, used only if it does not.
#ifndef WB_IO2
#define WB_IO2 14  // also enables the 3V3_S rail
#endif
#ifndef WB_IO3
#define WB_IO3 41
#endif
#ifndef WB_IO6
#define WB_IO6 39
#endif

// RAK15002 on the WisBlock SPI bus. The ESP32 needs the SPI pins named.
const int SD_SPI_CS = 12;
const int SD_SPI_SCK = 13;
const int SD_SPI_MISO = 10;
const int SD_SPI_MOSI = 11;

#define LOG_OPEN_MODE FILE_APPEND  // on the ESP32, FILE_WRITE would erase the file
const uint32_t CPU_MHZ = 80;       // lower than the 240 default: saves power, BLE still works
#else
#define BOARD_RAK4631 1
#include <bluefruit.h>

#define LOG_OPEN_MODE FILE_WRITE  // on the nRF52, FILE_WRITE appends
#endif

#ifndef IRAM_ATTR
#define IRAM_ATTR  // only the ESP32 needs interrupt handlers in RAM
#endif


// =============================================================================
//  Debug switch
// =============================================================================

// 1: use Serial (status messages and every CSV row, 115200 baud).
// 0: Serial is never started or used at all.
#define DEBUG 1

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
// Each boot (or card insertion) starts a new log file: RAIN0001.CSV, RAIN0002.CSV, ... (8.3 names work on any SD library).
const char* LOG_FILE_PATTERN = "/RAIN%04d.CSV";  // the ESP32 needs the leading /
const int MAX_LOG_FILES = 9999;
const int MAX_PERIPHERALS = 4;               // BLE devices the logger will stay connected to
const int RAIN_GAUGE_PIN = WB_IO3;           // TR-525M reed switch to GND
const int SD_DETECT_PIN = WB_IO6;            // RAK15002 card-detect switch: LOW = card inserted
const uint32_t SD_DETECT_DEBOUNCE_MS = 500;  // card-detect must hold steady this long to count
const uint32_t SD_RETRY_MS = 5000;           // between attempts to start logging on a present card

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

struct AirReading {
  bool valid;
  float temperatureC;
  float humidityPercent;
  float dewPointC;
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
Adafruit_BME680 airSensor(&Wire);                                  // RAK1906
SFE_UBLOX_GNSS gnss;                                               // GPS

LeafWetness wetness;
RainHistory rainHistory;  // zero-initialized: empty history, first slot starts at power-on
DegreeDays degreeDays;    // zero-initialized: nothing accumulated yet

// Written by the rain gauge interrupt, read with interrupts off (see readRainGauge).
volatile uint32_t tipCount = 0;
volatile uint32_t lastTipTimeMs = 0;
uint32_t tipsAtLastSample = 0;
bool airSensorReady = false;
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

AirReading readAir() {
  AirReading air = { false, NAN, NAN, NAN };
  if (!airSensorReady || !airSensor.performReading()) return air;

  air.valid = true;
  air.temperatureC = airSensor.temperature;
  air.humidityPercent = airSensor.humidity;
  air.dewPointC = dewPointC(air.temperatureC, air.humidityPercent);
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

UtcTime readUtcTime() {
  UtcTime t = { false, 0, 0, 0, 0, 0, 0 };
  if (!clockIsSet) return t;

  uint32_t epoch = clockNowEpoch();
  uint32_t secondOfDay = epoch % 86400;
  dateFromDays(epoch / 86400, t.year, t.month, t.day);
  t.valid = true;
  t.hour = secondOfDay / 3600;
  t.minute = (secondOfDay % 3600) / 60;
  t.second = secondOfDay % 60;
  return t;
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

#if defined(BOARD_RAK3312)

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
  // Scan whenever there is room for another peripheral (also after one drops out).
  NimBLEScan* scan = NimBLEDevice::getScan();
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
// rain_mm count from power-on.
const char* CSV_HEADER =
  "date,time,uptime_s,mv,state,baseline_mv,above_base_mv,rise10m_mv,activity_mv,rain_sig,"
  "wet_dur_s,since_wet_s,since_rain_s,wet_total_s,temp_c,rh_pct,dewpt_c,"
  "tips,tips_total,rain_mm,since_tip_s,degree_days";

void formatCsvRow(char* out, size_t outSize, uint32_t nowMs, const UtcTime& utc,
                  float leafMv, const LeafWetness& w, const AirReading& air,
                  const Durations& d, const RainGauge& gauge, double degreeDaysTotal) {
  char timestamp[24];
  formatTimestamp(utc, timestamp, sizeof timestamp);
  unsigned long sinceTip = gauge.everTipped ? secondsBetween(nowMs, gauge.lastTipMs) : 0;

  snprintf(out, outSize,
           "%s,%lu,%.1f,%s,%.1f,%.1f,%.1f,%.2f,%u,%lu,%lu,%lu,%lu,%.1f,%.1f,%.1f,%lu,%lu,%.1f,%lu,%.2f",
           timestamp, (unsigned long)(nowMs / 1000),
           leafMv, stateName(w.state), w.baselineMv, leafMv - w.baselineMv, w.riseMv, w.activityMv,
           (unsigned)w.rainSignal,
           (unsigned long)d.wetFor, (unsigned long)d.dryFor,
           (unsigned long)d.sinceRain, (unsigned long)d.totalWet,
           air.temperatureC, air.humidityPercent, air.dewPointC,
           (unsigned long)gauge.tipsNow, (unsigned long)gauge.tipsTotal,
           rainfallMm(gauge), sinceTip, degreeDaysTotal);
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
bool appendToLogFile(const char* line) {
  File file = SD.open(logFileName, LOG_OPEN_MODE);  // opens for appending
  if (!file) return false;
  file.println(line);
  file.close();
  return true;
}

void logLine(const char* line) {
  DEBUG_PRINTLN(line);

  if (sdCardReady && !appendToLogFile(line)) {
    sdCardReady = false;
    DEBUG_PRINTLN("# SD write failed");
  }
}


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
  char text[28];
  char duration[12];  // longest is "49710d 23h"

  oled.clearBuffer();

  // Row 0: wet/dry state, warnings for missing SD card or GPS time, and
  // P<n> = number of connected Bluetooth peripherals
  snprintf(text, sizeof text, "%s%s%s P%d",
           stateName(w.state),
           sdCardReady ? "" : " !SD",
           utc.valid ? "" : " !GPS",
           connectedPeripheralCount());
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

  // Row 3: how long it has been wet or dry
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
  airSensorReady = airSensor.begin(BME680_I2C_ADDRESS);
  if (!airSensorReady) {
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
      sleepGps(GPS_RESYNC_MINUTES);
      return;
    }
  }

  if (nowMs - gnssAwakeSinceMs > GPS_SYNC_TIMEOUT_S * 1000UL) {
    DEBUG_PRINTLN("# GPS found no time, will retry");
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
  setClock(epoch);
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
    DEBUG_PRINTLN(sdCardInserted ? "# SD card inserted" : "# SD card removed");
  }

  if (sdCardInserted && !sdCardReady && nowMs - sdLastTryMs >= SD_RETRY_MS) {
    sdLastTryMs = nowMs;
    startSdCard();
  }
}

void setup() {
#if defined(BOARD_RAK3312)
  setCpuFrequencyMhz(CPU_MHZ);
#endif
#if DEBUG
  startDebugSerial();
#endif

  startSensorPower();
  startRainGauge();
  Wire.begin();
  startDisplay();  // before the ADC so a fatal ADC error can be shown on screen
  startAdc();
  startAirSensor();
  startGnss();
  waitForGpsFix();
  pinMode(SD_DETECT_PIN, INPUT_PULLUP);
  sdDetectRaw = sdCardInserted = readSdDetectSwitch();
  if (sdCardInserted) startSdCard();
  else DEBUG_PRINTLN("# No SD card; logging starts when one is inserted");
  startBluetooth();
  initializeWetness(wetness, readLeafMv(), millis());

  DEBUG_PRINTLN(CSV_HEADER);
}


// =============================================================================
//  Main loop
// =============================================================================

void loop() {
  maintainGpsClock();
  maintainSdCard();
  maintainBluetooth();
  uint32_t nowMs = millis();
  if (nowMs - lastSampleMs < SAMPLE_INTERVAL_MS) return;
  lastSampleMs = nowMs;

  float leafMv = readLeafMv();
  AirReading air = readAir();
  UtcTime utc = readUtcTime();
  RainGauge gauge = readRainGauge();

  addDegreeDays(degreeDays, air, nowMs);

  addSample(wetness, leafMv, gauge.tipsNow, nowMs);
  updateRainHistory(rainHistory, gauge.tipsNow, nowMs);
  Durations durations = computeDurations(wetness, nowMs);

  char row[240];
  formatCsvRow(row, sizeof row, nowMs, utc, leafMv, wetness, air, durations, gauge, degreeDays.total);
  logLine(row);

  char broadcast[32];
  formatBroadcast(broadcast, sizeof broadcast, wetness, rainHistory, nowMs);
  broadcastToPeripherals(broadcast);
  DEBUG_PRINT("# BLE tx: ");
  DEBUG_PRINTLN(broadcast);

  drawDisplay(leafMv, air, utc, wetness, durations, gauge, nowMs);
}
