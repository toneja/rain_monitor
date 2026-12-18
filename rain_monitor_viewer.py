#!/usr/bin/env python3
"""
Rain Monitor viewer
===================

Opens the CSV logs written by the rain monitor (RAINnnnn.CSV, and the older
WETnnnn.CSV files) and turns them into plots and tables you can read at a glance.

    python rain_monitor_viewer.py                      open the window, then File > Open
    python rain_monitor_viewer.py RAIN0003.CSV         open a log straight away
    python rain_monitor_viewer.py RAIN0003.CSV --diary RAINLOG.TXT   also open the diary
    python rain_monitor_viewer.py RAIN0003.CSV --sampler SAMP0003.CSV   (normally found by itself)
    python rain_monitor_viewer.py RAIN0003.CSV --png out/    no window: save every plot as a PNG

Needs: Python 3.9+, pandas, numpy, matplotlib (pip install pandas matplotlib).
tkinter ships with most Python installs (on Debian/Ubuntu: sudo apt install python3-tk).
"""

import argparse
import os
import re
import sys
import textwrap
import time
from datetime import datetime, timedelta

import numpy as np
import pandas as pd
import matplotlib
import matplotlib.dates as mdates
from matplotlib.colors import ListedColormap
from matplotlib.figure import Figure

# ---------------------------------------------------------------------------
#  Look
# ---------------------------------------------------------------------------

# Color-blind-safe palette (Okabe-Ito)
BOX_BROWN = "#9c6b3f"  # air readings from the BME680 inside the box
BLUE, ORANGE, GREEN, RED, PURPLE, SKY, GRAY = (
    "#0072B2",
    "#E69F00",
    "#009E73",
    "#D55E00",
    "#CC79A7",
    "#56B4E9",
    "#6b7280",
)

# One fill color per state, used by every plot and by the color key in the window.
STATE_FILL = {"DRY": "#f1ede4", "WET": "#d6eaf8", "DEW": "#bfe8e3", "RAIN": "#8fbce6"}

matplotlib.rcParams.update(
    {
        "figure.facecolor": "white",
        "axes.facecolor": "white",
        "axes.grid": True,
        "grid.alpha": 0.25,
        "grid.linewidth": 0.6,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "font.size": 9,
        "axes.titlesize": 10,
        "axes.titleweight": "bold",
        "axes.titlelocation": "left",
        "legend.frameon": False,
        "legend.fontsize": 8,
    }
)

# ---------------------------------------------------------------------------
#  Loading and deriving columns
# ---------------------------------------------------------------------------

# Same defaults as the firmware (rain_monitor.ino).
DEFAULTS = dict(
    rise_mv=4.0, activity_mv=0.3, zigzag_samples=6, rise_samples=60, hold_min=30.0
)


def zigzag(x, w):
    """Distance traveled over the last w samples minus the net change, per step.
    A smooth rise or fall scores 0; drops landing and running off score high."""
    x = np.asarray(x, dtype=float)
    n = len(x)
    out = np.zeros(n)
    if n < w or w < 2:
        return out
    cs = np.cumsum(np.abs(np.diff(x, prepend=x[0])))
    traveled = cs[w - 1 :] - cs[: n - w + 1]
    net = np.abs(x[w - 1 :] - x[: n - w + 1])
    out[w - 1 :] = (traveled - net) / (w - 1)
    return out


def rise_over(x, r):
    """Reading minus the reading r samples earlier (the first r samples compare with the first)."""
    x = np.asarray(x, dtype=float)
    out = x - x[0]
    if len(x) > r:
        out[r:] = x[r:] - x[:-r]
    return out


def load_log(path, utc_offset_h=0.0):
    """Read one log into a DataFrame with tidy, derived columns. Works on logs from
    every firmware version that has a leaf reading (mv, or volts in the oldest)."""
    d = pd.read_csv(path, skipinitialspace=True)
    d.columns = [c.strip() for c in d.columns]
    if "mv" not in d and "volts" in d:
        d["mv"] = d["volts"] * 1000.0
    if "mv" not in d:
        raise ValueError("no 'mv' column: this does not look like a rain monitor log")
    if "state" not in d and "class" in d:
        d["state"] = d["class"]
    for c in d.columns:
        if c not in ("date", "time", "state", "class", "source", "air_sensor"):
            d[c] = pd.to_numeric(d[c], errors="coerce")
    d = d[d["mv"].notna()].reset_index(drop=True)

    if "uptime_s" not in d:
        d["uptime_s"] = (np.arange(len(d)) + 1) * 10.0
    d.attrs["dt"] = float(np.median(np.diff(d["uptime_s"]))) if len(d) > 1 else 10.0
    d.attrs["name"] = os.path.basename(path)

    # Real time: stamp every row from the first valid GPS stamp plus uptime, so rows
    # logged before a GPS fix (blank date/time in old logs) still get a time.
    if "time" in d:
        date = d["date"].astype(str) if "date" in d else "2000-01-01"
        stamp = pd.to_datetime(date + " " + d["time"].astype(str), errors="coerce")
    else:
        stamp = pd.Series(pd.NaT, index=d.index)
    ok = stamp.notna()
    d.attrs["has_clock"] = bool(ok.any()) and "date" in d
    if ok.any():
        zero = (stamp[ok] - pd.to_timedelta(d.loc[ok, "uptime_s"], unit="s")).iloc[0]
    else:
        zero = pd.Timestamp("2000-01-01")
    d["t_utc"] = zero + pd.to_timedelta(d["uptime_s"], unit="s")
    d["t"] = d["t_utc"] + pd.to_timedelta(utc_offset_h, unit="h")

    for col, default in (
        ("tips", 0),
        ("temp_c", np.nan),
        ("rh_pct", np.nan),
        ("dewpt_c", np.nan),
    ):
        if col not in d:
            d[col] = default
    d["tips"] = d["tips"].fillna(0)
    d["rain_mm_cum"] = d["tips"].cumsum() * 0.1
    d.attrs["has_gauge"] = bool(d["tips"].sum() > 0 or "tips_total" in d)
    d.attrs["has_air"] = bool(d["temp_c"].notna().any())

    # Which sensor gave the air readings. Logs from before the SHT31 existed have no
    # air_sensor column: their readings all came from the BME680 inside the box.
    if "air_sensor" in d:
        src = d["air_sensor"].astype(str).str.strip().str.upper()
        d["air_sensor"] = src.map({"SHT31": "SHT31", "BME680": "BME680"}).fillna("none")
        d.attrs["air_sensor_logged"] = True
    else:
        d["air_sensor"] = np.where(d["temp_c"].notna(), "BME680", "none")
        d.attrs["air_sensor_logged"] = False
    d.attrs["air_share"] = {
        k: float((d["air_sensor"] == k).mean()) for k in ("SHT31", "BME680", "none")
    }

    d["state"] = (
        d["state"].astype(str).str.upper().where(d["state"].notna(), "")
        if "state" in d
        else ""
    )
    d.attrs["has_state"] = bool((d["state"] != "").any())

    # Re-derived with fixed definitions so every firmware version is comparable.
    d["rise10"] = rise_over(d["mv"], int(round(600 / d.attrs["dt"])))
    d["zig"] = zigzag(d["mv"], max(2, int(round(60 / d.attrs["dt"])) + 1))
    if "baseline_mv" not in d:
        d["baseline_mv"] = np.nan
    d["above"] = d["mv"] - d["baseline_mv"]

    # Degree-days (base 0 degC): use the logged column if present, otherwise integrate temp_c.
    if "degree_days" in d and d["degree_days"].notna().any():
        d["dd"] = d["degree_days"]
        d.attrs["dd_source"] = "logged"
    elif d.attrs["has_air"]:
        step = np.maximum(d["temp_c"].fillna(0), 0) * d.attrs["dt"] / 86400.0
        d["dd"] = step.cumsum()
        d.attrs["dd_source"] = "computed from temp_c"
    else:
        d["dd"] = np.nan
        d.attrs["dd_source"] = "none"

    # Rain signal: logged by v8+ firmware; otherwise replayed with the firmware defaults.
    if "rain_sig" in d and d["rain_sig"].notna().any():
        d["sig"] = d["rain_sig"].fillna(0) > 0
        d.attrs["sig_source"] = "logged"
    else:
        d["sig"] = replay_detector(d, **DEFAULTS)["leaf_sig"] | (d["tips"].values > 0)
        d.attrs["sig_source"] = "replayed (log has no rain_sig)"
    return d


def replay_detector(d, rise_mv, activity_mv, zigzag_samples, rise_samples, hold_min):
    """Re-run the firmware's rain test on the leaf reading alone (gauge tips excluded)
    so thresholds can be tuned offline. Returns per-sample arrays."""
    mv = d["mv"].values
    rise = rise_over(mv, int(rise_samples))
    zig = zigzag(mv, int(zigzag_samples))
    leaf_sig = (rise >= rise_mv) | (zig >= activity_mv)
    t = d["uptime_s"].values.astype(float)
    last = pd.Series(np.where(leaf_sig, t, np.nan)).ffill().values
    active = np.nan_to_num(t - last, nan=1e12) < hold_min * 60
    return dict(rise=rise, zig=zig, leaf_sig=leaf_sig, active=active)


# ---------------------------------------------------------------------------
#  Analysis
# ---------------------------------------------------------------------------


def find_events(d, gap_min=30.0):
    """Group rain signals (leaf or gauge) into events separated by at least gap_min of quiet."""
    idx = np.flatnonzero(d["sig"].values)
    if len(idx) == 0:
        return pd.DataFrame()
    t = d["uptime_s"].values
    breaks = np.flatnonzero(np.diff(t[idx]) > gap_min * 60)
    starts = np.r_[idx[0], idx[breaks + 1]]
    ends = np.r_[idx[breaks], idx[-1]]
    rows = []
    for a, b in zip(starts, ends):
        lo = max(0, a - int(300 / d.attrs["dt"]))  # tips just before the leaf noticed
        seg = d.iloc[lo : b + 1]
        tips = int(seg["tips"].sum())
        tip_rows = seg[seg["tips"] > 0]
        lead = (
            ((tip_rows["uptime_s"].iloc[0] - d["uptime_s"].iloc[a]) / 60)
            if tips
            else np.nan
        )
        after = d.iloc[a : min(len(d), b + 1 + int(1800 / d.attrs["dt"]))]
        base = d["baseline_mv"].iloc[a]
        ref = base if pd.notna(base) else d["mv"].iloc[max(0, a - 1)]
        rows.append(
            dict(
                start=d["t"].iloc[a],
                end=d["t"].iloc[b],
                minutes=(d["uptime_s"].iloc[b] - d["uptime_s"].iloc[a]) / 60,
                tips=tips,
                mm=tips * 0.1,
                lead_min=lead,
                peak_rise_mv=after["mv"].max() - ref,
                max_zig=d["zig"].iloc[a : b + 1].max(),
                kind=("leaf only" if tips == 0 else "gauge + leaf"),
            )
        )
    return pd.DataFrame(rows)


def daily_table(d):
    day = d["t"].dt.date
    dt_h = d.attrs["dt"] / 3600
    g = pd.DataFrame(
        {
            "day": day,
            "rain_mm": d["tips"] * 0.1,
            "rain_h": (d["state"] == "RAIN") * dt_h,
            "wet_h": d["state"].isin(["RAIN", "WET", "DEW"]) * dt_h,
            "hours": dt_h,
            "tmin": d["temp_c"],
            "tmax": d["temp_c"],
            "dd": d["dd"].diff().fillna(d["dd"].iloc[0] if len(d) else 0),
        }
    )
    out = g.groupby("day").agg(
        rain_mm=("rain_mm", "sum"),
        rain_h=("rain_h", "sum"),
        wet_h=("wet_h", "sum"),
        hours=("hours", "sum"),
        tmin=("tmin", "min"),
        tmax=("tmax", "max"),
        dd=("dd", "sum"),
    )
    return out.reset_index()


def state_runs(d):
    """Yield (start, end, state) for each stretch of one state."""
    s = d["state"].values
    t = d["t"].values
    if len(s) == 0:
        return
    start = 0
    for i in range(1, len(s) + 1):
        if i == len(s) or s[i] != s[start]:
            if s[start] in STATE_FILL:
                yield t[start], t[min(i, len(s) - 1)], s[start]
            start = i


def air_source_text(d, short=False):
    """Which sensor the air readings came from, in words."""
    share = d.attrs["air_share"]
    sht, bme = share["SHT31"], share["BME680"]
    if sht > 0 and bme > 0:
        return (
            f"SHT31 for {sht * 100:.0f}% of the log, BME680 (in the box) the rest"
            if short
            else f"SHT31 (shielded) for {sht * 100:.0f}% of the log; BME680 (in the sealed box) for {bme * 100:.0f}%"
        )
    if sht > 0:
        return "SHT31" if short else "SHT31 (shielded outdoor sensor)"
    if d.attrs["air_sensor_logged"]:
        return (
            "BME680 in the sealed box"
            if short
            else "BME680 inside the sealed box (the SHT31 was not used)"
        )
    return (
        "BME680 in the sealed box"
        if short
        else "BME680 inside the sealed box (older log: no sensor column)"
    )


def air_lines(ax, d, column, **kw):
    """Plots an air column, drawing the readings of each sensor in its own style."""
    label = kw.pop("label", column)
    color = kw.pop("color", ORANGE)
    sht = d[column].where(d["air_sensor"] == "SHT31")
    bme = d[column].where(d["air_sensor"] == "BME680")
    if sht.notna().any():
        ax.plot(d["t"], sht, color=color, label=f"{label} (SHT31)", **kw)
    if bme.notna().any():
        ax.plot(
            d["t"],
            bme,
            color=BOX_BROWN if color == ORANGE else color,
            alpha=0.75,
            label=f"{label} (BME680, in box)",
            **kw,
        )


def summary_text(d, events):
    dt = d.attrs["dt"]
    hours = len(d) * dt / 3600
    L = []
    L.append(f"File            {d.attrs['name']}")
    L.append(f"Rows            {len(d):,}  ({dt:.0f} s apart, {hours:.1f} h)")
    clock = (
        "GPS time"
        if d.attrs["has_clock"]
        else "no clock in this log (times counted from start)"
    )
    L.append(f"From            {d['t'].iloc[0]:%Y-%m-%d %H:%M}   ({clock})")
    L.append(f"To              {d['t'].iloc[-1]:%Y-%m-%d %H:%M}")
    gaps = int((np.diff(d["uptime_s"]) > 2.5 * dt).sum())
    L.append(f"Gaps in data    {gaps}")
    L.append("")
    L.append("LEAF SENSOR")
    L.append(
        f"  Reading       {d['mv'].min():.0f} to {d['mv'].max():.0f} mV   (median {d['mv'].median():.0f})"
    )
    if d["baseline_mv"].notna().any():
        L.append(f"  Dry baseline  {d['baseline_mv'].iloc[0]:.0f} mV at start")
    if d.attrs["has_state"]:
        wet = d["state"].isin(["RAIN", "WET", "DEW"])
        rain = d["state"] == "RAIN"
        L.append(
            f"  Leaf wet      {wet.mean() * 100:.0f}% of the time ({wet.sum() * dt / 3600:.1f} h)"
        )
        L.append(f"  State RAIN    {rain.sum() * dt / 3600:.1f} h")
        n_dew = int(((d["state"] == "DEW") & (d["state"].shift() != "DEW")).sum())
        L.append(f"  Dew periods   {n_dew}")
    L.append("")
    L.append("RAIN GAUGE")
    if d.attrs["has_gauge"]:
        tips = int(d["tips"].sum())
        L.append(f"  Tips          {tips}   ({tips * 0.1:.1f} mm)")
        if tips:
            wet_h = d["tips"].groupby(d["t"].dt.floor("h")).sum().max() * 0.1
            L.append(f"  Heaviest hour {wet_h:.1f} mm")
    else:
        L.append("  none in this log")
    L.append("")
    L.append(
        f"RAIN EVENTS     {len(events)}   (signals less than 30 min apart merged; rain signal: {d.attrs['sig_source']})"
    )
    if len(events):
        both = int((events["tips"] > 0).sum())
        L.append(f"  with gauge    {both}")
        L.append(
            f"  leaf only     {len(events) - both}   (light rain or drizzle the gauge missed, or false alarms)"
        )
    L.append("")
    L.append("AIR")
    if d.attrs["has_air"]:
        L.append(f"  Sensor        {air_source_text(d)}")
        L.append(
            f"  Temperature   {d['temp_c'].min():.1f} to {d['temp_c'].max():.1f} degC"
        )
        L.append(
            f"  Humidity      {d['rh_pct'].min():.0f} to {d['rh_pct'].max():.0f} %"
        )
        if d["dd"].notna().any():
            L.append(
                f"  Degree-days   {d['dd'].iloc[-1] - d['dd'].iloc[0]:.2f}  above 0 degC  ({d.attrs['dd_source']})"
            )
    else:
        L.append("  none in this log")
    return "\n".join(L)


def narrative(d, events):
    """The log in a few plain sentences, for someone who has never seen one."""
    dt = d.attrs["dt"]
    hours = len(d) * dt / 3600
    out = [
        f"This log covers {hours:.1f} hours, from {d['t'].iloc[0]:%b %d %H:%M} to {d['t'].iloc[-1]:%b %d %H:%M}."
    ]
    if not d.attrs["has_clock"]:
        out.append(
            "It has no real clock time, so times are counted from when the logger started."
        )
    if d.attrs["has_gauge"]:
        tips = int(d["tips"].sum())
        out.append(
            f"The rain gauge caught {tips * 0.1:.1f} mm ({tips} tip{'s' if tips != 1 else ''})."
            if tips
            else "The rain gauge recorded no rain."
        )
    else:
        out.append(
            "This log has no rain gauge data, so rain is judged from the leaf sensor alone."
        )
    if len(events):
        n = len(events)
        leaf_only = int((events["tips"] == 0).sum())
        s = f"The logger found {n} rain event{'s' if n != 1 else ''}"
        if not d.attrs["has_gauge"]:
            s += "."
        elif leaf_only:
            s += f", {leaf_only} of them seen only by the leaf sensor (light rain or drizzle too fine for the gauge, or a false alarm)."
        else:
            s += ", all confirmed by the gauge."
        out.append(s)
        lead = events["lead_min"].dropna()
        if len(lead):
            m = float(lead.median())
            if abs(m) < 1:
                out.append(
                    "The leaf sensor noticed rain at about the same time as the gauge's first tip."
                )
            else:
                out.append(
                    f"The leaf sensor noticed rain about {abs(m):.0f} minutes {'before' if m >= 0 else 'after'} "
                    "the gauge's first tip (median over the events)."
                )
    else:
        out.append("No rain was detected.")
    if d.attrs["has_state"]:
        wet = d["state"].isin(["RAIN", "WET", "DEW"])
        out.append(
            f"The leaf was wet for {wet.sum() * dt / 3600:.1f} hours ({wet.mean() * 100:.0f}% of the log)."
        )
        if len(events):
            after = d[d["t"] > events["end"].iloc[-1]]
            dry = after[after["state"] == "DRY"]
            if len(after) and len(dry):
                out.append(
                    f"After the last rain signal it stayed wet for another "
                    f"{(dry['t'].iloc[0] - events['end'].iloc[-1]).total_seconds() / 3600:.1f} hours."
                )
            elif len(after):
                out.append("It was still wet when the log ended.")
        n_dew = int(((d["state"] == "DEW") & (d["state"].shift() != "DEW")).sum())
        if n_dew:
            out.append(
                f"{n_dew} wet period{'s' if n_dew != 1 else ''} started with no rain at all: dew or fog."
            )
    if d.attrs["has_air"]:
        out.append(
            f"The air temperature ({air_source_text(d, short=True)}) ranged from {d['temp_c'].min():.1f} to "
            f"{d['temp_c'].max():.1f} degC ({d['dd'].iloc[-1] - d['dd'].iloc[0]:.1f} degree-days above 0 degC)."
        )
    gaps = int((np.diff(d["uptime_s"]) > 2.5 * dt).sum())
    if gaps:
        out.append(
            f"Warning: the data has {gaps} gap{'s' if gaps != 1 else ''} (power loss or SD trouble)."
        )
    return " ".join(out)


# ---------------------------------------------------------------------------
#  The diary (RAINLOG.TXT): a plain-text file the logger keeps next to the CSVs.
#  It holds one "RAIN MONITOR STARTED" block per start-up, then one line per event:
#      [2026-12-01 08:12:44 UTC] Hourly check: leaf DRY (352 mV); ...
# ---------------------------------------------------------------------------

DIARY_KINDS = [
    ("hourly", "Hourly checks"),
    ("leaf", "Leaf wet/dry changes"),
    ("sampler", "Samplers"),
    ("sensor", "Sensors"),
    ("bluetooth", "Bluetooth"),
    ("gps", "GPS and clock"),
    ("card", "Memory card"),
    ("wifi", "Wi-Fi"),
    ("other", "Other"),
]

_DIARY_EVENT = re.compile(r"^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) UTC\] (.*)$")
_DIARY_FIELD = re.compile(r"^(\s+)(\S.*?)\s*:\s+(.*)$")
_DIARY_LOC = re.compile(r"(\d+\.\d+) ([NS]), (\d+\.\d+) ([EW])")


def diary_kind(text):
    """Which filter a diary line belongs to."""
    for prefix, kind in (
        ("Hourly check", "hourly"),
        ("Leaf state", "leaf"),
        ("Samplers", "sampler"),
        ("Air sensor", "sensor"),
        ("Bluetooth", "bluetooth"),
        ("GPS", "gps"),
        ("Memory card", "card"),
        ("Wi-Fi", "wifi"),
    ):
        if text.startswith(prefix):
            return kind
    return "other"


def _new_run():
    return {
        "start": None,
        "why": "",
        "program": "",
        "csv": "",
        "location": "",
        "lat": None,
        "lon": None,
        "sensors": [],
        "settings": [],
        "notes": [],
        "events": [],
    }


def parse_diary(path):
    """Read RAINLOG.TXT. Returns {"intro": text, "runs": [one dict per start-up]}.

    Each run holds what the start-up block said plus the event lines that followed it
    (until the next start-up). Times are UTC datetimes. Lines it does not understand are
    kept as plain text rather than dropped.
    """
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()

    intro, runs = [], []
    run = None  # the run being filled
    in_block = False
    section = None  # "sensors" or "settings" inside a start-up block
    last_field = None

    for line in lines:
        if line.startswith("======"):
            if in_block:
                in_block = False
            else:
                run = _new_run()
                runs.append(run)
                in_block = True
                section = None
            continue
        if in_block:
            if line.strip() == "RAIN MONITOR STARTED":
                continue
            if line.strip() == "Sensors:":
                section = "sensors"
                continue
            if line.strip() == "Settings:":
                section = "settings"
                continue
            m = _DIARY_FIELD.match(line)
            deep = (
                len(line) - len(line.lstrip()) >= 10
            )  # a wrapped line of the last field
            if deep and last_field is not None:
                last_field[0][last_field[1]] += " " + line.strip()
                continue
            if line.strip().startswith("NOTE:"):
                run["notes"].append(line.strip()[len("NOTE:") :].strip())
                continue
            if run["notes"] and line.startswith("        "):  # wrapped note
                run["notes"][-1] += " " + line.strip()
                continue
            if not m:
                continue
            indent, key, value = len(m.group(1)), m.group(2).strip(), m.group(3).strip()
            if indent == 2:
                section = None
                names = {
                    "Started": "start",
                    "Why it started": "why",
                    "Program": "program",
                    "Measurements go to": "csv",
                    "Location (GPS)": "location",
                }
                if key in names:
                    if names[key] == "start":
                        try:
                            run["start"] = datetime.strptime(
                                value.replace(" UTC", ""), "%Y-%m-%d %H:%M:%S"
                            )
                        except ValueError:
                            run["start"] = None
                    elif names[key] == "csv":
                        run["csv"] = value.split()[0]
                    else:
                        run[names[key]] = value
                    last_field = (
                        (run, names[key])
                        if names[key] not in ("start", "csv")
                        else None
                    )
            elif section in ("sensors", "settings"):
                run[section].append(f"{key}: {value}")
                last_field = (run[section], len(run[section]) - 1)
            continue

        m = _DIARY_EVENT.match(line)
        if m and run is not None:
            when = datetime.strptime(m.group(1), "%Y-%m-%d %H:%M:%S")
            text = m.group(2)
            run["events"].append((when, diary_kind(text), text))
        elif not runs:
            intro.append(line)
        elif m is None and line.strip() and run is not None and run["events"]:
            # a wrapped continuation of the previous event line
            when, kind, text = run["events"][-1]
            run["events"][-1] = (when, kind, text + " " + line.strip())

    for run in runs:
        m = _DIARY_LOC.search(run["location"])
        if m:
            lat = float(m.group(1)) * (1 if m.group(2) == "N" else -1)
            lon = float(m.group(3)) * (1 if m.group(4) == "E" else -1)
            run["lat"], run["lon"] = lat, lon
    return {"intro": "\n".join(intro).strip(), "runs": runs}


def diary_issues(run):
    """Sensor lines in a start-up block that need a look."""
    bad = ("FAILED", "NOT detected", "not found", "none:")
    return [s for s in run["sensors"] if any(b in s for b in bad)]


def diary_run_for_csv(runs, csv_name):
    """Index of the start-up that wrote this CSV file, or None."""
    for i, run in enumerate(runs):
        if run["csv"] and run["csv"].upper() == os.path.basename(csv_name).upper():
            return i
    return None


def _local(dt, offset_h):
    return dt + timedelta(hours=offset_h)


def diary_run_text(run, kinds, offset_h):
    """The text pane for one start-up: a list of (text, tag) pieces."""
    out = []
    if run["start"] is not None:
        out.append(
            (f"Started {_local(run['start'], offset_h):%A %Y-%m-%d %H:%M}\n", "head")
        )
    out.append((f"Why: {run['why']}\n", None))
    out.append((f"Program: {run['program']}\n", None))
    out.append((f"Writing measurements to: {run['csv']}\n", None))
    out.append((f"Location: {run['location']}\n", None))
    for note in run["notes"]:
        out.append((f"Note: {note}\n", "warn"))
    out.append(("\nSensors at start-up\n", "head"))
    for s in run["sensors"]:
        out.append(("   " + s + "\n", "warn" if s in diary_issues(run) else None))
    out.append(("\nSettings\n", "head"))
    for s in run["settings"]:
        out.append(("   " + s + "\n", None))
    shown = [e for e in run["events"] if e[1] in kinds]
    out.append(
        (
            f"\nEvents ({len(shown)} shown of {len(run['events'])}; times are local, UTC{offset_h:+g})\n",
            "head",
        )
    )
    for when, kind, text in shown:
        out.append((f"{_local(when, offset_h):%m-%d %H:%M:%S}  {text}\n", None))
    if not shown:
        out.append(
            ("   (none: nothing happened, or every kind is switched off above)\n", None)
        )
    return out


# ---------------------------------------------------------------------------
#  The sampler log (SAMPnnnn.CSV, ZEPHIRuS build): one row per sample, written next
#  to the RAINnnnn.CSV with the same number.
# ---------------------------------------------------------------------------

SAMPLER_MIN_RAIN_MM = 2.5  # firmware default: SAMPLER_MIN_RAIN_24H_MM
SAMPLER_STOP_TEXT = {
    "STOP_TIME_UP": "full run time reached",
    "STOP_RAIN": "rain started",
    "STOP_COLD": "air too cold",
    "STOP_NO_TEMP": "air temperature not readable",
    "": "log ended while running",
}
# (column, label) for the "conditions" strip, bottom to top
SAMPLER_CONDITIONS = [
    ("budget_ok", "run time left"),
    ("temp_ok", "warm enough"),
    ("dry_long_ok", "dry long enough"),
    ("rain24h_ok", "enough rain in 24 h"),
    ("not_raining", "not raining"),
    ("fan2_on", "FAN 2 RUNNING"),
    ("fan1_on", "FAN 1 RUNNING"),
]
FAN_COLOR = {
    1: GREEN,
    2: PURPLE,
    3: GREEN,
}  # fan 3 = both at once: logs from before the fans took turns
FAN_NAME = {1: "fan 1", 2: "fan 2", 3: "both fans (older log)"}


def load_sampler(path, utc_offset_h=0.0):
    """Read a SAMPnnnn.CSV into a DataFrame with a local-time column t."""
    s = pd.read_csv(path, skipinitialspace=True)
    s.columns = [c.strip() for c in s.columns]
    if "sampler" not in s or "waiting_for" not in s:
        raise ValueError("this does not look like a sampler log (SAMPnnnn.CSV)")
    text_cols = ("date", "time", "event", "waiting_for", "air_sensor")
    for c in s.columns:
        if c not in text_cols:
            s[c] = pd.to_numeric(s[c], errors="coerce")
    for c in ("event", "waiting_for", "air_sensor"):
        s[c] = s[c].fillna("").astype(str).str.strip()
    s = s[s["sampler"].notna()].reset_index(drop=True)
    if len(s) == 0:
        raise ValueError("the sampler log has no rows yet")
    # fan: 0 off, 1 or 2 = that fan. Logs from before the fans took turns have no column
    # (both motors ran together): call that 3.
    if "fan" not in s:
        s["fan"] = np.where(s["sampler"] == 1, 3, 0)
    s["fan"] = s["fan"].fillna(0).astype(int)
    s["fan1_on"] = s["fan"].isin([1, 3]).astype(int)
    s["fan2_on"] = s["fan"].isin([2, 3]).astype(int)
    stamp = pd.to_datetime(
        s["date"].astype(str) + " " + s["time"].astype(str), errors="coerce"
    )
    ok = stamp.notna()
    if ok.any():
        zero = (stamp[ok] - pd.to_timedelta(s.loc[ok, "uptime_s"], unit="s")).iloc[0]
    else:
        zero = pd.Timestamp("2000-01-01")
    s["t_utc"] = zero + pd.to_timedelta(s["uptime_s"], unit="s")
    s["t"] = s["t_utc"] + pd.to_timedelta(utc_offset_h, unit="h")
    s["air_sensor"] = (
        s["air_sensor"]
        .str.upper()
        .map({"SHT31": "SHT31", "BME680": "BME680"})
        .fillna("none")
    )
    s.attrs["name"] = os.path.basename(path)
    s.attrs["dt"] = float(np.median(np.diff(s["uptime_s"]))) if len(s) > 1 else 10.0
    return s


def sampler_runs(s):
    """One row per run of the motors: start, end, minutes, why it ended, and the conditions at the start."""
    on = s["sampler"].fillna(0).astype(int).values
    rows, i, n = [], 0, len(s)
    while i < n:
        if on[i] != 1:
            i += 1
            continue
        j = i
        while j < n and on[j] == 1:
            j += 1
        end_row = j if j < n else n - 1
        stop = s["event"].iloc[j] if j < n else ""
        rows.append(
            dict(
                start=s["t"].iloc[i],
                end=s["t"].iloc[end_row],
                minutes=(s["t"].iloc[end_row] - s["t"].iloc[i]).total_seconds() / 60,
                fan=int(s["fan"].iloc[i]),
                ended_by=SAMPLER_STOP_TEXT.get(stop, stop or "stopped"),
                still_running=j >= n,
                rain24h=s["rain_24h_mm"].iloc[i],
                temp=s["temp_c"].iloc[i],
                air=s["air_sensor"].iloc[i],
            )
        )
        i = j
    return pd.DataFrame(
        rows,
        columns=[
            "start",
            "end",
            "minutes",
            "fan",
            "ended_by",
            "still_running",
            "rain24h",
            "temp",
            "air",
        ],
    )


def sampler_spans(s):
    """(start, end, fan) of each run, in local time, for shading other plots."""
    r = sampler_runs(s)
    return [(a, b, f) for a, b, f in zip(r["start"], r["end"], r["fan"])]


def looks_like_sampler_log(path):
    """True for a SAMPnnnn.CSV (its header has the sampler and waiting_for columns)."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            head = f.readline()
    except OSError:
        return False
    cols = [c.strip() for c in head.split(",")]
    return "sampler" in cols and "waiting_for" in cols and "mv" not in cols


def sampler_path_for(csv_path):
    """The SAMPnnnn.CSV that belongs to RAINnnnn.CSV, in the same folder, or None."""
    m = re.match(r"^RAIN(\d{4})\.CSV$", os.path.basename(csv_path), re.IGNORECASE)
    if not m:
        return None
    want = f"SAMP{m.group(1)}.CSV"
    folder = os.path.dirname(os.path.abspath(csv_path))
    for name in os.listdir(folder):
        if name.upper() == want:
            return os.path.join(folder, name)
    return None


def sampler_summary(s):
    """Plain-language paragraph for the Overview."""
    r = sampler_runs(s)
    dt = s.attrs.get("dt", 10.0)
    if len(r) == 0:
        text = "The samplers did not run during this log."
    else:
        total = r["minutes"].sum() / 60
        text = (
            f"The samplers ran {len(r)} time{'s' if len(r) != 1 else ''}, {total:.1f} hours in total "
            f"(longest {r['minutes'].max() / 60:.1f} h)."
        )
        per_fan = [
            f"{FAN_NAME[f]} {g['minutes'].sum() / 60:.1f} h in {len(g)} run{'s' if len(g) != 1 else ''}"
            for f, g in r.groupby("fan")
        ]
        text += " By fan: " + "; ".join(per_fan) + "."
        ended = r["ended_by"].value_counts()
        text += (
            " Runs ended because: "
            + ", ".join(f"{k} ({v})" for k, v in ended.items())
            + "."
        )
    held = s[s["sampler"] == 0]["waiting_for"].value_counts()
    held = held[held.index != "ready"]
    if len(held):
        parts = [f"{k} {v * dt / 3600:.1f} h" for k, v in held.head(4).items()]
        text += (
            " Time not running, by what was missing first: " + "; ".join(parts) + "."
        )
    return text


def plot_sampler(fig, s, d=None):
    """Samplers against the rain: rain, air temperature against the limit, and which conditions were met."""
    fig.clear()
    a1, a2, a3 = fig.subplots(
        3, 1, sharex=True, gridspec_kw=dict(height_ratios=[1.5, 1.3, 2.0], hspace=0.16)
    )
    spans = sampler_spans(s)
    for ax in (a1, a2, a3):
        for a, b, f in spans:
            ax.axvspan(a, b, color=FAN_COLOR[f], alpha=0.15, lw=0)

    if d is not None and d.attrs.get("has_gauge"):
        step = max(1, int(round(600 / d.attrs["dt"])))
        per10 = d["tips"].groupby(np.arange(len(d)) // step).sum() * 0.1
        tt = d["t"].iloc[::step].reset_index(drop=True)[: len(per10)]
        a1.bar(
            tt,
            per10.values,
            width=step * d.attrs["dt"] / 86400,
            align="edge",
            color=BLUE,
            alpha=0.8,
        )
        a1.set_ylabel("mm / 10 min")
    b1 = a1.twinx()
    b1.plot(
        s["t"], s["rain_24h_mm"], color=ORANGE, lw=1.6, label="rain in the last 24 h"
    )
    b1.axhline(SAMPLER_MIN_RAIN_MM, color=ORANGE, lw=0.8, ls=":")
    b1.set_ylabel("last 24 h, mm", color=ORANGE)
    b1.grid(False)
    b1.spines["right"].set_visible(True)
    a1.set_title(
        f"{s.attrs['name']}  -  samplers (green: fan 1, purple: fan 2) against rain and air"
    )
    a1.text(
        0.99,
        0.5,
        f"dotted: {SAMPLER_MIN_RAIN_MM:g} mm needed in 24 h",
        transform=a1.transAxes,
        ha="right",
        va="center",
        fontsize=8,
        color=GRAY,
    )

    for src, color in (("SHT31", ORANGE), ("BME680", BOX_BROWN)):
        a2.plot(
            s["t"],
            s["temp_c"].where(s["air_sensor"] == src),
            color=color,
            lw=1.1,
            label=f"air, {src}" + (" (in the box)" if src == "BME680" else ""),
        )
    a2.step(
        s["t"],
        s["temp_limit_c"],
        where="post",
        color=RED,
        lw=1,
        ls="--",
        label="limit to run",
    )
    a2.axhline(0, color=GRAY, lw=0.8)
    a2.set_ylabel("degC")
    a2.legend(loc="upper left", ncol=3, fontsize=8)

    for k, (col, label) in enumerate(SAMPLER_CONDITIONS):
        on = s[col].fillna(0) > 0.5
        color = (
            FAN_COLOR[1]
            if col == "fan1_on"
            else FAN_COLOR[2]
            if col == "fan2_on"
            else BLUE
        )
        a3.fill_between(
            s["t"],
            k + 0.1,
            k + 0.9,
            where=on,
            step="post",
            color=color,
            alpha=0.85,
            lw=0,
        )
    a3.set_yticks([k + 0.5 for k in range(len(SAMPLER_CONDITIONS))])
    a3.set_yticklabels([c[1] for c in SAMPLER_CONDITIONS])
    a3.set_ylim(0, len(SAMPLER_CONDITIONS))
    a3.grid(False)
    a3.text(
        0.01,
        1.02,
        "colored = condition met (the samplers start when every blue bar is on)",
        transform=a3.transAxes,
        fontsize=8,
        color=GRAY,
        va="bottom",
    )
    _time_axis(a3)
    fig.subplots_adjust(left=0.14, right=0.93, top=0.95, bottom=0.07)


# ---------------------------------------------------------------------------
#  Help text. Shown in the Help tab; the short captions sit at the top of each tab.
# ---------------------------------------------------------------------------

CAPTIONS = {
    "Overview": "The log in plain words, then the numbers. The table on the right is one row per day (your local time).",
    "Timeline": "Everything on one time axis. Top: the leaf sensor reading, shaded by what the logger decided "
    "(color key at the top of the window); orange ticks along the bottom are rain gauge tips. Below: rain "
    "per 10 minutes with the running total, the evidence the logger uses to spot rain, and the air. "
    "Use the toolbar under the plot to zoom and pan.",
    "Diary": "The logger's own diary (RAINLOG.TXT): one row per start-up, with what it found and what happened until the next "
    "start-up. It loads by itself when it sits in the same folder as the CSV you open. The blue row is the start-up that wrote the open log.",
    "Sampler": "When the two fan-motor samplers (ZEPHIRuS) ran, from SAMPnnnn.CSV. Green shading marks the runs; it also "
    "appears on the Timeline. It loads by itself when the matching SAMPnnnn.CSV is in the same folder as the RAINnnnn.CSV you open.",
    "Rain events": "Each row is one stretch of rain, made by joining rain signals that are close together. "
    "'Leaf leads gauge' is how many minutes the leaf noticed the rain before the first gauge tip "
    "(blank: the gauge never tipped). Click a row to zoom in on it.",
    "Rain intensity": "Does the leaf tell you how hard it is raining? Left: each dot is 10 minutes. Higher = more rain "
    "at the gauge, further right = a more jumpy leaf reading. Right: the same thing hour by hour.",
    "Day by hour": "One row per day, one box per hour (your local time). Sand = dry, light blue = wet, blue = raining, "
    "white = no data. Orange dots are gauge tips (bigger = more). The bars show each day's rainfall.",
    "Temperature and degree-days": "Top: air temperature and dew point (orange = the shielded SHT31 sensor, brown = the "
    "BME680 inside the box, used when the SHT31 is missing); when the two lines meet, dew is possible. Bottom: degree-days above 0 degC, added up over the log.",
    "Tune the detector": "For anyone adjusting the firmware. Move a slider and the leaf-only rain test is replayed on "
    "this log. Blue shading = the leaf says it is raining; compare it with the orange gauge ticks.",
}

# Each section: (key, title, [paragraphs]). A paragraph is a string, ("swatch", state, text),
# ("term", name, text) or ("bullet", text).
HELP = [
    (
        "start",
        "What am I looking at?",
        [
            "The rain monitor sits in the vineyard canopy and writes one row to its SD card every 10 seconds. "
            "It senses rain in two different ways, and this viewer lines them up so you can see what each one noticed.",
            (
                "term",
                "Rain gauge (tipping bucket)",
                "Every 0.1 mm of rain tips a small bucket and the tip is logged. Accurate amounts, but it cannot see "
                "drizzle too light to fill a bucket, and it only reports after the water has arrived.",
            ),
            (
                "term",
                "Leaf wetness sensor (PHYTOS31)",
                "A flat sensor that reads higher the more water is on its surface. It reacts within seconds to the lightest "
                "rain and shows how long the leaf stays wet afterwards, but it has no units of rain: it reads in millivolts "
                "(mV), not millimeters.",
            ),
            "From the two, the logger decides at every sample whether the leaf is dry, wet or being rained on, and counts "
            "the time since the last rain. When it rained, how much, and how long leaves stayed wet are the inputs that "
            "vineyard disease-risk models need.",
            (
                "bullet",
                "Open a log with 'Open CSV...' in the top bar. It reads RAINnnnn.CSV and the older WETnnnn.CSV files.",
            ),
            (
                "bullet",
                "Times in the logs are UTC. The box in the top bar shifts everything to your local time.",
            ),
            (
                "bullet",
                "Start with the Overview tab, then the Timeline. Every tab has a short note at the top, and "
                "'More help' (or F1) opens the matching section here.",
            ),
        ],
    ),
    (
        "colors",
        "Color key",
        [
            ("swatch", "DRY", "DRY: the leaf is at its dry level."),
            (
                "swatch",
                "WET",
                "WET: the leaf is wet, but there has been no rain signal for 30 minutes. Rain has stopped "
                "and the leaf is still drying. Also used when the logger starts on an already wet leaf.",
            ),
            (
                "swatch",
                "DEW",
                "DEW: the leaf is wet and there has been no rain at all in this wet period: dew or fog.",
            ),
            (
                "swatch",
                "RAIN",
                "RAIN: the leaf is wet and the logger saw a rain signal (leaf or gauge) in the last 30 minutes.",
            ),
            "In the plots:",
            (
                "bullet",
                "Dark line: the leaf sensor reading in mV. Dashed gray line: the dry baseline it learned.",
            ),
            (
                "bullet",
                "Orange ticks or dots: a rain gauge tip (0.1 mm). Orange line: the running rainfall total, or the air temperature from the SHT31 sensor. Brown line: air temperature from the BME680 inside the box (used when the SHT31 is missing).",
            ),
            (
                "bullet",
                "Blue line in the 'rain evidence' panel: how far the reading rose in 10 minutes. Red: how much it zig-zagged "
                "in the last minute. Dotted lines: the thresholds the firmware uses.",
            ),
            (
                "bullet",
                "Dashed light blue line: dew point. Light blue line on the right-hand axis: relative humidity.",
            ),
        ],
    ),
    (
        "terms",
        "Glossary",
        [
            (
                "term",
                "mV (millivolts)",
                "The leaf sensor's raw reading. In these logs a dry sensor reads about 350-365 mV and "
                "a soaked one 550-680 mV. It is a relative signal, not a calibrated wetness percentage.",
            ),
            (
                "term",
                "Dry baseline",
                "The reading when the sensor is dry. The logger learns it by itself and ignores slow drift "
                "while it is dry. 'Wet' means 20 mV or more above it.",
            ),
            (
                "term",
                "Rain signal",
                "The moment the logger decides water is arriving. It happens when the reading rises 4 mV "
                "or more in 10 minutes, or zig-zags 0.3 mV or more per sample over the last minute, or the "
                "gauge tips.",
            ),
            (
                "term",
                "Rise over 10 minutes",
                "The reading now minus the reading 10 minutes ago. Rain pushes it up; dew and "
                "temperature drift move it far more slowly.",
            ),
            (
                "term",
                "Zig-zag",
                "How much the reading jumps up and down: drops landing and running off. A smooth rise or fall "
                "(like drying) scores zero however fast it moves. Heavier rain zig-zags more.",
            ),
            (
                "term",
                "Hold (30 minutes)",
                "Rain stays 'active' for 30 minutes after the last rain signal, so a short pause "
                "does not split one storm in two. 'Time since last rain' counts from the last signal.",
            ),
            (
                "term",
                "Rain event",
                "One stretch of rain: rain signals less than 30 minutes apart (you can change this on the "
                "Rain events tab) joined together.",
            ),
            (
                "term",
                "Leaf only event",
                "An event with no gauge tip. Either light rain or drizzle under the gauge's 0.1 mm "
                "step, or a false alarm. The gauge cannot tell you which.",
            ),
            ("term", "Tip", "One tip of the rain gauge's bucket: 0.1 mm of rain."),
            (
                "term",
                "Degree-days",
                "Heat added up over time: 1 degree-day is 1 degC above 0 degC for 24 hours. It counts from "
                "when the logger was switched on.",
            ),
            (
                "term",
                "Dew point and its depression",
                "The temperature at which the air would start to form dew. The closer the "
                "air temperature is to it (small depression), the more likely dew is.",
            ),
            ("term", "RH", "Relative humidity of the air, in percent."),
            (
                "term",
                "SHT31 and BME680",
                "The two air sensors. The SHT31 is the shielded outdoor one and is used whenever it is "
                "working. If it is missing or stops answering, the logger falls back to the BME680 "
                "inside the box. The 'air_sensor' column in the CSV records which one each row used.",
            ),
        ],
    ),
    (
        "Overview",
        "Overview tab",
        [
            "The first paragraph is the whole log in plain words. Under it are the details, and on the right a table with one row per day.",
            (
                "bullet",
                "'Rain mm' comes from the gauge only. 'Rain h' is hours in the RAIN state; 'wet h' is hours the leaf was wet.",
            ),
            (
                "bullet",
                "Gaps in the data mean the logger lost power or the SD card stopped writing.",
            ),
        ],
    ),
    (
        "Timeline",
        "Timeline tab",
        [
            "What to look for in the top panel:",
            (
                "bullet",
                "A steep climb of the dark line: rain starting. A staircase of small steps: light rain, each step a drop landing.",
            ),
            (
                "bullet",
                "A sudden drop: water running off the sensor. A slow fall over hours: drying.",
            ),
            (
                "bullet",
                "A line stuck high for hours with no gauge tips: the leaf is still wet after the rain.",
            ),
            (
                "bullet",
                "Orange ticks with no line movement around them are rare. A climb with no ticks is light rain the gauge missed.",
            ),
            "Under it: rain per 10 minutes with the running total, then the two signals the logger uses to spot rain, then the air.",
        ],
    ),
    (
        "Rain events",
        "Rain events tab",
        [
            "Each row is an event: when it started and ended, how long, tips and millimeters, how many minutes before the first "
            "tip the leaf noticed it, and how far the leaf reading climbed.",
            (
                "bullet",
                "A bigger 'merge' number joins nearby events into one; a smaller number splits them.",
            ),
            (
                "bullet",
                "'leaf only' rows had no gauge tip. A tip count of zero with a clear rise on the plot is most likely drizzle.",
            ),
            (
                "bullet",
                "The plot shows the event with 45 minutes either side. Red dots are the moments the logger saw rain.",
            ),
        ],
    ),
    (
        "Rain intensity",
        "Rain intensity tab",
        [
            "Left: each dot is 10 minutes. If dots climb to the right, a more jumpy leaf goes with harder rain, which would let "
            "the leaf estimate rain rate in steps finer than the gauge's 0.1 mm. The orange line is the average per band and "
            "the number is the correlation (1 = perfect).",
            "Right: gauge rainfall per hour (bars) with the leaf zig-zag (line). They should rise and fall together.",
            "With few tips there is nothing to conclude. This needs a log with real rain.",
        ],
    ),
    (
        "Day by hour",
        "Day by hour tab",
        [
            "A quick picture of many days. Long light-blue stretches after a dark blue patch are the hours the leaves stayed wet "
            "after rain, which matters most for disease. White boxes are hours with no data.",
        ],
    ),
    (
        "Temperature and degree-days",
        "Temperature and degree-days tab",
        [
            "Orange is the shielded SHT31 sensor, which reads the open air. Brown is the BME680 inside the sealed box, which "
            "the logger uses only when the SHT31 is missing or not answering. The box reads warmer than the open air in sun and "
            "lags the weather, so treat brown stretches, and the degree-days built from them, as a rough guide. "
            "The title above the chart says how much of the log came from each sensor.",
            "Degree-days restart at zero every time the logger is switched on. The small bar chart shows degree-days per day.",
        ],
    ),
    (
        "Tune the detector",
        "Tune the detector tab",
        [
            "This replays the leaf-only rain test of the firmware on the open log with the thresholds you choose. The gauge is "
            "used only to score it.",
            (
                "bullet",
                "Lower thresholds find lighter rain but risk false alarms from drift or noise.",
            ),
            (
                "bullet",
                "'Rain periods with no tip' grows when you lower a threshold. Those may be real drizzle or false alarms; "
                "only a second record of the weather can tell you which.",
            ),
            (
                "bullet",
                "Sliders here do not change the device. To use new values, edit the constants of the same names in rain_monitor.ino.",
            ),
        ],
    ),
    (
        "Diary",
        "The diary",
        [
            "Besides the CSV measurement files, the logger keeps a plain-text diary, RAINLOG.TXT, on the same memory card. "
            "It is added to, never erased, so one diary covers many start-ups and many CSV files.",
            (
                "term",
                "Start-ups (top list)",
                "One row each time the logger powered up. 'Why' is its best guess at the cause (power switched on, "
                "power dipped too low, software crashed...). 'Log' is the CSV file that start-up wrote, so you can tell "
                "which measurements belong to which start-up. 'Issues' counts sensors that were missing at start-up.",
            ),
            (
                "term",
                "Blue row",
                "The start-up that wrote the log currently open in the viewer. Open a log and the diary jumps to it.",
            ),
            (
                "term",
                "Details (bottom)",
                "What the logger found at that start-up (position, sensors, settings), then every event until the next "
                "start-up: hourly check-ins, leaf wet/dry changes, sensor changes, memory card removed and put back, "
                "GPS clock fixes, Bluetooth receivers connecting, and (RAK3312) the Wi-Fi turning on and off. "
                "Untick a kind to hide it; the hourly checks are the usual noise.",
            ),
            (
                "bullet",
                "The diary is written in UTC. This tab shows local time using the UTC offset in the toolbar.",
            ),
            (
                "bullet",
                "Many start-ups in a short time, with 'power dipped too low' or 'watchdog', point at a weak battery, "
                "a loose connection or a program hang.",
            ),
            (
                "bullet",
                "Open another diary with 'Open diary...' (for example a copy from a different logger), or start the viewer "
                "with --diary RAINLOG.TXT.",
            ),
        ],
    ),
    (
        "Sampler",
        "The samplers",
        [
            "In the ZEPHIRuS build the logger also switches two fan-motor samplers, one at a time (together they cannot get enough "
            "power). It starts a fan when all of these are true, and stops it when it starts to rain, when the air reaches freezing, "
            "or after 6 hours. The fans take turns: fan 1 after the first rain, fan 2 after the next, and so on. A run that the cold "
            "interrupts carries on later with the same fan.",
            ("bullet", "It is not raining."),
            ("bullet", "At least 2.5 mm of rain fell in the last 24 hours."),
            ("bullet", "At least 2 hours have passed since the last rain signal."),
            (
                "bullet",
                "The air is above freezing by the SHT31, or above 3 degC by the BME680 (it sits in a warm box, so it is given a buffer).",
            ),
            (
                "term",
                "Runs table (top)",
                "One row per run: which fan, when it started and ended, how many minutes it ran, why it stopped, and the rain "
                "and air at the start. 'Log ended while running' means the log stops before the run did.",
            ),
            (
                "term",
                "Plot (bottom)",
                "Green shading is a run of fan 1, purple a run of fan 2 (logs from before the fans took turns show both). Top: rain per 10 minutes (blue bars) and the rain in the last 24 hours (orange line; "
                "the dotted line is the 2.5 mm needed). Middle: air temperature against the limit the logger used. "
                "Bottom: which conditions were met at each moment, and when each fan ran. A fan starts when every blue bar is on; "
                "wherever the samplers are idle, the lowest missing bar says why.",
            ),
            (
                "bullet",
                "A short run followed by a long pause usually means rain or cold stopped it. The total run time after a rain "
                "is capped at 6 hours, however many times it stops and restarts.",
            ),
            (
                "bullet",
                "Rows are written every 10 seconds, so a start or stop time is accurate to about that.",
            ),
        ],
    ),
    (
        "caveats",
        "Things to keep in mind",
        [
            (
                "bullet",
                "The gauge only reports rain in 0.1 mm steps, and a dry funnel absorbs the first little bit. Drizzle often never tips it.",
            ),
            (
                "bullet",
                "The leaf sensor can stay wet for hours after rain, especially in cool, cloudy, humid weather. That is real wetness.",
            ),
            (
                "bullet",
                "Moving the sensor, spraying it, or wiping it makes the reading jump about and can look like rain.",
            ),
            (
                "bullet",
                "Air readings from the BME680 (brown lines, 'BME' on the logger's display) come from inside a sealed box and are only a rough guide. The SHT31 (orange, 'SHT') is the one to trust.",
            ),
            (
                "bullet",
                "Thresholds were set from a few logs from one site. Check them against your own gauge data on the tuning tab.",
            ),
        ],
    ),
]


# ---------------------------------------------------------------------------
#  Plots. Each takes an empty Figure and a loaded log, and draws on it.
# ---------------------------------------------------------------------------


def _time_axis(ax):
    loc = mdates.AutoDateLocator()
    ax.xaxis.set_major_locator(loc)
    ax.xaxis.set_major_formatter(mdates.ConciseDateFormatter(loc))


def _note(ax, text):
    ax.text(
        0.5, 0.5, text, transform=ax.transAxes, ha="center", va="center", color=GRAY
    )
    ax.set_xticks([])
    ax.set_yticks([])


def _tip_ticks(ax, d, y):
    tips = d[d["tips"] > 0]
    if len(tips):
        ax.plot(
            tips["t"],
            [y] * len(tips),
            "|",
            color=ORANGE,
            markersize=12,
            markeredgewidth=1.6,
            label="rain gauge tip",
            clip_on=False,
        )


def plot_timeline(fig, d):
    """The main picture: leaf reading shaded by state, rain, the rain evidence, and air."""
    fig.clear()
    ratios = [3.2, 1.3, 1.3, 1.3]
    spans = d.attrs.get("sampler_spans") or []
    if spans:
        ratios.append(0.45)  # a strip for the samplers
    axs = fig.subplots(
        len(ratios), 1, sharex=True, gridspec_kw=dict(height_ratios=ratios, hspace=0.12)
    )
    a1, a2, a3, a4 = axs[:4]
    if spans:
        for ax in (a1, a2, a3, a4):
            for a, b, f in spans:
                ax.axvspan(a, b, color=FAN_COLOR[f], alpha=0.12, lw=0)
        for a, b, f in spans:
            axs[4].axvspan(a, b, color=FAN_COLOR[f], alpha=0.85, lw=0)
        axs[4].set_yticks([])
        axs[4].grid(False)
        axs[4].set_ylabel("samplers", rotation=0, ha="right", va="center")

    for s, e, st in state_runs(d):
        a1.axvspan(s, e, color=STATE_FILL[st], lw=0)
    a1.plot(d["t"], d["mv"], color="#1f2937", lw=0.9, label="leaf reading")
    if d["baseline_mv"].notna().any():
        a1.plot(
            d["t"], d["baseline_mv"], color=GRAY, lw=1, ls="--", label="dry baseline"
        )
    _tip_ticks(a1, d, d["mv"].min() - 0.02 * (d["mv"].max() - d["mv"].min()))
    a1.set_ylabel("leaf, mV")
    a1.set_title(f"{d.attrs['name']}  -  leaf wetness, rain and air")
    handles, labels = a1.get_legend_handles_labels()
    if d.attrs["has_state"]:
        from matplotlib.patches import Patch

        for st, c in STATE_FILL.items():
            if (d["state"] == st).any():
                handles.append(Patch(facecolor=c, edgecolor=GRAY, linewidth=0.6))
                labels.append(st)
    if spans:
        from matplotlib.patches import Patch

        for f in sorted({sp[2] for sp in spans}):
            handles.append(Patch(facecolor=FAN_COLOR[f], alpha=0.4))
            labels.append(FAN_NAME[f] + " running")
    a1.legend(handles, labels, ncol=7, loc="upper left")

    if d.attrs["has_gauge"]:
        step = max(1, int(round(600 / d.attrs["dt"])))
        per10 = d["tips"].groupby(np.arange(len(d)) // step).sum() * 0.1
        tt = d["t"].iloc[::step].reset_index(drop=True)[: len(per10)]
        a2.bar(
            tt,
            per10.values,
            width=step * d.attrs["dt"] / 86400,
            align="edge",
            color=BLUE,
            alpha=0.8,
        )
        a2.set_ylabel("mm / 10 min")
        b2 = a2.twinx()
        b2.plot(d["t"], d["rain_mm_cum"], color=ORANGE, lw=1.6)
        b2.set_ylabel("total mm", color=ORANGE)
        b2.grid(False)
        b2.spines["right"].set_visible(True)
    else:
        _note(a2, "no rain gauge data in this log")

    a3.plot(d["t"], d["rise10"], color=BLUE, lw=0.8, label="rise over 10 min (mV)")
    a3.axhline(DEFAULTS["rise_mv"], color=BLUE, lw=0.8, ls=":")
    a3.set_ylabel("rise, mV", color=BLUE)
    b3 = a3.twinx()
    b3.plot(
        d["t"], d["zig"], color=RED, lw=0.7, alpha=0.8, label="zig-zag over 1 min (mV)"
    )
    b3.axhline(DEFAULTS["activity_mv"], color=RED, lw=0.8, ls=":")
    b3.set_ylabel("zig-zag, mV", color=RED)
    b3.grid(False)
    b3.spines["right"].set_visible(True)
    a3.text(
        0.5,
        0.97,
        "rain evidence from the leaf (dotted lines: firmware thresholds)",
        transform=a3.transAxes,
        ha="center",
        va="top",
        fontsize=8,
        color=GRAY,
    )

    if d.attrs["has_air"]:
        air_lines(a4, d, "temp_c", lw=1, label="temperature")
        a4.plot(
            d["t"],
            d["dewpt_c"],
            color=ORANGE,
            lw=0.8,
            ls="--",
            alpha=0.5,
            label="dew point",
        )
        a4.set_ylabel("degC")
        a4.legend(loc="center right", ncol=2)
        b4 = a4.twinx()
        b4.plot(d["t"], d["rh_pct"], color=SKY, lw=1)
        b4.set_ylabel("RH %", color=SKY)
        b4.grid(False)
        b4.spines["right"].set_visible(True)
    else:
        _note(a4, "no air data in this log")
    _time_axis(axs[-1])
    fig.subplots_adjust(left=0.07, right=0.93, top=0.95, bottom=0.07)


def plot_event(fig, d, events, i, margin_min=45):
    """Zoom on one rain event: leaf reading and the gauge, with the moment each noticed it."""
    fig.clear()
    if events.empty or i is None or i >= len(events):
        _note(fig.subplots(), "no rain events to show")
        return
    ev = events.iloc[i]
    lo = ev["start"] - pd.Timedelta(minutes=margin_min)
    hi = ev["end"] + pd.Timedelta(minutes=margin_min)
    seg = d[(d["t"] >= lo) & (d["t"] <= hi)]
    a1, a2 = fig.subplots(
        2, 1, sharex=True, gridspec_kw=dict(height_ratios=[3, 1.4], hspace=0.1)
    )
    for s, e, st in state_runs(seg.reset_index(drop=True)):
        a1.axvspan(s, e, color=STATE_FILL[st], lw=0)
    a1.plot(seg["t"], seg["mv"], color="#1f2937", lw=1.1)
    sig = seg[seg["sig"]]
    a1.plot(sig["t"], sig["mv"], ".", color=RED, ms=3, label="rain signal")
    a1.axvline(ev["start"], color=RED, lw=1, ls="--", label="first rain signal")
    _tip_ticks(a1, seg, seg["mv"].min())
    a1.set_ylabel("leaf, mV")
    a1.set_title(
        f"Event {i + 1}: {ev['start']:%b %d %H:%M} to {ev['end']:%H:%M}   "
        f"{ev['minutes']:.0f} min, {ev['tips']:.0f} tips ({ev['mm']:.1f} mm)"
    )
    a1.legend(loc="upper left", ncol=3)
    a2.plot(seg["t"], seg["zig"], color=RED, lw=0.8, label="zig-zag")
    a2.plot(
        seg["t"],
        seg["rise10"].clip(lower=0) / 10,
        color=BLUE,
        lw=0.8,
        label="rise10 / 10",
    )
    a2.set_ylabel("mV")
    a2.legend(loc="upper left", ncol=2)
    _time_axis(a2)
    fig.subplots_adjust(left=0.08, right=0.97, top=0.92, bottom=0.09)


def plot_intensity(fig, d):
    """Does the leaf's jitter tell you how hard it is raining? Compare with the gauge."""
    fig.clear()
    a1, a2 = fig.subplots(1, 2, gridspec_kw=dict(wspace=0.28))
    if not d.attrs["has_gauge"] or d["tips"].sum() == 0:
        _note(a1, "needs a log with rain gauge tips")
        _note(a2, "")
        return
    step = max(1, int(round(600 / d.attrs["dt"])))
    grp = np.arange(len(d)) // step
    w = (
        pd.DataFrame(
            {"tips": d["tips"].values, "zig": d["zig"].values, "mv": d["mv"].values}
        )
        .groupby(grp)
        .agg(tips=("tips", "sum"), zig=("zig", "mean"), mv=("mv", "mean"))
    )
    w = w[w["tips"].index >= 1]
    rate = w["tips"] * 0.1 * 6
    rng = np.random.default_rng(1)
    a1.scatter(
        w["zig"], rate + rng.normal(0, 0.05, len(w)), s=14, color=BLUE, alpha=0.5, lw=0
    )
    bins = [0, 0.1, 0.3, 0.6, 1, 2, 4, 100]
    cut = pd.cut(w["zig"], bins)
    m = (
        pd.DataFrame({"zig": w["zig"], "rate": rate})
        .groupby(cut, observed=True)
        .agg(zig=("zig", "mean"), rate=("rate", "mean"), n=("rate", "size"))
    )
    a1.plot(
        m["zig"],
        m["rate"],
        "o-",
        color=ORANGE,
        lw=1.6,
        ms=5,
        label="average per zig-zag band",
    )
    a1.set_xlabel("leaf zig-zag, mV per sample (10-minute average)")
    a1.set_ylabel("gauge rate, mm / hour")
    a1.set_title("leaf jitter vs. rain rate")
    a1.legend(loc="upper left")
    r = (
        np.corrcoef(w["zig"], w["tips"])[0, 1]
        if len(w) > 2 and w["tips"].std() > 0
        else np.nan
    )
    a1.text(
        0.98,
        0.04,
        f"correlation with tips: {r:.2f}",
        transform=a1.transAxes,
        ha="right",
        color=GRAY,
    )

    hourly = d.set_index("t")["tips"].resample("1h").sum() * 0.1
    zh = d.set_index("t")["zig"].resample("1h").mean()
    a2.bar(
        hourly.index,
        hourly.values,
        width=1 / 24 * 0.9,
        align="edge",
        color=BLUE,
        alpha=0.85,
    )
    a2.set_ylabel("gauge, mm per hour")
    b = a2.twinx()
    b.plot(
        zh.index + pd.Timedelta(minutes=30),
        zh.values,
        color=RED,
        lw=1.5,
        marker="o",
        ms=3,
    )
    b.set_ylabel("leaf zig-zag", color=RED)
    b.grid(False)
    b.spines["right"].set_visible(True)
    a2.set_title("hour by hour")
    _time_axis(a2)
    fig.subplots_adjust(left=0.07, right=0.93, top=0.92, bottom=0.14)


def plot_barcode(fig, d):
    """One row per day, one cell per hour: how the days looked, plus gauge tips and daily totals."""
    fig.clear()
    if not d.attrs["has_state"]:
        _note(fig.subplots(), "this log has no wetness state column")
        return
    day = d["t"].dt.date
    hour = d["t"].dt.hour
    frame = pd.DataFrame(
        {
            "day": day,
            "hour": hour,
            "rain": (d["state"] == "RAIN").astype(float),
            "wet": d["state"].isin(["RAIN", "WET", "DEW"]).astype(float),
            "tips": d["tips"],
        }
    )
    g = frame.groupby(["day", "hour"]).mean()
    tips = frame.groupby(["day", "hour"])["tips"].sum()
    days = sorted(frame["day"].unique())
    grid = np.full((len(days), 24), np.nan)
    dot = np.zeros((len(days), 24))
    for (dy, hr), row in g.iterrows():
        v = 2 if row["rain"] >= 0.1 else (1 if row["wet"] >= 0.5 else 0)
        grid[days.index(dy), hr] = v
        dot[days.index(dy), hr] = tips.loc[(dy, hr)]
    cmap = ListedColormap([STATE_FILL["DRY"], STATE_FILL["WET"], STATE_FILL["RAIN"]])
    cmap.set_bad("white")
    a, b = fig.subplots(1, 2, gridspec_kw=dict(width_ratios=[3.2, 1], wspace=0.08))
    a.grid(False)
    a.imshow(grid, aspect="auto", cmap=cmap, vmin=0, vmax=2, interpolation="nearest")
    yy, xx = np.nonzero(dot)
    a.scatter(
        xx,
        yy,
        s=18 + dot[yy, xx] * 6,
        color=ORANGE,
        edgecolor="white",
        lw=0.6,
        zorder=3,
        label="gauge tips (bigger = more)",
    )
    a.set_xticks(range(0, 24, 3))
    a.set_xticklabels([f"{h:02d}:00" for h in range(0, 24, 3)])
    a.set_yticks(range(len(days)))
    a.set_yticklabels([str(x) for x in days])
    a.set_title(
        "each hour of each day:  dry (sand)   wet (light blue, includes dew)   raining (blue)"
    )
    a.legend(loc="lower right")
    a.spines[:].set_visible(False)
    t = daily_table(d)
    b.barh(range(len(days)), t["rain_mm"], color=ORANGE)
    for i, v in enumerate(t["rain_mm"]):
        b.text(v, i, f" {v:.1f} mm", va="center", fontsize=8)
    b.set_ylim(len(days) - 0.5, -0.5)
    b.set_yticks([])
    b.set_xlim(0, max(1, t["rain_mm"].max()) * 1.4)
    b.set_title("gauge")
    fig.subplots_adjust(left=0.1, right=0.97, top=0.9, bottom=0.12)


def plot_temperature(fig, d):
    fig.clear()
    if not d.attrs["has_air"]:
        _note(fig.subplots(), "no air data in this log")
        return
    a1, a2 = fig.subplots(
        2, 1, sharex=True, gridspec_kw=dict(height_ratios=[1.3, 1], hspace=0.12)
    )
    a1.axhline(0, color=GRAY, lw=0.8)
    air_lines(a1, d, "temp_c", lw=1.1, label="temperature")
    a1.plot(d["t"], d["dewpt_c"], color=SKY, lw=1, ls="--", label="dew point")
    a1.fill_between(
        d["t"],
        d["temp_c"],
        d["dewpt_c"],
        color=SKY,
        alpha=0.12,
        label="dew point depression",
    )
    a1.set_ylabel("degC")
    a1.set_title(
        f"air temperature: {air_source_text(d, short=True)}"
        + ("" if d.attrs["air_share"]["SHT31"] > 0 else " (a rough guide only)"),
        fontsize=10,
    )
    a1.legend(loc="upper left", ncol=3)
    a2.plot(d["t"], d["dd"], color=GREEN, lw=1.8)
    a2.set_ylabel("degree-days above 0 degC")
    a2.set_title(f"cumulative degree-days  ({d.attrs['dd_source']})", fontsize=9)
    _time_axis(a2)
    t = daily_table(d)
    if len(t) > 1:
        ins = a2.inset_axes([0.02, 0.45, 0.28, 0.5])
        ins.bar(range(len(t)), t["dd"], color=GREEN, alpha=0.7)
        ins.set_xticks(range(len(t)))
        ins.set_xticklabels([str(x)[5:] for x in t["day"]])
        ins.set_title("per day", fontsize=8)
        ins.tick_params(labelsize=7)
        ins.grid(False)
    fig.subplots_adjust(left=0.08, right=0.97, top=0.93, bottom=0.08)


def plot_tuning(fig, d, params):
    """Replay the firmware's leaf-only rain test with your own thresholds and score it against the gauge."""
    fig.clear()
    a1, a2 = fig.subplots(
        2, 1, sharex=True, gridspec_kw=dict(height_ratios=[3, 1.4], hspace=0.1)
    )
    r = replay_detector(d, **params)
    active = r["active"]
    a1.plot(d["t"], d["mv"], color="#1f2937", lw=0.9)
    lo, hi = d["mv"].min(), d["mv"].max()
    a1.fill_between(
        d["t"],
        lo,
        hi,
        where=active,
        color=BLUE,
        alpha=0.18,
        lw=0,
        label="rain active (replay)",
    )
    _tip_ticks(a1, d, lo - 0.02 * (hi - lo))
    a1.set_ylabel("leaf, mV")
    a1.set_title(
        "leaf-only rain detection with your thresholds (gauge tips shown for reference)"
    )
    a1.legend(loc="upper left", ncol=2)
    a2.plot(d["t"], r["zig"], color=RED, lw=0.7, label="zig-zag")
    a2.axhline(params["activity_mv"], color=RED, ls=":", lw=1)
    a2.plot(
        d["t"], np.clip(r["rise"], 0, None) / 10, color=BLUE, lw=0.7, label="rise / 10"
    )
    a2.axhline(params["rise_mv"] / 10, color=BLUE, ls=":", lw=1)
    a2.set_ylabel("mV")
    a2.set_ylim(0, max(2, min(8, np.nanpercentile(r["zig"], 99.5) * 1.5)))
    a2.legend(loc="upper left", ncol=2)
    _time_axis(a2)
    fig.subplots_adjust(left=0.08, right=0.97, top=0.93, bottom=0.08)
    return score_detector(d, r, params["hold_min"])


def score_detector(d, r, hold_min):
    """Plain-language scorecard for a replayed detector."""
    t = d["uptime_s"].values.astype(float)
    sig = r["leaf_sig"]
    out = []
    tip_t = t[d["tips"].values > 0]
    if len(tip_t):
        covered = sum(
            bool(r["active"][np.searchsorted(t, x)])
            if np.searchsorted(t, x) < len(t)
            else False
            for x in tip_t
        )
        out.append(
            f"Gauge tips seen by the leaf: {covered} of {len(tip_t)}  ({100 * covered / len(tip_t):.0f}%)"
        )
    idx = np.flatnonzero(sig)
    if len(idx):
        breaks = np.flatnonzero(np.diff(t[idx]) > hold_min * 60)
        starts = np.r_[t[idx][0], t[idx][breaks + 1]]
        ends = np.r_[t[idx][breaks], t[idx][-1]]
        leads, unconfirmed = [], 0
        for a, b in zip(starts, ends):
            near = tip_t[(tip_t >= a - 600) & (tip_t <= b + 600)]
            if len(near):
                leads.append((near[0] - a) / 60)
            else:
                unconfirmed += 1
        out.append(f"Rain periods found: {len(starts)}")
        out.append(f"  with a gauge tip nearby: {len(starts) - unconfirmed}")
        out.append(f"  with no tip (drizzle or false alarm): {unconfirmed}")
        if leads:
            out.append(
                f"Leaf notices rain {np.median(leads):.0f} min before the first tip (median)"
            )
    else:
        out.append("No rain signals with these thresholds.")
    out.append(f"Rain 'active' {100 * r['active'].mean():.0f}% of the time")
    return "\n".join(out)


# ---------------------------------------------------------------------------
#  Command-line export (no window needed)
# ---------------------------------------------------------------------------


def export_png(d, outdir, sampler=None):
    os.makedirs(outdir, exist_ok=True)
    events = find_events(d)
    d.attrs["sampler_spans"] = sampler_spans(sampler) if sampler is not None else []
    jobs = [
        ("timeline", lambda f: plot_timeline(f, d), (13, 9)),
        ("intensity", lambda f: plot_intensity(f, d), (13, 5)),
        (
            "days",
            lambda f: plot_barcode(f, d),
            (13, 4 + 0.5 * d["t"].dt.date.nunique()),
        ),
        ("temperature", lambda f: plot_temperature(f, d), (13, 7)),
        ("tuning", lambda f: plot_tuning(f, d, DEFAULTS), (13, 7)),
    ]
    if len(events):
        jobs.append(("event1", lambda f: plot_event(f, d, events, 0), (11, 6)))
    if sampler is not None:
        jobs.append(("sampler", lambda f: plot_sampler(f, sampler, d), (13, 8)))
    for name, fn, size in jobs:
        fig = Figure(figsize=size, dpi=110)
        fn(fig)
        path = os.path.join(
            outdir, f"{os.path.splitext(d.attrs['name'])[0]}_{name}.png"
        )
        fig.savefig(path)
        print("wrote", path)
    with open(
        os.path.join(outdir, os.path.splitext(d.attrs["name"])[0] + "_summary.txt"), "w"
    ) as f:
        f.write(narrative(d, events) + "\n\n" + summary_text(d, events) + "\n")
        if sampler is not None:
            f.write("\n" + sampler_summary(sampler) + "\n")


# ---------------------------------------------------------------------------
#  The window
# ---------------------------------------------------------------------------


def run_gui(paths, utc_offset, diary=None, sampler=None):
    import tkinter as tk
    from tkinter import ttk, filedialog, messagebox
    from tkinter import font as tkfont
    from matplotlib.backends.backend_tkagg import (
        FigureCanvasTkAgg,
        NavigationToolbar2Tk,
    )

    class Tip:
        """A small hover note for a widget."""

        def __init__(self, widget, text):
            self.widget, self.text, self.win = widget, text, None
            widget.bind("<Enter>", self.show)
            widget.bind("<Leave>", self.hide)

        def show(self, event=None):
            if self.win:
                return
            x = self.widget.winfo_rootx() + 12
            y = self.widget.winfo_rooty() + self.widget.winfo_height() + 4
            self.win = tk.Toplevel(self.widget)
            self.win.wm_overrideredirect(True)
            self.win.wm_geometry(f"+{x}+{y}")
            tk.Label(
                self.win,
                text=self.text,
                justify="left",
                background="#fffbe6",
                relief="solid",
                borderwidth=1,
                wraplength=320,
                padx=6,
                pady=4,
            ).pack()

        def hide(self, event=None):
            if self.win:
                self.win.destroy()
                self.win = None

    class PlotPane(ttk.Frame):
        """A matplotlib figure with its toolbar (zoom, pan, save as PNG), under a short note on what it shows."""

        def __init__(self, parent, app=None, tab=None, size=(9, 6)):
            super().__init__(parent)
            if app is not None:
                app.add_caption(self, tab)
            self.fig = Figure(figsize=size, dpi=100)
            self.canvas = FigureCanvasTkAgg(self.fig, master=self)
            NavigationToolbar2Tk(self.canvas, self).update()
            self.canvas.get_tk_widget().pack(fill="both", expand=True)

        def redraw(self):
            self.canvas.draw_idle()

    class App(tk.Tk):
        def __init__(self):
            super().__init__()
            self.title("Rain Monitor viewer")
            self.geometry("1280x820")
            self.logs = {}  # file name -> path
            self.d = None
            self.events = pd.DataFrame()
            self.dirty = set()
            self.offset = tk.DoubleVar(value=utc_offset)
            self.gap = tk.DoubleVar(value=30.0)
            self.tune = {k: tk.DoubleVar(value=v) for k, v in DEFAULTS.items()}
            self._tune_job = None
            self.diary = None
            self.diary_path = None
            self.sampler = None
            self.sampler_path = None
            self._build()
            if diary:
                self.load_diary(diary)
            if sampler:
                self.open_sampler(sampler)
            for p in paths:
                self.open_file(p)
            if not paths:
                self.tabs.select(self.t_help)  # first launch: start on the guide
            else:
                self.tabs.select(self.t_over)

        # ----- layout -----
        def _build(self):
            bar = ttk.Frame(self, padding=6)
            bar.pack(fill="x")
            ttk.Button(bar, text="Open CSV...", command=self.choose_files).pack(
                side="left"
            )
            ttk.Label(bar, text="  Log:").pack(side="left")
            self.picker = ttk.Combobox(bar, state="readonly", width=34)
            self.picker.pack(side="left")
            self.picker.bind("<<ComboboxSelected>>", lambda e: self.pick())
            ttk.Label(bar, text="   Show times as UTC +").pack(side="left")
            sp = ttk.Spinbox(
                bar,
                from_=-12,
                to=14,
                increment=1,
                width=5,
                textvariable=self.offset,
                command=self.reload_current,
            )
            sp.pack(side="left")
            sp.bind("<Return>", lambda e: self.reload_current())
            ttk.Label(bar, text="h  (log times are UTC)", foreground="#6b7280").pack(
                side="left"
            )
            Tip(self.picker, "Switch between the logs you have opened.")
            Tip(
                sp,
                "The logger writes UTC. Enter your hours from UTC (Pacific standard time is -8) "
                "and every plot and table is shown in local time.",
            )

            # Color key that stays visible on every tab
            key = ttk.Frame(bar)
            key.pack(side="right")
            ttk.Label(key, text="Key: ").pack(side="left")
            for state, note in (
                ("DRY", "leaf dry"),
                ("WET", "wet, rain stopped"),
                ("DEW", "wet, no rain: dew or fog"),
                ("RAIN", "wet and raining"),
            ):
                lab = tk.Label(
                    key,
                    text=f" {state} ",
                    background=STATE_FILL[state],
                    relief="solid",
                    borderwidth=1,
                )
                lab.pack(side="left", padx=2)
                Tip(lab, note)
            gauge = tk.Label(key, text=" | gauge tip ", foreground=ORANGE)
            gauge.pack(side="left", padx=2)
            Tip(
                gauge,
                "Orange ticks and dots in the plots are rain gauge tips: 0.1 mm each.",
            )

            menubar = tk.Menu(self)
            helpmenu = tk.Menu(menubar, tearoff=0)
            helpmenu.add_command(
                label="Guide to this tab   (F1)", command=self.help_for_current
            )
            helpmenu.add_command(
                label="What am I looking at?", command=lambda: self.show_help("start")
            )
            helpmenu.add_command(
                label="Color key", command=lambda: self.show_help("colors")
            )
            helpmenu.add_command(
                label="Glossary", command=lambda: self.show_help("terms")
            )
            helpmenu.add_command(
                label="Things to keep in mind",
                command=lambda: self.show_help("caveats"),
            )
            menubar.add_cascade(label="Help", menu=helpmenu)
            self.config(menu=menubar)
            self.bind("<F1>", lambda e: self.help_for_current())

            self.tabs = ttk.Notebook(self)
            self.tabs.pack(fill="both", expand=True)
            self.tabs.bind("<<NotebookTabChanged>>", lambda e: self.draw_visible())

            # Help
            self.t_help = ttk.Frame(self.tabs)
            self.tabs.add(self.t_help, text="Help")
            scroll = ttk.Scrollbar(self.t_help)
            scroll.pack(side="right", fill="y")
            self.help_text = tk.Text(
                self.t_help,
                wrap="word",
                padx=16,
                pady=12,
                yscrollcommand=scroll.set,
                font=("TkDefaultFont", 11),
                spacing3=6,
                cursor="arrow",
            )
            self.help_text.pack(fill="both", expand=True)
            scroll.config(command=self.help_text.yview)
            self.render_help()

            # Overview
            self.t_over = ttk.Frame(self.tabs)
            self.tabs.add(self.t_over, text="Overview")
            self.add_caption(self.t_over, "Overview")
            paned = ttk.PanedWindow(self.t_over, orient="horizontal")
            paned.pack(fill="both", expand=True)
            body_font, mono_font = self.pick_fonts()
            self.text = tk.Text(
                paned,
                font=body_font,
                wrap="word",
                width=70,
                padx=12,
                pady=10,
                spacing1=2,
                spacing3=2,
                cursor="arrow",
            )
            self.text.tag_configure(
                "head",
                font=(body_font[0], body_font[1], "bold"),
                spacing1=10,
                spacing3=4,
            )
            self.text.tag_configure("mono", font=mono_font)
            paned.add(self.text, weight=3)
            right = ttk.Frame(paned)
            paned.add(right, weight=2)
            ttk.Label(
                right, text="Day by day", font=("TkDefaultFont", 10, "bold")
            ).pack(anchor="w", padx=6, pady=4)
            cols = ("day", "rain mm", "rain h", "wet h", "T min", "T max", "deg-days")
            self.day_tree = ttk.Treeview(
                right, columns=cols, show="headings", height=14
            )
            for c in cols:
                self.day_tree.heading(c, text=c)
                self.day_tree.column(c, width=70, anchor="e")
            self.day_tree.column("day", width=90, anchor="w")
            self.day_tree.pack(fill="both", expand=True, padx=6)

            # Diary
            self.t_diary = ttk.Frame(self.tabs)
            self.tabs.add(self.t_diary, text="Diary")
            self.add_caption(self.t_diary, "Diary")
            dbar = ttk.Frame(self.t_diary, padding=(8, 0))
            dbar.pack(fill="x")
            ttk.Button(dbar, text="Open diary...", command=self.choose_diary).pack(
                side="left"
            )
            self.diary_label = ttk.Label(dbar, text="No diary loaded.")
            self.diary_label.pack(side="left", padx=8)
            dshow = ttk.Frame(self.t_diary, padding=(8, 4))
            dshow.pack(fill="x")
            ttk.Label(dshow, text="Show events:").pack(side="left")
            self.diary_show = {}
            for kind, label in DIARY_KINDS:
                var = tk.BooleanVar(value=True)
                self.diary_show[kind] = var
                ttk.Checkbutton(
                    dshow, text=label, variable=var, command=self.show_diary_run
                ).pack(side="left", padx=4)
            dcols = ("started", "why", "log", "issues")
            self.run_tree = ttk.Treeview(
                self.t_diary, columns=dcols, show="headings", height=6
            )
            for c, w in (("started", 170), ("why", 380), ("log", 100), ("issues", 60)):
                self.run_tree.heading(c, text=c)
                self.run_tree.column(c, width=w, anchor="w")
            self.run_tree.tag_configure("mine", background="#DBEAFE")
            self.run_tree.pack(fill="x", padx=6)
            self.run_tree.bind("<<TreeviewSelect>>", lambda e: self.show_diary_run())
            dscroll = ttk.Scrollbar(self.t_diary)
            dscroll.pack(side="right", fill="y")
            self.diary_text = tk.Text(
                self.t_diary,
                wrap="word",
                padx=12,
                pady=8,
                font=body_font,
                yscrollcommand=dscroll.set,
                state="disabled",
            )
            dscroll.config(command=self.diary_text.yview)
            self.diary_text.tag_configure(
                "head", font=(body_font[0], body_font[1] + 1, "bold"), spacing1=6
            )
            self.diary_text.tag_configure("warn", foreground="#B45309")
            self.diary_text.pack(fill="both", expand=True)

            # Timeline
            self.timeline = PlotPane(self.tabs, self, "Timeline")
            self.tabs.add(self.timeline, text="Timeline")

            # Sampler
            self.t_sampler = ttk.Frame(self.tabs)
            self.tabs.add(self.t_sampler, text="Sampler")
            self.add_caption(self.t_sampler, "Sampler")
            sbar = ttk.Frame(self.t_sampler, padding=(8, 0))
            sbar.pack(fill="x")
            ttk.Button(
                sbar, text="Open sampler log...", command=self.choose_sampler
            ).pack(side="left")
            self.sampler_label = ttk.Label(
                sbar,
                text="No sampler log. Open a RAINnnnn.CSV from a ZEPHIRuS logger, or choose one.",
            )
            self.sampler_label.pack(side="left", padx=8)
            scols = (
                "#",
                "fan",
                "start",
                "end",
                "minutes",
                "ended because",
                "rain 24 h at start (mm)",
                "air at start (C)",
            )
            self.run_table = ttk.Treeview(
                self.t_sampler, columns=scols, show="headings", height=6
            )
            for c in scols:
                self.run_table.heading(c, text=c)
                self.run_table.column(c, width=110, anchor="e")
            self.run_table.column("start", width=140, anchor="w")
            self.run_table.column("end", width=140, anchor="w")
            self.run_table.column("ended because", width=210, anchor="w")
            self.run_table.column("#", width=40)
            self.run_table.column("fan", width=130, anchor="w")
            self.run_table.pack(fill="x", padx=6)
            self.sampler_pane = PlotPane(self.t_sampler)
            self.sampler_pane.pack(fill="both", expand=True)

            # Events
            self.t_events = ttk.Frame(self.tabs)
            self.tabs.add(self.t_events, text="Rain events")
            self.add_caption(self.t_events, "Rain events")
            top = ttk.Frame(self.t_events, padding=6)
            top.pack(fill="x")
            ttk.Label(top, text="Merge signals closer than").pack(side="left")
            g = ttk.Spinbox(
                top,
                from_=5,
                to=180,
                increment=5,
                width=5,
                textvariable=self.gap,
                command=self.refresh_events,
            )
            g.pack(side="left", padx=4)
            g.bind("<Return>", lambda e: self.refresh_events())
            Tip(
                g,
                "Rain signals closer together than this are one event. A storm with a short pause stays one event; "
                "lower the number to split it.",
            )
            ttk.Label(
                top, text="minutes into one event.  Click an event to zoom in."
            ).pack(side="left")
            ecols = (
                "#",
                "start",
                "end",
                "min",
                "tips",
                "mm",
                "leaf leads gauge (min)",
                "peak rise mV",
                "kind",
            )
            self.ev_tree = ttk.Treeview(
                self.t_events, columns=ecols, show="headings", height=7
            )
            for c in ecols:
                self.ev_tree.heading(c, text=c)
                self.ev_tree.column(c, width=90, anchor="e")
            self.ev_tree.column("start", width=130, anchor="w")
            self.ev_tree.column("end", width=130, anchor="w")
            self.ev_tree.column("kind", width=100, anchor="w")
            self.ev_tree.column("#", width=40)
            self.ev_tree.pack(fill="x", padx=6)
            self.ev_tree.bind("<<TreeviewSelect>>", lambda e: self.draw_event())
            self.event_pane = PlotPane(self.t_events)
            self.event_pane.pack(fill="both", expand=True)

            # Other plots
            self.intensity = PlotPane(self.tabs, self, "Rain intensity")
            self.tabs.add(self.intensity, text="Rain intensity")
            self.barcode = PlotPane(self.tabs, self, "Day by hour")
            self.tabs.add(self.barcode, text="Day by hour")
            self.temp = PlotPane(self.tabs, self, "Temperature and degree-days")
            self.tabs.add(self.temp, text="Temperature and degree-days")

            # Tuning
            self.t_tune = ttk.Frame(self.tabs)
            self.tabs.add(self.t_tune, text="Tune the detector")
            self.add_caption(self.t_tune, "Tune the detector")
            panel = ttk.Frame(self.t_tune, padding=10)
            panel.pack(side="left", fill="y")
            ttk.Label(
                panel,
                text="Replay the firmware's leaf rain test\nwith your own thresholds.\n"
                "The gauge is used only to score it.",
                justify="left",
            ).pack(anchor="w", pady=(0, 10))
            self.tune_labels = {}
            specs = [
                (
                    "rise_mv",
                    "RAIN_RISE_MV: rise in 10 min (mV)",
                    1,
                    20,
                    "How far the reading must climb within the rise window to count as water arriving. Lower finds "
                    "lighter rain but risks false alarms from drift. Firmware: 4 mV.",
                ),
                (
                    "activity_mv",
                    "RAIN_ACTIVITY_MV: zig-zag (mV)",
                    0.05,
                    2,
                    "How much the reading must jump up and down per sample over the last minute (drops landing and "
                    "running off). Firmware: 0.3 mV.",
                ),
                (
                    "zigzag_samples",
                    "ZIGZAG_SAMPLES (x 10 s)",
                    3,
                    18,
                    "Length of the zig-zag window in 10-second samples. Shorter = the signal stops sooner after the "
                    "rain does. Firmware: 6 (one minute).",
                ),
                (
                    "rise_samples",
                    "RISE_WINDOW_SAMPLES (x 10 s)",
                    12,
                    120,
                    "Length of the rise window in 10-second samples. Firmware: 60 (ten minutes).",
                ),
                (
                    "hold_min",
                    "RAIN_HOLD (minutes)",
                    2,
                    90,
                    "How long rain stays 'active' after the last signal. Firmware: 30. The longest quiet gap inside "
                    "one real storm in the sample logs was 27 minutes.",
                ),
            ]
            for key, label, lo, hi, tip in specs:
                lab = ttk.Label(panel, text=label)
                lab.pack(anchor="w")
                Tip(lab, tip)
                row = ttk.Frame(panel)
                row.pack(fill="x", pady=(0, 8))
                ttk.Scale(
                    row,
                    from_=lo,
                    to=hi,
                    variable=self.tune[key],
                    length=210,
                    command=lambda v, k=key: self.tune_changed(k),
                ).pack(side="left")
                self.tune_labels[key] = ttk.Label(row, width=7)
                self.tune_labels[key].pack(side="left", padx=6)
            ttk.Button(
                panel, text="Reset to firmware defaults", command=self.tune_reset
            ).pack(anchor="w", pady=6)
            self.score = tk.Label(
                panel,
                justify="left",
                anchor="w",
                font=("Courier", 9),
                bg="#f3f4f6",
                padx=8,
                pady=8,
            )
            self.score.pack(fill="x", pady=10)
            self.tune_pane = PlotPane(self.t_tune)
            self.tune_pane.pack(side="left", fill="both", expand=True)
            self.update_tune_labels()

            self.status = ttk.Label(
                self,
                text="Open a RAINnnnn.CSV (or older WETnnnn.CSV) log to begin.",
                padding=4,
            )
            self.status.pack(fill="x")

        # ----- help -----
        def add_caption(self, parent, tab):
            """A one-or-two-line note at the top of a tab, with a link to the full help."""
            bar = ttk.Frame(parent, padding=(8, 6))
            bar.pack(side="top", fill="x")
            ttk.Button(bar, text="More help", command=lambda: self.show_help(tab)).pack(
                side="right", padx=(8, 0)
            )
            ttk.Label(
                bar,
                text=CAPTIONS[tab],
                wraplength=1080,
                justify="left",
                foreground="#374151",
            ).pack(side="left", fill="x", expand=True)

        def render_help(self):
            t = self.help_text
            t.tag_configure(
                "h1", font=("TkDefaultFont", 15, "bold"), spacing1=14, spacing3=6
            )
            t.tag_configure("term", font=("TkDefaultFont", 11, "bold"))
            t.tag_configure("bullet", lmargin1=24, lmargin2=40)
            for state, color in STATE_FILL.items():
                t.tag_configure(
                    "sw_" + state, background=color, borderwidth=1, relief="solid"
                )
            for key, title, items in HELP:
                t.mark_set("sec_" + key, "end-1c")
                t.mark_gravity("sec_" + key, "left")
                t.insert("end", title + "\n", "h1")
                for item in items:
                    if isinstance(item, str):
                        t.insert("end", item + "\n")
                    elif item[0] == "swatch":
                        t.insert("end", "   " + item[1] + "   ", "sw_" + item[1])
                        t.insert("end", "  " + item[2] + "\n")
                    elif item[0] == "term":
                        t.insert("end", item[1] + ".  ", "term")
                        t.insert("end", item[2] + "\n")
                    elif item[0] == "bullet":
                        t.insert("end", "\u2022  " + item[1] + "\n", "bullet")
            t.config(state="disabled")

        def show_help(self, key):
            """Jump to a section of the Help tab: a section key, or a tab name."""
            keys = {k for k, _, _ in HELP}
            if key not in keys:
                key = "start"
            self.tabs.select(self.t_help)
            self.help_text.yview("sec_" + key)

        def help_for_current(self):
            name = self.tabs.tab(self.tabs.select(), "text")
            self.show_help(name)

        # ----- diary -----
        def choose_diary(self):
            path = filedialog.askopenfilename(
                title="Open the diary",
                filetypes=[("Diary", "*.TXT *.txt"), ("All files", "*.*")],
            )
            if path:
                self.load_diary(path)

        def load_diary(self, path):
            try:
                self.diary = parse_diary(path)
            except Exception as exc:  # a bad file should not end the app
                messagebox.showerror(
                    "Could not open diary", f"{os.path.basename(path)}\n\n{exc}"
                )
                return
            self.diary_path = path
            self.fill_diary()

        def auto_diary(self, log_path):
            """Load RAINLOG.TXT from the folder of a log, unless it is already loaded."""
            folder = os.path.dirname(os.path.abspath(log_path))
            for name in os.listdir(folder):
                if name.upper() == "RAINLOG.TXT":
                    path = os.path.join(folder, name)
                    if path != self.diary_path:
                        self.load_diary(path)
                    return

        def fill_diary(self):
            for row in self.run_tree.get_children():
                self.run_tree.delete(row)
            if not self.diary:
                return
            runs = self.diary["runs"]
            mine = (
                diary_run_for_csv(runs, self.d.attrs["name"])
                if self.d is not None
                else None
            )
            self.diary_label.config(text=f"{self.diary_path}   ({len(runs)} start-ups)")
            off = self.offset.get()
            for i, run in enumerate(runs):
                when = (
                    ""
                    if run["start"] is None
                    else f"{_local(run['start'], off):%Y-%m-%d %H:%M}"
                )
                self.run_tree.insert(
                    "",
                    "end",
                    iid=str(i),
                    tags=("mine",) if i == mine else (),
                    values=(when, run["why"], run["csv"], len(diary_issues(run)) or ""),
                )
            pick = mine if mine is not None else len(runs) - 1
            if pick >= 0:
                self.run_tree.selection_set(str(pick))
                self.run_tree.see(str(pick))
            self.show_diary_run()

        def show_diary_run(self):
            t = self.diary_text
            t.config(state="normal")
            t.delete("1.0", "end")
            sel = self.run_tree.selection()
            if not self.diary or not sel:
                intro = (
                    self.diary["intro"]
                    if self.diary
                    else "Open the diary (RAINLOG.TXT) from the memory card."
                )
                t.insert("end", intro)
            else:
                kinds = {k for k, v in self.diary_show.items() if v.get()}
                run = self.diary["runs"][int(sel[0])]
                for text, tag in diary_run_text(run, kinds, self.offset.get()):
                    t.insert("end", text, tag or ())
            t.config(state="disabled")

        # ----- sampler log -----
        def choose_sampler(self):
            path = filedialog.askopenfilename(
                title="Open a sampler log (SAMPnnnn.CSV)",
                filetypes=[("CSV logs", "*.csv *.CSV"), ("All files", "*.*")],
            )
            if path:
                self.open_sampler(path)

        def open_sampler(self, path, quiet=False):
            """Load a SAMPnnnn.CSV. Shown against the open rain log, or alone if none is open."""
            try:
                self.sampler = load_sampler(path, self.offset.get())
            except Exception as exc:
                if not quiet:
                    messagebox.showerror(
                        "Could not open sampler log",
                        f"{os.path.basename(path)}\n\n{exc}",
                    )
                self.sampler = None
                self.sampler_path = None
                return False
            self.sampler_path = path
            self.fill_sampler()
            if self.d is not None:
                self.set_data(
                    self.d
                )  # the Overview and Timeline now mention the samplers
            return True

        def auto_sampler(self, csv_path):
            """Look for the SAMPnnnn.CSV that goes with this RAINnnnn.CSV."""
            path = sampler_path_for(csv_path)
            if path:
                self.open_sampler_quietly(path)
            else:
                self.sampler = None
                self.sampler_path = None
                self.fill_sampler()

        def open_sampler_quietly(self, path):
            try:
                self.sampler = load_sampler(path, self.offset.get())
                self.sampler_path = path
            except Exception:
                self.sampler = None
                self.sampler_path = None
            self.fill_sampler()

        def reload_sampler(self):
            if self.sampler_path:
                self.open_sampler_quietly(self.sampler_path)

        def fill_sampler(self):
            for row in self.run_table.get_children():
                self.run_table.delete(row)
            self.dirty.add("sampler")
            if self.sampler is None:
                self.sampler_label.config(
                    text="No sampler log for this file. (SAMPnnnn.CSV, same number, same folder.) Choose one if you have it."
                )
                return
            runs = sampler_runs(self.sampler)
            self.sampler_label.config(
                text=f"{self.sampler.attrs['name']}:  {len(self.sampler):,} rows,  {len(runs)} run(s)"
            )
            for i, r in runs.iterrows():
                self.run_table.insert(
                    "",
                    "end",
                    values=(
                        i + 1,
                        FAN_NAME[r["fan"]],
                        f"{r['start']:%Y-%m-%d %H:%M}",
                        f"{r['end']:%Y-%m-%d %H:%M}",
                        f"{r['minutes']:.0f}",
                        r["ended_by"],
                        "" if pd.isna(r["rain24h"]) else f"{r['rain24h']:.1f}",
                        "" if pd.isna(r["temp"]) else f"{r['temp']:.1f} {r['air']}",
                    ),
                )

        # ----- loading -----
        def choose_files(self):
            files = filedialog.askopenfilenames(
                title="Open rain monitor logs",
                filetypes=[("CSV logs", "*.csv *.CSV"), ("All files", "*.*")],
            )
            for f in files:
                self.open_file(f)

        def pick_fonts(self):
            """A readable proportional font for prose and a clear monospaced one for aligned columns."""
            families = set(tkfont.families())

            def first(names, fallback):
                return next((n for n in names if n in families), fallback)

            body = first(
                [
                    "Segoe UI",
                    "SF Pro Text",
                    "Helvetica Neue",
                    "Ubuntu",
                    "DejaVu Sans",
                    "Arial",
                ],
                "TkDefaultFont",
            )
            mono = first(
                [
                    "Consolas",
                    "Menlo",
                    "DejaVu Sans Mono",
                    "Ubuntu Mono",
                    "Liberation Mono",
                ],
                "TkFixedFont",
            )
            return (body, 12), (mono, 11)

        def open_file(self, path):
            if looks_like_sampler_log(path):
                if self.open_sampler(path):
                    self.tabs.select(self.t_sampler)
                return
            try:
                d = load_log(path, self.offset.get())
            except Exception as exc:  # a bad file should not end the app
                messagebox.showerror(
                    "Could not open log", f"{os.path.basename(path)}\n\n{exc}"
                )
                return
            name = os.path.basename(path)
            self.logs[name] = path
            self.picker["values"] = list(self.logs)
            self.picker.set(name)
            self.auto_sampler(path)
            self.set_data(d)
            self.auto_diary(path)
            self.tabs.select(self.t_over)  # a newly opened log starts on the Overview

        def pick(self):
            self.reload_current()

        def reload_current(self):
            name = self.picker.get()
            if name in self.logs:
                try:
                    d = load_log(self.logs[name], self.offset.get())
                    self.reload_sampler()
                    self.set_data(d)
                except Exception as exc:
                    messagebox.showerror("Could not open log", str(exc))

        def set_data(self, d):
            self.d = d
            self.refresh_events()
            self.text.delete("1.0", "end")
            self.text.insert("end", "IN PLAIN WORDS\n", "head")
            self.text.insert("end", narrative(d, self.events) + "\n\n")
            self.text.insert("end", "THE DETAILS\n", "head")
            self.text.insert("end", summary_text(d, self.events), "mono")
            d.attrs["sampler_spans"] = (
                sampler_spans(self.sampler) if self.sampler is not None else []
            )
            if self.sampler is not None:
                self.text.insert("end", "\n\nSAMPLERS\n", "head")
                self.text.insert("end", sampler_summary(self.sampler) + "\n")
            for row in self.day_tree.get_children():
                self.day_tree.delete(row)
            for _, r in daily_table(d).iterrows():
                self.day_tree.insert(
                    "",
                    "end",
                    values=(
                        str(r["day"]),
                        f"{r['rain_mm']:.1f}",
                        f"{r['rain_h']:.1f}",
                        f"{r['wet_h']:.1f}",
                        "" if pd.isna(r["tmin"]) else f"{r['tmin']:.1f}",
                        "" if pd.isna(r["tmax"]) else f"{r['tmax']:.1f}",
                        "" if pd.isna(r["dd"]) else f"{r['dd']:.2f}",
                    ),
                )
            self.dirty = {"timeline", "intensity", "barcode", "temp", "tune", "sampler"}
            self.status.config(
                text=f"{d.attrs['name']}:  {len(d):,} rows,  {d['t'].iloc[0]:%Y-%m-%d %H:%M} to "
                f"{d['t'].iloc[-1]:%Y-%m-%d %H:%M}   (local offset UTC{self.offset.get():+g})"
            )
            self.fill_diary()
            self.draw_visible()

        # ----- events -----
        def refresh_events(self):
            if self.d is None:
                return
            self.events = find_events(self.d, self.gap.get())
            for row in self.ev_tree.get_children():
                self.ev_tree.delete(row)
            for i, e in self.events.iterrows():
                self.ev_tree.insert(
                    "",
                    "end",
                    iid=str(i),
                    values=(
                        i + 1,
                        f"{e['start']:%m-%d %H:%M}",
                        f"{e['end']:%m-%d %H:%M}",
                        f"{e['minutes']:.0f}",
                        int(e["tips"]),
                        f"{e['mm']:.1f}",
                        "" if pd.isna(e["lead_min"]) else f"{e['lead_min']:.0f}",
                        f"{e['peak_rise_mv']:.0f}",
                        e["kind"],
                    ),
                )
            if len(self.events):
                self.ev_tree.selection_set("0")
            self.dirty.add("event")
            self.draw_event()

        def draw_event(self):
            if self.d is None:
                return
            sel = self.ev_tree.selection()
            plot_event(
                self.event_pane.fig, self.d, self.events, int(sel[0]) if sel else None
            )
            self.event_pane.redraw()

        # ----- tuning -----
        def params(self):
            p = {k: v.get() for k, v in self.tune.items()}
            for k in ("zigzag_samples", "rise_samples"):
                p[k] = int(round(p[k]))
            return p

        def update_tune_labels(self):
            for k, lab in self.tune_labels.items():
                v = self.params()[k]
                lab.config(text=f"{v:g}" if isinstance(v, int) else f"{v:.2f}")

        def tune_changed(self, key):
            self.update_tune_labels()
            if self._tune_job:
                self.after_cancel(self._tune_job)
            self._tune_job = self.after(
                150, self.draw_tune
            )  # wait until the slider settles

        def tune_reset(self):
            for k, v in DEFAULTS.items():
                self.tune[k].set(v)
            self.update_tune_labels()
            self.draw_tune()

        def draw_tune(self):
            if self.d is None:
                return
            self.score.config(
                text=plot_tuning(self.tune_pane.fig, self.d, self.params())
            )
            self.tune_pane.redraw()

        # ----- drawing only what you can see -----
        def draw_visible(self):
            current = self.tabs.nametowidget(self.tabs.select())
            if current is self.t_sampler:
                if "sampler" in self.dirty and self.sampler is not None:
                    plot_sampler(self.sampler_pane.fig, self.sampler, self.d)
                    self.sampler_pane.redraw()
                    self.dirty.discard("sampler")
                return
            if self.d is None:
                return
            jobs = {
                self.timeline: ("timeline", plot_timeline),
                self.intensity: ("intensity", plot_intensity),
                self.barcode: ("barcode", plot_barcode),
                self.temp: ("temp", plot_temperature),
            }
            if current in jobs and jobs[current][0] in self.dirty:
                key, fn = jobs[current]
                fn(current.fig, self.d)
                current.redraw()
                self.dirty.discard(key)
            elif current is self.t_tune and "tune" in self.dirty:
                self.draw_tune()
                self.dirty.discard("tune")

    App().mainloop()


def main():
    ap = argparse.ArgumentParser(description="View rain monitor CSV logs.")
    ap.add_argument("files", nargs="*", help="log files to open")
    ap.add_argument(
        "--png", metavar="DIR", help="do not open a window: write every plot to DIR"
    )
    ap.add_argument(
        "--diary", metavar="FILE", help="open this diary (RAINLOG.TXT) as well"
    )
    ap.add_argument(
        "--sampler",
        metavar="FILE",
        help="open this sampler log (SAMPnnnn.CSV). Normally found by itself next to the RAINnnnn.CSV",
    )
    ap.add_argument(
        "--utc-offset",
        type=float,
        default=None,
        help="hours to add to the UTC log times (default: this computer's offset)",
    )
    a = ap.parse_args()
    offset = (
        a.utc_offset if a.utc_offset is not None else time.localtime().tm_gmtoff / 3600
    )
    if a.png:
        if not a.files:
            ap.error("--png needs at least one log file")
        samp = load_sampler(a.sampler, offset) if a.sampler else None
        for f in a.files:
            sp = sampler_path_for(f)
            export_png(
                load_log(f, offset),
                a.png,
                samp
                if samp is not None
                else (load_sampler(sp, offset) if sp else None),
            )
    else:
        run_gui(a.files, offset, a.diary, a.sampler)


if __name__ == "__main__":
    main()
