# Rain Monitor / ZEPHIRuS sampler

> **Two builds.** `#define ZEPHIRUS_SAMPLER` near the top of the sketch chooses what is compiled. **`1` (the default) is the ZEPHIRuS sampler build**: it switches two fan-motor samplers, **one at a time**, after rain and has **no Bluetooth**. **`0` is the rain monitor with the Bluetooth broadcast** and no sampler. Both are in the same sketch. See [ZEPHIRuS sampler](#zephirus-sampler).

A WisBlock (RAK4631 or RAK3312 core) rainfall logger and monitor for vineyard disease-risk work. It records when it rains, how much, and how long the leaf surface stays wet, using two sources that cover each other's gaps:

- a **TR-525M tipping bucket rain gauge**, which measures rainfall in millimeters but only in 0.1 mm steps, so it cannot see drizzle;
- a METER **PHYTOS31 leaf wetness sensor**, which responds to the lightest rain and tells you whether the leaf is wet, but gives no millimeters.

Every 10 seconds it combines them to decide whether it is raining, tracks time since the last rain and the 24-hour rainfall, logs a row to a microSD card (and to Serial when `DEBUG` is on), updates a live OLED readout, and sends a short rain summary to up to four Bluetooth peripherals.

The rain and wetness logic (v8, extended in v10) is deliberately simple: a **level test** against a self-learned dry baseline says whether the leaf is wet, and a **rate test** (a rise over 10 minutes, how much the reading is zig-zagging over the last minute, and the rain gauge) says whether water is arriving. It replaces the Binks-style 15-minute-step method of v6/v7, which hid the light-rain events in `WET0003.CSV`. See [How it works](#how-it-works).

> **History:** this project was the "Leaf Wetness Logger" through versions 1-10 (`leaf_wetness_v2` ... `leaf_wetness_v10`). The sketch is now `rain_monitor/rain_monitor.ino`, the old versions are in `archive/`, and SD log files are named `RAINnnnn.CSV` instead of `WETnnnn.CSV`. The CSV columns did not change. Logs quoted below (`WET0002`, `WET0003`, `WET0011`) were written by earlier firmware under the old name.

## Features

- Rain detection from both the leaf sensor (light rain and drizzle) and the tipping bucket gauge (amounts), with time since last rain and a rolling 24-hour rainfall total
- 16-bit leaf wetness measurement through an Adafruit ADS1115, in millivolts of sensor output
- Wet/dry from the sensor's height above a dry baseline it learns itself (no calibration endpoints), and rain from a rise of a few mV in 10 minutes or a gauge tip: **RAIN**, **WET** (rain stopped, leaf still wet), **DEW** (wet with no rain seen), **DRY**
- Wet duration, dry duration, time since last rain, and cumulative wet time
- Air temperature, humidity and dew point from a shielded Adafruit SHT31-D when it is present and working, otherwise from the BME680 inside the box. The sensor used is shown on the display and recorded in every CSV row (logged for context, not used to classify)
- A plain-language diary file (`RAINLOG.TXT`) on the SD card: one entry per start-up, an hourly note, and a line for anything notable. The log viewer has a Diary tab for it
- **RAK3312 only:** a simple web page for downloading the log files. The user button turns the Wi-Fi network on and off (off by default), with no password. See [Web page](#web-page-rak3312-only)
- **RAK3312 only:** Bluetooth scanning stops 5 minutes after start-up to save battery
- Cumulative degree-days above 0 degC (`DEGREE_DAY_BASE_C`), integrated every sample from the air temperature and logged as `degree_days`. Not saved across resets
- Tipping bucket rain gauge (TR-525M) on `WB_IO3`: interrupt-driven tip counting with debounce, logged as tips per sample, running total, rainfall in mm and time since the last tip. A tip also counts as a rain signal for the state logic
- UTC timestamps from a u-blox GPS on every row: startup blocks until the GPS has the date and time, and the OLED shows `Waiting for GPS fix` with the satellite count and time waited
- One CSV row per sample, sent to the SD card (and Serial in debug mode)
- **ZEPHIRuS build:** two fan-motor samplers that take turns, started by rain, dryness and temperature, with every decision logged to `SAMPnnnn.CSV` and shown on the OLED (see [ZEPHIRuS sampler](#zephirus-sampler))
- **Bluetooth build (`ZEPHIRUS_SAMPLER 0`):** Bluetooth central: connects to up to 4 Nordic UART peripherals and sends each a rain summary line after every sample (see [Bluetooth broadcast](#bluetooth-broadcast-zephirus_sampler-0-build-only))
- A new SD file on every boot, so earlier logs are never touched
- 128x64 OLED status display

## Status

| Component | Tested |
|---|---|
| ADS1115 + PHYTOS31 | Yes (spray bottle, and a real rain log, `WET0002.CSV`) |
| Serial output | Yes |
| GPS timestamps | Yes |
| Bluetooth central + broadcast (v9; `ZEPHIRUS_SAMPLER 0` build) | Not yet. Compiled and the message values checked in a desktop test build only |
| Wetness logic (v8) | Run live on the device: `WET0003.CSV` and `WET0011.CSV` (65 gauge tips, 6.5 mm) |
| Activity rain signal and GPS wait (v10) | Replayed offline against three logs; GPS wait checked in a desktop test build only, not yet run live |
| TR-525M rain gauge | Logged live in `WET0003.CSV` (one tip). Tip counting and debounce are also checked in a desktop test build |
| RAK3312 (ESP32-S3) build | Not yet. The sketch compiles for both cores in a desktop test build with stand-in libraries; the NimBLE calls were written from the library's 2.x documentation and have not been compiled against the real libraries or run on hardware |
| SHT31-D air sensor, air-sensor fallback and `RAINLOG.TXT` diary | Not yet. Checked in a desktop test build with simulated sensors (SHT31 present, failing and recovering, missing; no card at start-up); not run on hardware |
| Web page, Wi-Fi button and 5-minute Bluetooth scan limit (RAK3312) | Not yet. Checked in a desktop test build with stand-in `WiFi`, `WebServer` and `NimBLE` libraries (button toggling, page and downloads, shutdown, auto-off, scan stop); not run on hardware, and not compiled against the real ESP32 libraries |
| Viewer Diary tab | Run with real tkinter against diaries from the desktop test build and a hand-made multi-start-up diary; not yet used with a diary from a real logger |
| ZEPHIRuS sampler: conditions, motor switching, `SAMPnnnn.CSV`, OLED row, diary lines (nRF and ESP32 builds) | Not yet. Compiled and run in a desktop test build with simulated rain, temperature and air-sensor faults (start, 6 h limit, stop on rain, stop on cold and resume, BME680 buffer, sensor loss, fans alternating, the two pins never both active). The earlier build, with both motors together, was reported working on the RAK4631; the one-at-a-time version has not been run on hardware |
| Both builds compile, and the rain log is identical with and without the sampler | Desktop test build only, with stand-in libraries, for both cores and both flag settings |
| Viewer: Sampler tab and timeline shading | Run with real tkinter against logs from the desktop test build, not yet against a real `SAMPnnnn.CSV` |
| RAK1921 OLED | Not yet |
| microSD logging | Not yet |

## Hardware

| Part | Purpose | Notes |
|---|---|---|
| RAK4631 **or** RAK3312 WisBlock Core + base board | MCU, BLE | nRF52840 (RAK4631) or ESP32-S3 (RAK3312). One sketch builds for both |
| METER PHYTOS31 | Leaf wetness | Analog output, ratiometric to its supply |
| [Adafruit ADS1115](https://www.adafruit.com/product/1085) | 16-bit ADC | I2C address `0x48` |
| Adafruit SHT31-D | Temperature / humidity, shielded outdoor sensor. **Optional**: if it is missing or fails, the BME680 is used instead | I2C address `0x44` (`0x45` if its ADR pad is tied high) |
| RAK1906 | Temperature / humidity (BME680), inside the box. Fallback air sensor | I2C address `0x76` |
| RAK13009 | Qwiic connector: the ADS1115 and SHT31-D connect to the base board through it | |
| RAK1921 | 128x64 OLED (SSD1306) | I2C |
| RAK15002 | microSD | |
| u-blox GNSS module | UTC time | I2C, e.g. RAK12500 |
| Texas Electronics TR-525M | Tipping bucket rain gauge | Reed switch, 0.1 mm per tip, on `WB_IO3` |

### The two cores

The sketch chooses the right code from the board you compile for. The differences are marked `BOARD DIFFERENCES` in the source:

| | RAK4631 | RAK3312 |
|---|---|---|
| Bluetooth stack | Bluefruit (`bluefruit.h`) | NimBLE-Arduino 2.x |
| `WB_IO2`, `WB_IO3`, `WB_IO6` | board package | board package, or GPIO 14, 41, 39 from the datasheet if it does not define them |
| SD card | `SD.begin()` | SPI pins named (CS 12, SCK 13, MISO 10, MOSI 11) and the card is unmounted when removed |
| Log file path in the code | `/RAINnnnn.CSV` | same. The ESP32 needs the leading `/` (the file is still `RAINnnnn.CSV` on the card), and it opens the file with `FILE_APPEND` because its `FILE_WRITE` erases the file |
| Connecting to a peripheral | handled inside the stack | done from the main loop; a connection attempt can hold up one sample by up to 5 s |
| CPU speed | 64 MHz | set to 80 MHz (`CPU_MHZ`) to save power |
| Bluetooth scanning | continuous | the first `BLE_SCAN_MINUTES` (5) after start-up, then never again until a reset |
| Wi-Fi and web page | none | open network and download page, switched by the user button (`WB_SW1`) |

**Power.** The ESP32-S3 draws considerably more than the nRF52840, mostly while its radio is busy. Bluetooth scanning therefore stops `BLE_SCAN_MINUTES` (5) after start-up, and Wi-Fi is off unless someone presses the button (and switches itself off after `WIFI_AUTO_OFF_MINUTES` without use). With both radios idle the logger should draw much less than with continuous scanning, but these are estimates, not measurements: log the real current before relying on them. While Wi-Fi is on, expect roughly an extra 80-120 mA, which is fine for minutes but not for days.

**After the scan window closes** the logger only keeps the Bluetooth receivers that were connected within it. A receiver that disconnects later (out of range, battery, reboot) is **not** found again until the logger restarts, so switch the receivers on before or soon after powering the logger.

### Wiring

```
PHYTOS31   supply  -> 3V3_S
           ground  -> GND
           signal  -> ADS1115 A0

ADS1115    VDD     -> 3V3_S
           GND     -> GND
           SDA/SCL -> WisBlock I2C bus, through the RAK13009 Qwiic connector

SHT31-D    VIN     -> same 3.3 V pin as the ADS1115
           GND     -> same GND pin
           SDA/SCL -> same SDA and SCL pins as the ADS1115 (shared I2C bus)

TR-525M    reed switch lead 1 -> WB_IO3
           reed switch lead 2 -> GND

ZEPHIRuS   MOSFET switch channel 1 input -> WB_IO4   (fan 1; RAK3312: GPIO 42)
(sampler)  MOSFET switch channel 2 input -> WB_IO5   (fan 2; RAK3312: GPIO 38)
           MOSFET board GND -> WisBlock GND
           fan motors powered from the battery through the MOSFET board
```

**Sampler outputs.** The firmware drives a pin HIGH to run its motor and LOW to stop it (`SAMPLER_ON_LEVEL`; set it to `LOW` if your board switches on a low input). Both pins are set LOW before anything else in `setup()`, so the motors are off during the GPS wait and after every reset. Fit a pull-down resistor (for example 10 kOhm) on each MOSFET input so the motors also stay off while the core is resetting or being programmed. Power the motors from the battery, not from the WisBlock, and check the MOSFET board's input voltage range against 3.3 V logic. Only two of the board's four channels are used.

**Connecting the SHT31-D.** The ADS1115 board is connected to the base board with a Qwiic cable plugged into the RAK13009. The SHT31-D joins the same bus: solder its four wires to a Qwiic cable (cut to length, or a Qwiic cable with one end removed) and connect them to the matching four ADS1115 pins. Qwiic colors are **black = GND, red = 3.3 V, blue = SDA, yellow = SCL**. The two boards then share the bus and power, so the SHT31-D needs nothing else. Every device on the bus has its own address (SHT31 `0x44`, ADS1115 `0x48`, OLED `0x3C`, BME680 `0x76`, GPS `0x42`), so they do not clash. Keep the cable short (under about 1 m) or the I2C signal degrades, and mount the sensor in a ventilated radiation shield, out of direct sun and rain. The SHT31-D's heater stays off.

The reed switch has no polarity. The sketch turns on the pin's internal pull-up, so no external resistor is needed. Check which two of the gauge's wires are the switch against its manual.

`3V3_S` is the switched sensor rail, enabled by the sketch through `WB_IO2`. It stays on permanently because the ADC and OLED share it. The PHYTOS31 output is a fraction of its supply voltage, so keep the supply steady: the millivolt thresholds below are only valid for the supply they were chosen at.

## Software setup

1. Pick the board package for your core:
   - **RAK4631:** install the **RAK nRF52 BSP** and select **WisCore RAK4631 Board**.
   - **RAK3312:** install Espressif's **esp32** board package (3.x) and select **RAKwireless RAK3112** (RAK's documentation lists the RAK3312 as supported under that board name). Set **USB CDC On Boot** to Enabled if you want Serial over USB.
2. Install these libraries from the Library Manager:
   - Adafruit ADS1X15
   - U8g2
   - Adafruit SHT31 Library
   - Adafruit BME680 Library (and Adafruit Unified Sensor)
   - SparkFun u-blox GNSS Arduino Library
   - **RAK3312 only:** NimBLE-Arduino, version 2.x

   `SD.h`, `Wire.h` and (RAK3312) `WiFi.h` and `WebServer.h` come with the board packages, and `bluefruit.h` comes with the RAK4631 one.
   **RAK3312 only:** NimBLE-Arduino allows 3 connections by default. To connect to 4 peripherals, set `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` to 4 in the library's `nimconfig.h`; otherwise the sketch uses the number the library allows and says so on Serial.
3. Open `rain_monitor/rain_monitor.ino` (the folder must keep the same name as the `.ino` file, an Arduino requirement) and upload.
4. With `#define DEBUG 1` (the default), open the Serial monitor at **115200 baud**. The sketch waits up to 3 seconds for it to connect. For deployment set `#define DEBUG 0` near the top of the sketch: Serial is then never started or used, and none of the status messages exist in the build.

## Configuration

All tunables are at the top of the sketch. Millivolt values are the sensor's output at the ADS1115 input.

| Constant | Default | Meaning |
|---|---|---|
| `SAMPLE_INTERVAL_MS` | 10000 | Time between readings and CSV rows |
| `ADC_GAIN` | `GAIN_TWO` | ADS1115 range, +/-2.048 V (see note below) |
| `ADC_AVERAGING_SAMPLES` | 8 | Reads averaged per sample |
| `WET_ON_MV` | 20 | Wet once the reading is this far above the dry baseline |
| `WET_OFF_MV` | 15 | Dry again below this (hysteresis) |
| `WET_START_MV` | 3 | The wet period is back-dated to when the signal was last within this of the baseline |
| `BASELINE_FOLLOW_MV` | 8 | While dry, drift smaller than this is followed (never during rain) |
| `BASELINE_SMOOTHING` | 0.05 | How fast the baseline follows, per sample |
| `DRY_FALLBACK_MV` | 350 | Baseline if the logger powers up on an already wet leaf |
| `RISE_WINDOW_SAMPLES` | 60 | Window for the rate test (60 x 10 s = 10 min) |
| `RAIN_RISE_MV` | 4 | A rise this big within the window counts as rain |
| `ZIGZAG_SAMPLES` | 6 | Samples in the zig-zag window (6 x 10 s = 1 minute). Short on purpose, so the signal stops soon after the rain does |
| `RAIN_ACTIVITY_MV` | 0.3 | Zig-zag per sample over that minute that counts as rain (see `activity_mv`) |
| `RAIN_HOLD_MS` | 30 min | Rain stays "active" this long after the last signal |
| `RAIN_GAUGE_PIN` | `WB_IO3` | Pin the rain gauge reed switch is wired to |
| `RAIN_GAUGE_MM_PER_TIP` | 0.1 | Rainfall per tip. 0.1 mm for the TR-525M |
| `TIP_DEBOUNCE_MS` | 50 | Closures this soon after a counted tip are ignored |
| `ZEPHIRUS_SAMPLER` | 1 | **Build flag.** 1 = sampler build, no Bluetooth. 0 = Bluetooth broadcast build, no sampler |
| `MAX_PERIPHERALS` | 4 | Bluetooth peripherals the logger stays connected to (Bluetooth build) |
| `SAMPLER_PINS` | `WB_IO4`, `WB_IO5` | The two MOSFET inputs: fan 1 and fan 2. Never both on at once |
| `SAMPLER_ON_LEVEL` | `HIGH` | Pin level that runs a motor |
| `SAMPLER_MIN_RAIN_24H_MM` | 2.5 | Start only if at least this much rain fell in the last 24 hours |
| `SAMPLER_MIN_DRY_MINUTES` | 120 | ...and at least this long has passed since the last rain signal |
| `SAMPLER_MAX_RUN_MINUTES` | 360 | Run at most this long (a budget refilled by the next rain) |
| `SAMPLER_FREEZING_C` | 0 | Stop at or below this air temperature (SHT31) |
| `SAMPLER_BME_BUFFER_C` | 3 | Added to the limit when only the BME680 (inside the warm box) is available |
| `SAMPLER_WARM_MARGIN_C` | 0.5 | Extra margin needed to start (not to keep running), so the motors do not chatter around freezing |
| `RAIN_HISTORY_HOURS` | 24 | Window for the rain total in the broadcast |
| `DEGREE_DAY_BASE_C` | 0 | Degree-days count air temperature above this |
| `SHT31_I2C_ADDRESS` | `0x44` | Use `0x45` if the SHT31-D's ADR pad is tied high |
| `SHT_RETRY_MS` | 60000 | How often a missing or failed SHT31 is looked for again (the BME680 is used meanwhile) |
| `NOTES_STATUS_MINUTES` | 60 | How often a status note is added to the diary file |
| `BLE_SCAN_MINUTES` | 5 | **RAK3312 only.** Bluetooth scanning stops this long after start-up and does not start again until a reset |
| `WIFI_BUTTON_PIN` | `WB_SW1` | **RAK3312 only.** Pin of the user button that turns Wi-Fi and the web page on and off (see [the button](#the-button)) |
| `WIFI_BUTTON_PRESSED` | `LOW` | Pin level while the button is pressed |
| `BUTTON_DEBOUNCE_MS` | 50 | Button changes shorter than this are ignored |
| `WIFI_AUTO_OFF_MINUTES` | 30 | Wi-Fi switches itself off after this long with no web page request, so a forgotten press does not drain the battery |
| `GPS_RESYNC_MINUTES` | 360 | How often the sleeping GPS wakes to correct the internal clock |
| `GPS_RETRY_MINUTES` | 30 | Sleep time before trying again after a wake-up found no fix |
| `GPS_SYNC_TIMEOUT_S` | 180 | How long a wake-up waits for the time before giving up |
| `GPS_MAX_CLOCK_ERROR_S` | 60 | A GPS time further than this from the internal clock is treated as stale and ignored |

**Why `GAIN_TWO`:** the PHYTOS31 can output up to about half its supply (~1.65 V). `GAIN_FOUR` (+/-1.024 V) would clip a fully wet reading.

**Check the thresholds against your own data.** `RAIN_RISE_MV`, `RAIN_ACTIVITY_MV` and the wet thresholds were chosen from three logs. Only `WET0011.CSV` has a gauge record that covers the rain it contains, so treat them as a good starting point, not a calibration. The `rain_sig`, `rise10m_mv` and `activity_mv` columns exist so you can re-tune them offline.

## How it works

Two independent questions are answered at every 10-second sample.

### Is the leaf wet? (level test)

The **baseline** is the dry level. While the leaf is dry it creeps along with slow drift (temperature, dirt) but is frozen whenever rain is active. The leaf is **wet** once the reading is `WET_ON_MV` above the baseline, and **dry** again below `WET_OFF_MV`. The wet period is back-dated to the last moment the signal was within `WET_START_MV` of the baseline, so `wet_dur_s` includes the slow start. When a wet period ends, the baseline is re-learned from where the signal settled.

### Is water arriving? (rate test)

A sample is a **rain signal** (`rain_sig` column) if any of these is true:

- the reading has risen by `RAIN_RISE_MV` or more over the last 10 minutes;
- the reading has been zig-zagging: over the last minute, the distance it traveled minus its net change, per sample (`activity_mv`), is at least `RAIN_ACTIVITY_MV`. This catches steady or heavy rain on an already wet sensor, where the level has stopped rising but drops keep landing and running off. A smooth rise or fall, such as a leaf drying quickly indoors, scores zero;
- the gauge tipped.

Dew, temperature drift and drying are far slower and smoother than that. Each signal restarts `since_rain_s`, and rain is "active" for `RAIN_HOLD_MS` after the last one.

### States

| State | Meaning |
|---|---|
| `DRY` | Leaf at its baseline |
| `RAIN` | Wet, and a rain signal occurred in the last `RAIN_HOLD_MS` |
| `WET` | Wet, rain was seen in this wet period but not recently (also used when the logger boots on a wet leaf) |
| `DEW` | Wet, and no rain signal at all during this wet period |

### Start-up

At power-up the first reading is the baseline. If it is already `WET_ON_MV` or more above `DRY_FALLBACK_MV`, the leaf is treated as wet with `DRY_FALLBACK_MV` as the baseline.

### What the logs showed

`WET0003.CSV` (v7 firmware, about 15 h, 0.1 mm gauge):

- The sensor was installed and booted outdoors in wet conditions. It read a dry 361-364 mV for the first 40 minutes, then rose in a small step at 06:12 UTC and a fast ramp (+57 mV in 5 minutes) from 06:25, flattening near 505 mV by 07:05. This was observed light rain. The gauge recorded nothing for it, because the total was under one 0.1 mm tip.
- The leaf stayed wet all night and through a cloudy morning. It began drying only when the sun came out near the end of the log (about 17:00-20:50 UTC, 505 to 439 mV) and was still not dry when the log was pulled. So the sustained high reading was real wetness, not a stuck sensor.
- The only gauge tip was at 09:37 UTC (01:37 local), and the leaf had risen about 4 mV a few minutes earlier. A light event at about 09:30-10:35 raised it a further 20 mV in small 3-5 mV steps.
- Once wet, the signal moves in discrete steps of a few mV (up when water arrives, down by 10-14 mV when a drop runs off, for example at 13:15-13:25). It is quiet otherwise: the 60-second noise is under 0.2 mV.
- With the sensor wet, mV correlated with air temperature at -0.83, and the evening decline (505 to 439 mV from 17:00 to 20:50) happens while the air warms. Drying is slow.
- v7's 15-minute steps averaged the first ramp into one +15.7 mV step, which is below its 100 mV rain threshold, so it was labeled WET, not RAIN, and never ended.

Replaying v8 on this log: DRY to RAIN at 06:26 UTC (back-dated to 06:12), then candidate rain signals at 08:06, 09:31, 11:33, 12:30 and 14:45. The 08:06, 11:33, 12:30 and 14:45 signals are single steps of 3-5 mV and **have no independent confirmation**, so they may be light rain or may be droplet movement or temperature. On `WET0002.CSV` (heavy rain) v8 detects wetting at 22:03 UTC, with the first rain signal at about 21:41.

`WET0011.CSV` (v8 firmware, about 10 h, 65 tips = 6.5 mm) is the first log with a gauge record that covers real rain:

- **Event 1, from about 06:36 UTC.** The leaf rose from 364 to 560 mV in about an hour as the first 1.4 mm fell, then stayed at 560 mV through the lull. The first tip (06:55) came about 20 minutes after the leaf began to climb.
- **Lull, about 08:30-09:50.** The gauge was silent and the leaf flat at 560 mV, with 1.2 hours and no false rain signals. Wet, rain-free leaf noise is under 0.1 mV.
- **Event 2, from about 09:55.** The leaf crept up 16 mV about 40 minutes before the next tip (10:34), which looks like light rain that was too little for the gauge. Heavy rain followed from about 11:30 to 15:30 (51 tips, tips every 2-5 minutes).
- **The reading is not capped at 560 mV.** It rose to 650-680 mV in the heaviest rain, so more water on the sensor means a higher reading.
- **Every tip fell inside a RAIN period**, and the state ended RAIN 30 minutes after the last signal. The longest gap between rain signals inside an event was 27 minutes (the end of event 1), which is why `RAIN_HOLD_MS` is 30 minutes.
- **Leaf activity tracks rain rate.** Per 10 minutes, the average change between samples (the first version of `activity_mv`) was 0.4 mV with no tips, 0.9 with one tip, about 2 with two or three tips, and 3.4 with four or five (correlation 0.75). The zig-zag version used in v10 correlates just as well (0.76, measured over 10-minute windows) but ignores smooth trends, which is why v10 uses it as a rain signal, and it may later give a rain-rate estimate finer than the gauge's 0.1 mm.
- **No other signal was needed for detection.** Replaying v10 on this log gives the same RAIN/WET periods as v8: DRY to RAIN at 06:46, RAIN to WET at 08:57, WET to RAIN at 09:55. The activity signal fills gaps (steady rain, and a falling reading during run-off) and changes the older logs: it extends WET0003's first RAIN period to 07:53, and finds extra, unconfirmed RAIN periods there at 12:25 and 15:30, and no longer treats the smooth 33 mV fall at 01:33 UTC in `WET0002.CSV` as rain.

### Rain gauge

Each tip of the bucket closes a reed switch, which pulls `WB_IO3` low. A falling-edge interrupt counts it, ignoring any closure within `TIP_DEBOUNCE_MS` of the last counted tip. According to the LI-COR and Campbell Scientific documentation for this gauge, the switch stays closed for about 135 ms per tip and bounces for under 1 ms, so counting only the falling edge and a 50 ms window gives one count per tip. Every 10-second row logs the tips since the previous row, the running total (and rainfall in mm), and the seconds since the last tip.

A tip counts as a rain signal (`rain_sig` bit 2) and restarts `since_rain_s`. A tip only happens at 0.1 mm, so drizzle and the start of light rain are invisible to the gauge: the leaf sensor responds first. Counts restart at zero on every reset.

### Dew vs the air sensor

The air readings are logged for context only: **no classification uses them**.

Which sensor supplies them is decided automatically. If the shielded SHT31-D is present and giving sensible values, its readings are used. If it is not detected at start-up, or stops answering, the BME680 inside the sealed box is used instead (its readings run warm in sun and lag the weather, so treat them as a rough guide). A missing SHT31 is looked for again every `SHT_RETRY_MS`, so one that is plugged in later, or recovers, is picked up without a restart. Only the sensor in use is read, to save power. If neither answers, the air columns are `nan`.

You can see which one is in use in three places: the end of OLED row 0 (`SHT` or `BME`), the `air_sensor` column of every CSV row, and the viewer (orange lines for the SHT31, brown for the BME680, and the share of each in the Overview).

This is a heuristic from one leaf sensor. It cannot distinguish every case (see Limitations).

## Web page (RAK3312 only)

The RAK3312 can host a small web page so you can copy the log files with a phone or laptop, without taking the SD card out. It is **off by default** and costs battery while on, so it is meant for a visit to the vineyard, not for continuous use.

**To use it**

1. Press the user button (`WB_SW1` on the RAK19001) once. The OLED rows 4 and 5 now show the network name and the address. The diary notes the time.
2. On your phone or laptop join the open Wi-Fi network **`RainMonitor-XXXX`** (the last four characters are from the device, so each logger has its own name). There is **no password**.
3. Open **http://192.168.4.1** in a browser. (Some phones say the network has no internet and offer to drop it: keep it.)
4. The page shows the status (time, leaf state, air, rain in the last 24 hours, time since rain) and a list of the files on the card with their sizes. Tap a file to download it: the `RAINnnnn.CSV` logs and the `RAINLOG.TXT` diary.
5. When done, tap **Turn off Wi-Fi and this page** at the bottom of the page, or press the button again. The network disappears.

Wi-Fi also switches itself off after `WIFI_AUTO_OFF_MINUTES` (30) without any request. This was not part of the original request; it is a battery safeguard you can raise or set to a very large number.

**Things to know**

- **No authentication.** Anyone within Wi-Fi range while it is on can download the files and shut it down. The files only hold weather data and the logger's location, but do not leave it on in a public place. Only `RAIN*.CSV` and `RAIN*.TXT` files can be downloaded.
- **Measuring pauses during a download.** The web server runs in the main loop, so a large file stops sampling and Bluetooth sending for as long as the download takes (a few seconds for a day of data, longer for many weeks). Rows sampled in the gap are missed. Download between samples of interest, and keep files small by restarting the logger now and then (each start makes a new file).
- **The file being written right now** can be downloaded too. It is complete up to the last row written.
- **The Wi-Fi radio and the Bluetooth radio share one antenna** in the ESP32-S3, so Bluetooth traffic may be slower while the web page is on.

### The button

The sketch uses `WB_SW1`, the user button on the RAK19001 base board. RAK's documentation lists that button for the RAK4631 and RAK11200 cores, and the RAK3312 datasheet does not give the pin a GPIO number, so **it is not confirmed that the button reaches the RAK3312.** If the Wi-Fi never starts when you press it:

- check whether your board package defines `WB_SW1` (the sketch compiles either way). If it does not, the sketch falls back to GPIO 21 (`WB_IO1`), active low, with the internal pull-up (`WB_IO5` is a sampler motor pin);
- if neither works, wire a push button between `WB_IO1` and GND (any other free pin works too: set `WIFI_BUTTON_PIN`);
- if your button is active high, set `WIFI_BUTTON_PRESSED` to `HIGH`.

This is untested on hardware.

## ZEPHIRuS sampler

In the default build (`ZEPHIRUS_SAMPLER 1`) the logger also controls two fan-motor samplers. **Only one fan runs at a time** (together they cannot draw enough power for the airflow), and the two take turns. **Bluetooth is not compiled in** in this build. Set `ZEPHIRUS_SAMPLER` to `0` for the rain monitor with the Bluetooth broadcast (no sampler); all the Bluetooth code is still in the sketch.

### Which fan, and when

- **Fan 1** (WB_IO4) takes the first sampling after power-on. After each rain, the **other fan** takes the next one, so they alternate: 1, 2, 1, 2...
- A sampling event is a start that follows rain. If the cold interrupts a run and it carries on later (same rain, run time left in the budget), it **keeps the same fan**, so one rain is sampled on one fan. A run that rain itself interrupts counts as that fan's turn, and the next start uses the other fan.
- The other fan is switched off *before* the next is switched on, so the pins are never both active, even for an instant.
- The turn order restarts at fan 1 after a reset (it is not stored), so after a power cycle fan 1 is used first again.
- The CSV, the diary, the OLED and the viewer all say which fan ran and for how long (below).

### When a fan runs

The next fan starts when **all** of these are true (checked every 10 seconds):

1. It is **not raining**: the leaf state is not `RAIN` and there is no rain signal in this sample.
2. At least **2.5 mm** of rain fell in the last 24 hours (the gauge total).
3. At least **2 hours** have passed since the last rain signal (leaf or gauge). A rain event counts as ended at its last rain signal.
4. The air is **above freezing**: above 0.5 degC by the SHT31, or above 3.5 degC by the BME680 (which sits inside the warm box, so it gets a 3 degC buffer; the 0.5 degC is a start margin). If no air sensor works, no fan starts.
5. The run time allowed has not been used up (see below).

The running fan stops when any of these happens:

- it **starts to rain** (any rain signal, or the state becomes `RAIN`);
- the air temperature **falls to freezing** (0 degC by the SHT31, 3 degC by the BME680) **or cannot be read**;
- they have run for **6 hours**.

Conditions 2 and 3 are only needed to start. Once running, the motors are not stopped if the 24-hour rain total slides below 2.5 mm.

**Run budget (an interpretation to check).** "Up to 6 hours" is applied as a budget of 6 hours of fan time **per rain**. A run that the cold cuts short resumes when it warms up and uses what is left. A finished 6-hour run is not repeated until it has rained again. Any new rain signal refills the budget, so if a shower stops a run and the conditions are met again two dry hours later, there is a fresh 6 hours.

**Rain total is since power-on.** The gauge total and "time since rain" restart at zero on a reset, so after a power loss the samplers cannot start until 2.5 mm has fallen since the restart.

### What you see

- **OLED row 0** shows `SMP` while a fan runs. **Row 3** (the wet/dry time row of the other build) is the sampler row: while running, `SAMP F2 1h 12m /6h` (`F2` = fan 2); otherwise it cycles every 10 seconds through what is missing first (`Samp: low 24h rain`, `Samp: rain too recent`, `Samp: too cold`, `Samp: raining`, `Samp: no air temp`, `Samp: run limit used`), which fan ran last and for how long (`Last F1 ran 2h 10m`), how long ago it ended (`Ended 3h 05m ago`) and which fan is next (`Next: fan 2`). The start-up summary says `Samplers: off, ready`.
- **`SAMPnnnn.CSV`**, one row per sample, with the **same number** as the `RAINnnnn.CSV` it belongs to (a new pair on every boot or card insertion).
- **The diary** (`RAINLOG.TXT`) gets a line for every start (which fan, and the rain, dryness and temperature that allowed it) and every stop (which fan, the reason, the run time, and the running totals for fan 1 and fan 2), and the hourly note says which fan is running, or what the last run was, which fan is next and why it is waiting.

### `SAMPnnnn.CSV` columns

| # | Column | Description |
|---|---|---|
| 1-2 | `date`, `time` | UTC, from the GPS-synchronized clock |
| 3 | `uptime_s` | Seconds since power-on |
| 4 | `sampler` | `1` while a fan is on, `0` when off (the state after this sample's decision) |
| 5 | `fan` | Which fan is on: `1`, `2`, or `0` when none |
| 6 | `event` | `START` on the row where they start, or `STOP_RAIN`, `STOP_COLD`, `STOP_NO_TEMP`, `STOP_TIME_UP` where they stop. Empty otherwise |
| 7 | `waiting_for` | `running`, or the first condition not met: `raining`, `low 24h rain`, `rain too recent`, `no air temp`, `too cold`, `run limit used` |
| 8-12 | `not_raining`, `rain24h_ok`, `dry_long_ok`, `temp_ok`, `budget_ok` | `1` when that condition is met at this sample |
| 13 | `rain_24h_mm` | Gauge rainfall over the last 24 hours (since power-on if less) |
| 14 | `since_rain_s` | Seconds since the last rain signal; **`-1` if none since power-on** (the RAIN file uses 0 for that) |
| 15 | `temp_c` | Air temperature used for the decision (`nan` if none) |
| 16 | `temp_limit_c` | The limit it was compared with: 0 or 3, plus 0.5 while not running |
| 17 | `air_sensor` | `SHT31`, `BME680` or `none` |
| 18 | `run_s` | Seconds the current run has lasted (0 when off) |
| 19 | `budget_used_s` | Fan time used since the last rain, including the current run |
| 20 | `total_run_s` | Fan time since power-on (both fans), including the current run |
| 21-22 | `fan1_run_s`, `fan2_run_s` | Run time of each fan since power-on, including the current run |
| 23 | `runs` | Number of runs started since power-on |

The row where a run stops shows `sampler` 0, `fan` 0 and `run_s` 0, with the stop reason in `event`. Logs written before the fans took turns have no `fan` column; the viewer shows those runs as "both fans (older log)". If the card is removed and put back mid-run, the new `SAMPnnnn.CSV` starts with `sampler` 1 and no `START` event.

### Safety notes

- The fans are switched off at every reset and before the GPS wait, but nothing outside the sketch enforces the 6-hour limit. If the program hangs while they are on, they stay on until the next reset. Consider a hardware timer or a fuse if that matters.
- The decision is made once per 10-second sample, so a start or stop can be up to about 10 seconds late.
- Everything above is untested on hardware.

## Output

### OLED (6 rows)

| Row | Shows | Example |
|---|---|---|
| 0 | State, warnings, connected BLE peripherals, air sensor in use (`SHT` = SHT31, `BME` = BME680, `--` = none) | `RAIN !GPS P2 SHT` |
| 1 | Leaf reading and baseline, in mV | `542 mV base 354` |
| 2 | Temp, RH, dew point | `14.2C 95% dp13.5` |
| 3 | Time wet or dry | `Wet for 1h 12m` |
| 4 | Time since rain was last detected (leaf rise or gauge tip) | `Rain 4h 10m ago` |
| 5 | Rain gauge total and time since its last tip | `Gauge 12.3mm 4m 05s` |

While the Wi-Fi is on (RAK3312), rows 4 and 5 show `SSID RainMonitor-XXXX` and `http://192.168.4.1` instead of the rain and gauge lines.

Warnings on row 0: `!SD` means there is no card logging (missing, removed, or failed to start), `!GPS` means the clock was never set from the GPS (it should not appear in normal use).

At the end of start-up a summary is shown for four seconds: which air sensor is in use (`Air: SHT31 (in use)`, `Air: BME680 (no SHT31)` or `Air: no sensor found`), the log file name or `SD: no card`, GPS satellites and Bluetooth status.

While waiting for the GPS at startup the display shows `Waiting for GPS fix`, the number of satellites in view, and how long it has been waiting. Nothing is logged until the fix arrives.

### Serial and SD card

The RAK15002 card-detect switch (WB_IO6) is watched continuously. A device booted with no card starts logging as soon as one is inserted, into a new `RAINnnnn.CSV` file with its own header. Removing the card stops writes at once, and putting a card back starts yet another new file. Rows sampled while no card is in are not saved (they still go to Serial in debug builds), and the switch must hold steady for half a second, so vibration does not create stray files. The pin, its polarity and the timings are `SD_DETECT_PIN`, `SD_DETECT_DEBOUNCE_MS` and `SD_RETRY_MS`; the polarity (low = inserted) is from the RAK15002 datasheet and has only been tested in a desktop build, so confirm `!SD` clears when you insert a card.


Each sample produces one CSV row. Serial (debug builds only) prints the header at boot. Every boot starts a **new SD file** (`RAIN0001.CSV`, `RAIN0002.CSV`, ...) with the header as its first line; existing files are never appended to. In debug builds the chosen name is printed on Serial at startup (`# Logging to WET0003.CSV`). File names use the 8.3 format so they work with any SD library. Lines starting with `#` on Serial are status messages, not data.

### Diary file (`RAINLOG.TXT`)

Besides the CSV data files, the logger keeps a plain-language diary on the card, written for people rather than for programs. It is **one file for all start-ups**: new entries are always added at the end, and it is never erased. It contains:

- **A block at every start-up** with the date and time, why it restarted (power switched on, power dipped, software crash, watchdog reset, reset button), the program and board, **which CSV file this run is writing**, the GPS location (latitude, longitude, altitude, accuracy, a map link), and the state of every part: leaf sensor, which air sensor is in use, SHT31, BME680, rain gauge, GPS, display, memory card and Bluetooth.
- **An hourly note** (`NOTES_STATUS_MINUTES`): leaf state, air reading and which sensor gave it, rain in the last 24 hours, time since rain, receivers connected, and how long the monitor has been running.
- **A line when something notable happens**: the leaf state changes (rain started, leaf dried, dew), the air sensor changes between SHT31 and BME680, a Bluetooth receiver connects or drops, the GPS re-syncs the clock or cannot find the time, and a memory card is put back (with the CSV file it now writes to). A card removal cannot be written to the card, so it is reported when the card returns. On the RAK3312 the Wi-Fi being switched on or off (and by what: button, web page or time-out) and the end of Bluetooth scanning are also noted, and the start-up block lists these settings.

Times are UTC. If no card is in at start-up, the start-up block is written when a card is first inserted, with a note saying so. Example:

```
==================================================================
RAIN MONITOR STARTED
  Started              : 2026-11-13 05:06:07 UTC
  Why it started       : power was switched on or reconnected
  Program              : Rain Monitor for the RAK3312, built Dec  1 2026 00:56:43
  Measurements go to   : RAIN0012.CSV  (one row every 10 seconds)
  Location (GPS)       : 38.40123 N, 122.81234 W, 85 m above sea level, accurate to about 3 m
                         9 satellites. Map: https://maps.google.com/?q=38.40123,-122.81234
  Sensors:
    Leaf wetness       : working (reading 360 mV)
    Air sensor in use  : SHT31 (the shielded sensor): 18.0 C, 70 % humidity
    SHT31 (shielded)   : working
    BME680 (in box)    : working
    ...
==================================================================
[2026-11-13 05:26:17 UTC] Air sensor changed. Now using: BME680 (inside the box, so less accurate): 24.5 C, 40 % humidity.
[2026-11-13 06:06:17 UTC] Hourly check: leaf DRY (360 mV); air 18.0 C, 70 % (SHT31); rain in last 24 h 0.0 mm; ...
```

The "why it started" line is a best guess from the processor's reset flags (the nRF52840 cannot distinguish a power dip from a normal power-on). The GPS position is refreshed only when the GPS is awake, at start-up and at each clock re-sync.

### Bluetooth broadcast (`ZEPHIRUS_SAMPLER 0` build only)

The logger is a BLE **central**: it scans for devices that offer the Nordic UART service, connects to up to `MAX_PERIPHERALS` (4) of them, and after every sample writes each one a single line (10 s apart by default):

```
raining,rain_24h_mm,seconds_since_last_rain
0,2.5,7200
```

| Field | Meaning |
|---|---|
| `raining` | `1` while the state is `RAIN`, otherwise `0` |
| `rain_24h_mm` | Rain gauge total over the last 24 hours, in 0.1 mm steps. Counts from power-on if the logger has run for less than 24 hours. The window is in whole hours, so it covers 23-24 hours. |
| `seconds_since_last_rain` | Seconds since the last rain signal (leaf or gauge), the same value as `since_rain_s` in the CSV and the OLED. It keeps counting while `raining` is still 1, because rain stays "active" for `RAIN_HOLD_MS` after the last signal. `-1` if no rain has been seen since power-on. |

The example means: not raining, 2.5 mm in the past 24 hours, last rain signal 2 hours ago. The rain total comes from the gauge only, which cannot see drizzle under 0.1 mm, so light leaf-sensor rain events will show `raining = 1` without adding to the total.

Both cores behave the same way on the air (Nordic UART service, one `\r\n`-terminated line per sample). Because the logger is a central it no longer advertises, so it cannot be reached by a phone, and **BLE firmware updates (DFU) and the old UART row stream are gone**. Upload over USB.

## CSV reference

```
date,time,uptime_s,mv,state,baseline_mv,above_base_mv,rise10m_mv,activity_mv,rain_sig,wet_dur_s,since_wet_s,since_rain_s,wet_total_s,temp_c,rh_pct,dewpt_c,tips,tips_total,rain_mm,since_tip_s,degree_days,air_sensor
```

Rows come every 10 seconds and every column is decided at that rate. `tips` is rain gauge tips since the previous row.

### Example rows

Dry leaf, GPS time available:

```
2026-11-18,05:55:50,370,363.6,DRY,363.6,0.0,0.0,0.01,0,0,0,0,0,10.6,66.2,4.6,0,0,0.0,0,0.00,SHT31
```

The first gauge tip of the rain in `WET0011.CSV` (leaf and gauge both signal rain):

```
2026-11-18,06:55:49,3850,453.4,RAIN,364.3,89.1,76.9,1.47,3,750,0,0,750,10.0,61.2,2.8,1,1,0.1,1,0.45,BME680
```

### Columns

| # | Column | Unit | Description |
|---|---|---|---|
| 1 | `date` | `YYYY-MM-DD` | UTC date from the GPS-synchronized clock. |
| 2 | `time` | `HH:MM:SS` | UTC time from the GPS-synchronized clock. |
| 3 | `uptime_s` | s | Seconds since power-on. Always present. Wraps after about 49.7 days. |
| 4 | `mv` | mV | PHYTOS31 output at ADS1115 A0, average of 8 reads. The live measurement. |
| 5 | `state` | text | `DRY`, `DEW`, `RAIN` or `WET`. Updated every sample. |
| 6 | `baseline_mv` | mV | The dry level. Follows slow drift while dry; frozen while wet or while rain is active. |
| 7 | `above_base_mv` | mV | `mv` minus `baseline_mv`. The level the wet test uses. |
| 8 | `rise10m_mv` | mV | `mv` minus the reading 10 minutes earlier. The rate the rain test uses. |
| 9 | `activity_mv` | mV | Zig-zag over the last minute: the distance the reading traveled minus its net change, divided by the 5 steps. 0 for a smooth rise or fall. The test uses this for rain. |
| 10 | `rain_sig` | 0-3 | Rain signal this sample: 1 = leaf (rise reached `RAIN_RISE_MV` or activity reached `RAIN_ACTIVITY_MV`), 2 = gauge tip, 3 = both, 0 = none. |
| 11 | `wet_dur_s` | s | Length of the current wet period, back-dated to when the signal began leaving the baseline. 0 when dry. |
| 12 | `since_wet_s` | s | Time since the last wet period ended. 0 while wet or if the leaf has never been wet since boot. |
| 13 | `since_rain_s` | s | Time since the last rain signal. 0 means none has been seen since boot. |
| 14 | `wet_total_s` | s | Total wet time since boot, including the current wet period. |
| 15 | `temp_c` | degC | Air temperature from the sensor named in `air_sensor` (the SHT31 when it is working, otherwise the BME680 inside the enclosure). `nan` if neither answers. |
| 16 | `rh_pct` | %RH | Relative humidity from the same sensor. `nan` if neither answers. |
| 17 | `dewpt_c` | degC | Dew point (Magnus formula) from the two values above. `nan` if the sensor is missing. |
| 18 | `tips` | count | Rain gauge tips since the previous row (normally 10 s earlier). |
| 19 | `tips_total` | count | Tips since power-on. |
| 20 | `rain_mm` | mm | `tips_total` x 0.1 mm. Rainfall since power-on. |
| 21 | `since_tip_s` | s | Seconds since the last counted tip. 0 if there has been none since boot (check `tips_total`). |
| 22 | `degree_days` | degC-days | Cumulative degree-days above `DEGREE_DAY_BASE_C` (0 degC) since power-on: 1 means 1 degC above the base for 24 hours. Added up every sample from `temp_c`; samples with no valid temperature add nothing. Subtract the value at the start and end of a day to get that day's total. |
| 23 | `air_sensor` | text | Which sensor `temp_c` and `rh_pct` (and `dewpt_c`) in this row came from: `SHT31`, `BME680` (fallback) or `none`. Logs written before this column existed always used the BME680; the viewer assumes that. |

### Reading the columns together

- **Zeros are ambiguous.** `since_wet_s = 0` means "currently wet" or "never wet"; `since_rain_s = 0` means "no rain seen" (it counts up from 0 right after rain, so check `state`).
- **`since_rain_s` means "last rain signal", not "last drop".** A rain signal needs a rise of `RAIN_RISE_MV` in 10 minutes, so steady rain on an already saturated sensor may not register.
- **Wetness can last for hours after rain.** `state` goes from `RAIN` to `WET` 30 minutes after the last signal, and stays wet until the reading returns near `baseline_mv`. Use `since_rain_s` for how long ago it rained.
- **Tuning offline:** filter `rain_sig > 0` and compare against `tips` and your own weather record. If dry-weather noise or temperature drift produces false signals, raise `RAIN_RISE_MV`; if known light rain is missed, lower it.
- **Temperature:** in `WET0003.CSV` the dry reading drifted by roughly -1 mV per degC (rough, from a few degrees of range). Keep `WET_OFF_MV` above that drift over a day's temperature swing.
- **Disease models** need wet *hours* and temperature, not instantaneous wetness: use `wet_dur_s` (or sum rows where `state` is not `DRY`) with an air temperature from a representative sensor.

### Quick analysis (Python)

```python
import pandas as pd

df = pd.read_csv("RAIN0001.CSV", parse_dates={"timestamp": ["date", "time"]})
df = df.dropna(subset=["timestamp"]).set_index("timestamp")

interval_h = 10 / 3600                      # SAMPLE_INTERVAL_MS in hours
wet = df["state"] != "DRY"
daily_wet_hours = wet.resample("D").sum() * interval_h
print(daily_wet_hours)
```

## Viewing the logs

`viewer/rain_monitor_viewer.py` is a desktop app (Python, tkinter, matplotlib) that opens the CSV files and plots them.

```
pip install -r viewer/requirements.txt
python viewer/rain_monitor_viewer.py                     # then Open CSV...
python viewer/rain_monitor_viewer.py RAIN0003.CSV        # open a log directly
python viewer/rain_monitor_viewer.py RAIN0003.CSV --diary RAINLOG.TXT   # and a diary
python viewer/rain_monitor_viewer.py RAIN0003.CSV --sampler SAMP0003.CSV # normally found by itself
python viewer/rain_monitor_viewer.py RAIN0003.CSV --png plots/   # no window: save every plot as a PNG
```

tkinter comes with most Python installs (on Debian/Ubuntu: `sudo apt install python3-tk`). It reads `RAINnnnn.CSV` and also the older `WETnnnn.CSV` logs from every firmware version that has a leaf reading, and fills in anything an older log lacks (for example it replays the rain test on logs from before `rain_sig` existed). Times in the logs are UTC. The "Show times as UTC +" box shifts every plot and table to your local time. The air readings are drawn in orange when they came from the SHT31 and brown when the logger had fallen back to the BME680 in the box (from the `air_sensor` column; older logs are all brown), and the Overview says what share of the log each sensor supplied.

| Tab | What it shows |
|---|---|
| Help | What the device measures, the color key, a glossary, and a guide to each tab |
| Overview | The log in plain words, a summary (rain, wet time, events, air) and a day-by-day table |
| Timeline | Leaf reading shaded by state (RAIN, WET, DEW) with gauge tips, rain per 10 minutes and the running total, the rain evidence the firmware sees, and the air |
| Sampler | The ZEPHIRuS samplers: a table of runs (which fan, start, end, minutes, why it ended, rain and air at the start) and a plot with fan 1 runs shaded green and fan 2 runs purple over rain per 10 minutes, the 24-hour rain total, air temperature against the limit the logger used, and strips showing when each fan ran and which of the start conditions were met at each moment. Loads by itself when `SAMPnnnn.CSV` is next to the `RAINnnnn.CSV` you open (same number); you can also choose one with **Open sampler log...** or open a `SAMP` file directly. The Overview gains a paragraph on the samplers, and the Timeline gets green/purple shading and a samplers strip. The Overview lists run time per fan |
| Diary | The logger's diary (`RAINLOG.TXT`). A list of start-ups (when, why, which CSV file, how many sensors were missing), and below it the details of the one you select: position, sensors, settings and every event until the next start-up, with filters (hourly checks, leaf changes, sensors, Bluetooth, GPS, memory card, Wi-Fi). It loads by itself when `RAINLOG.TXT` is in the same folder as the CSV you open, the start-up that wrote the open log is highlighted and selected, and **Open diary...** loads one from anywhere. Times are shown in your local offset |
| Rain events | Every rain event with its tips, duration, how many minutes the leaf noticed the rain before the gauge did, and a zoomed plot of the one you click. Events with no tip are the light rain or drizzle the gauge missed (or false alarms) |
| Rain intensity | Leaf zig-zag against the gauge's rain rate, and hour by hour |
| Day by hour | One row per day, one cell per hour: dry, wet or raining, with gauge tips drawn on top |
| Temperature and degree-days | Air temperature and dew point, cumulative degree-days, and degree-days per day |
| Tune the detector | Sliders for the rain thresholds (`RAIN_RISE_MV`, `RAIN_ACTIVITY_MV`, the two windows and the hold time). The leaf-only rain test is replayed live, and a scorecard shows how many gauge tips it caught, how many rain periods had no tip, and how far ahead of the gauge the leaf notices rain |

**Built-in help for new users:**

- a **Help** tab (the first tab when you launch without a file) that explains what the device measures, the color key, a glossary (mV, baseline, rain signal, zig-zag, hold, degree-days and so on), a section per tab on what to look for, and things to keep in mind;
- a **color key** in the top bar on every tab (DRY, WET, DEW, RAIN and the orange gauge tip), with a hover note on each;
- a short **note at the top of every tab** saying what you are looking at, with a **More help** button (or press F1) that jumps to the matching Help section; the **Help** menu has the same entries;
- an **"In plain words"** paragraph at the top of the Overview tab that describes the open log in a few sentences;
- **hover tips** on the time-offset box, the event-merge box and every tuning slider.

Every plot has the matplotlib toolbar (zoom, pan, save as PNG). The "Tune the detector" tab is the quickest way to check a threshold against a log with real gauge data before changing it in the sketch.

## Limitations

- **Degree-days are only as good as `temp_c`.** With the SHT31 they follow the open air. Any stretch on the BME680 fallback (see `air_sensor`) reads warmer than the air in sun and lags the weather, so those degree-days run high. Switching sensors mid-log also makes the temperature jump. The total restarts at zero on every reset, so deploy on stable power or add the previous total back when analysing.
- **Rain gauge counts are since boot.** A reset sets `tips_total` and `rain_mm` back to zero. A bucket that has not yet tipped holds some water, so the log lags the actual rain by up to 0.1 mm and by the time the next tip takes.
- **No real-time clock.** Durations and `uptime_s` restart at every reset, and so do the baseline and totals. Real dates come from the GPS, and startup waits for it.
- **GPS sleeps to save power.** After the first fix the GPS is put into its backup (off) mode, which saves roughly 25-40 mA, and timestamps come from the internal clock (about a second of drift per day). Every `GPS_RESYNC_MINUTES` it wakes and corrects the clock, usually within a minute or two, then sleeps again. If a wake-up gets no fix the clock keeps running and the GPS tries again after `GPS_RETRY_MINUTES`. This is checked in a desktop test build only; if your module takes much longer than a minute to wake, raise `GPS_SYNC_TIMEOUT_S`.
- **Sampler:** see the safety notes under [ZEPHIRuS sampler](#zephirus-sampler). The 24-hour rain total restarts at zero on a reset.
- **Wi-Fi has no password** and pauses sampling while a file downloads (see [Web page](#web-page-rak3312-only)).
- **After the first 5 minutes the RAK3312 does not scan for Bluetooth receivers**, so a receiver that drops out is not reconnected until the logger restarts.
- **No GPS, no logging.** Startup blocks until the GPS has the date and time, so a missing or blocked antenna stops the logger after boot.
- **One sensor cannot always separate dew, fog, drizzle and irrigation.** The `state` column is a best guess from the rate of rise.
- **Wet surfaces dry slowly.** In `WET0003.CSV` the sensor stayed 80-150 mV above its dry level for 14 hours of dark, cloudy, humid weather, and only started to dry in sun.
- **The gauge cannot see light rain.** A tip needs 0.1 mm, and a dry funnel absorbs some water first, so drizzle may never tip. Light events in `WET0003.CSV` were visible only on the leaf sensor.
- **Rain thresholds are estimates.** Only one tip exists to confirm a rain signal, so most of the small-step events are unconfirmed.
- **A sensor is not a leaf.** Thermal mass, angle and exposure differ, and drops run off a tilted sensor, so onset and drying times will not match your canopy exactly. Mount it at leaf angle in the canopy.
- **Residue and contamination** (spray residue, dust, bird droppings) change the signal. The floating baseline absorbs slow drift, but clean the sensor periodically (Binks et al. cleaned theirs about every three months).
- **Thresholds are not tuned to your site.** They come from the paper and one log; compare against your own rain events.
- **CSV schema changes between versions.** Files from earlier sketch versions use different columns. New files are always written with the current header.

## Troubleshooting

| Symptom | Check |
|---|---|
| OLED shows `# ADS1115 not found` (and Serial repeats it when `DEBUG` is 1) | ADC wiring, power on 3V3_S, I2C address `0x48`. The sketch stops until the ADC is found. |
| `# SHT31 not found, using the BME680` | The SHT31-D is optional. If you fitted one, check the Qwiic wiring (SDA/SCL not swapped, 3.3 V and GND), the address (`0x44`, or `0x45` with ADR high) and cable length. It is retried every minute. |
| `# RAK1906 not found` | Module seated in its slot. If the SHT31 is also missing, logging continues with `nan` air values. |
| OLED row 0 ends in `BME` when you expected `SHT` | The SHT31 is not answering; see the diary for when it last switched. |
| `# GPS not found` | Module and I2C wiring. The logger stops with this message, because every row needs a timestamp. |
| `# No SD card; logging starts when one is inserted` / `!SD` on OLED | No card detected on the RAK15002 card-detect switch (WB_IO6, low when inserted). Insert one; logging starts about a second later in a new file. |
| Fans never start (ZEPHIRuS build) | Open the Sampler tab, or read `waiting_for` in `SAMPnnnn.CSV` / OLED row 3: it names the first missing condition. Remember the rain total counts from power-on. |
| A fan runs when it should not, or both run | Check `SAMPLER_ON_LEVEL` against your MOSFET board, and fit pull-downs on the two inputs. |
| Fan stops and starts around dawn | Expected near freezing: the limit to start is 0.5 degC higher than to stop, and the 6 hour budget still applies. |
| Button does nothing / no `RainMonitor-XXXX` network (RAK3312) | `WB_SW1` may not be connected on the RAK3312; see [the button](#the-button). Wait a few seconds after pressing. Check the OLED rows 4-5 and the diary for "Wi-Fi and web page turned on". |
| Phone joins `RainMonitor-XXXX` but the page does not open | Use the address `http://192.168.4.1` (not https). Turn off mobile data, and keep the connection when the phone says there is no internet. |
| Rows missing from the CSV around a Wi-Fi visit | Expected: a download pauses sampling. |
| A Bluetooth receiver stopped receiving (RAK3312) | Scanning stopped 5 minutes after start-up. Restart the logger with the receiver on. |
| `# NimBLE is limited to fewer connections` (RAK3312) | Raise `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` to 4 in NimBLE-Arduino's `nimconfig.h`. |
| `# SD card could not be started` | The card is detected but will not initialize. Check it is FAT-formatted. The logger retries every 5 s. |
| `# No free log file name on SD card` | All 9999 file names are used. Archive or delete old `WET*.CSV` files. |
| Blank or upside-down OLED | `U8G2_R2` rotates 180 degrees (use `U8G2_R0` for the other way). Confirm the I2C address and module. |
| State stuck on `DRY` during rain | Check `above_base_mv` and `rise10m_mv`. Wetting needs `WET_ON_MV` above baseline; light rain that never gets there stays `DRY` but still logs `rain_sig`. |
| State stuck on a wet state for hours | Normal after rain: it ends only when `above_base_mv` falls below `WET_OFF_MV`. If the sensor has not truly dried, the baseline may also be stale: restart to re-learn it on a dry sensor. |
| `tips_total` stays 0 in rain | Switch wiring (WB_IO3 and GND), and that the funnel is level and unblocked. Short the two leads together and confirm a tip is counted. |
| Peripheral never connects (Bluetooth build) | It must advertise the Nordic UART service. `P<n>` on OLED row 0 is the number connected (max 4). |
| Last field of the Bluetooth line stays 0 after rain | It reads 0 for `RAIN_HOLD_MS` (30 minutes) after the last rain signal. For bench tests set `RAIN_HOLD_MS` to 2 minutes. The leaf signal itself clears within about a minute of the last drop landing (`ZIGZAG_SAMPLES`), but the 10-minute rise test can hold on for up to 10 minutes after a rise. |
| Receiver shows 4294967295 for "no rain yet" | The logger sends `-1`. Store that field in a signed variable (`long` or `int32_t`) on the receiver, and compare with the `# BLE tx:` line the logger prints to Serial (`DEBUG 1`). |
| Stuck on `Waiting for GPS fix` | The GPS needs a clear sky view. Check the satellite count on the display, and allow several minutes for a first fix. |

## Roadmap

- A humidity/dew-point check for DEW vs fog, now that the shielded SHT31 is supported
- Real-time clock fallback so durations survive resets
- Test and document the OLED and SD paths
- Compare `rain_sig` against a nearby weather station to confirm or retune `RAIN_RISE_MV`
- Add a temperature correction to the baseline using the SHT31 readings

## References

- Binks, O., Carle, H., Coughlin, I., da Costa, A. L., & Meir, P. (2021). [Measuring the vertical profile of leaf wetness in a forest canopy](https://pmc.ncbi.nlm.nih.gov/articles/PMC8374337). *MethodsX* 8:101332. (v6/v7 followed this paper; v8 onwards does not.)
- Kleb, M., Merkt, N., & Zorb, C. (2022). [New Aspects of In Situ Measurements for Downy Mildew Forecasting](https://www.mdpi.com/2223-7747/11/14/1807/htm). *Plants* 11(14):1807.
- Sentelhas, P. C., et al. (2005). [Spatial variability of leaf wetness duration in different crop canopies](https://ippc2.orst.edu/len/articles_canopy_conversion/sentelhas_etal_2005_full.pdf). *Int. J. Biometeorology* 49:363-370.

## License

MIT License. Copyright (c) 2026 Rain Monitor contributors.
