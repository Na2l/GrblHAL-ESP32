#!/usr/bin/env python3
"""Decide whether the lawn sprinkler should run tonight (stdlib only).

Pipeline: fetch -> parse -> decide -> report.  Every stage is pure except the
two side-effect boundaries (HTTP, state file), so a saved fixture can drive the
whole decision in tests.

WHY one call: Open-Meteo's forecast endpoint accepts ``past_days``, so a single
response carries both the historical half (water balance, recent rain) and the
forward half (rain forecast).  The archive endpoint has a multi-day publication
lag, which would feed tonight's decision last week's weather.

WHY the fixed R1..R7 order: trust the data first (R1), never water twice (R2),
do not water if the sky already did (R3/R4), do not spray into wind (R5), and
only then ask whether the lawn is actually dry (R6/R7).  First match wins and
reports the numbers it used, so the operator sees which fact drove the call.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass, replace
from datetime import date, datetime, timedelta
from typing import Any

# --- constants --------------------------------------------------------------
API_URL = "https://api.open-meteo.com/v1/forecast"
DAILY_FIELDS = ("et0_fao_evapotranspiration", "precipitation_sum",
                "precipitation_probability_max", "wind_speed_10m_max",
                "temperature_2m_max", "temperature_2m_min")
DEFAULT_STATE = "/tmp/sprinkler.state.json"
DEFAULT_PAST_DAYS = 7
TONIGHT_HOURS = 12  # horizon for the hourly sanity check
EXIT_OK, EXIT_USAGE, EXIT_NO_DATA = 0, 1, 2
SOURCE_NAME = "open-meteo"
USAGE_LINE = "sprinkler.py --lat LAT --lon LON [--offline FILE] [--json] [options]"


class ForecastError(Exception):
    """No usable weather payload could be obtained or parsed."""


class UsageError(Exception):
    """Bad command-line input; maps to exit 1 and never a traceback."""


@dataclass(frozen=True)
class Config:
    """Options besides the weather.  ``cooldown`` is 12 h: a run is a night's
    worth of water, so a second decision within half a day is a duplicate."""

    lat: float
    lon: float
    past_days: int = DEFAULT_PAST_DAYS
    max_age: float = 6.0
    cooldown: float = 12.0
    state_path: str = DEFAULT_STATE
    rain_window: int = 2
    rain_threshold: float = 5.0
    forecast_window: int = 2
    rain_prob: float = 60.0
    max_wind: float = 20.0
    min_deficit: float = 5.0
    kc: float = 0.8
    runoff: float = 0.8
    precip_rate: float = 12.0
    max_minutes: int = 45


@dataclass(frozen=True)
class Weather:
    """Normalised payload.  Daily series align with ``dates``; nulls stay
    ``None`` so a missing number can never be read as 0.  ``today_index`` comes
    from the capture time, not the wall clock, keeping saved fixtures coherent."""

    fetched_at: datetime
    dates: tuple[date, ...]
    et0: tuple[float | None, ...]
    precip: tuple[float | None, ...]
    prob: tuple[float | None, ...]
    wind: tuple[float | None, ...]
    hourly: tuple[tuple[datetime, float | None], ...]
    today_index: int


@dataclass(frozen=True)
class Metrics:
    """Numbers the rules read; ``stale`` gates R1, ``stale_reason`` explains it."""

    et0_mm: float = 0.0
    rain_mm: float = 0.0
    balance_mm: float = 0.0
    forecast_rain_mm: float = 0.0
    forecast_prob: float = 0.0
    wind_kmh: float = 0.0
    tonight_rain_mm: float = 0.0
    minutes: int = 0
    age_hours: float = 0.0
    stale: bool = False
    stale_reason: str = ""


@dataclass(frozen=True)
class Decision:
    """ON/OFF plus the rule and numbers that justified it."""

    decision: str
    rule: str
    reason: str
    metrics: Metrics
    fetched_at: datetime
    stale: bool


# --- fetch ------------------------------------------------------------------
def build_url(cfg: Config) -> str:
    """The single forecast URL; ``past_days`` supplies the history half."""
    params = {
        "latitude": f"{cfg.lat:.4f}",
        "longitude": f"{cfg.lon:.4f}",
        "daily": ",".join(DAILY_FIELDS),
        "hourly": "precipitation",
        "timezone": "auto",
        "past_days": str(cfg.past_days),
    }
    return f"{API_URL}?{urllib.parse.urlencode(params)}"


def fetch_open_meteo(url: str, timeout: float = 10.0) -> dict[str, Any]:
    """GET the forecast JSON.  TODO(backfill): a ``--since`` hook could refetch
    old dates from the archive endpoint for gap filling; deliberately absent
    from this path, which must stay one fresh call."""
    try:
        with urllib.request.urlopen(url, timeout=timeout) as response:
            payload = json.loads(response.read().decode("utf-8"))
    except (urllib.error.URLError, OSError, ValueError) as exc:
        raise ForecastError(f"cannot fetch {API_URL}: {exc}") from exc
    if not isinstance(payload, dict):
        raise ForecastError("weather response is not a JSON object")
    return payload


def load_offline(path: str) -> tuple[dict[str, Any], datetime]:
    """Read a saved response; age it by mtime, or by a top-level ``_captured_at``.

    WHY mtime: a file's mtime is when it was captured, which keeps the staleness
    check honest for replays.
    """
    try:
        with open(path, "r", encoding="utf-8") as handle:
            payload = json.load(handle)
        mtime = datetime.fromtimestamp(os.path.getmtime(path))
    except (OSError, ValueError) as exc:
        raise ForecastError(f"cannot read offline data {path}: {exc}") from exc
    if not isinstance(payload, dict):
        raise ForecastError("offline data is not a JSON object")
    return payload, _parse_timestamp(payload.get("_captured_at")) or mtime


def _parse_timestamp(value: Any) -> datetime | None:
    """Parse ISO-8601 into a naive local datetime (None when unusable)."""
    if not isinstance(value, str):
        return None
    try:
        parsed = datetime.fromisoformat(value.strip().replace("Z", "+00:00"))
    except ValueError:
        return None
    return parsed.astimezone().replace(tzinfo=None) if parsed.tzinfo else parsed


# --- parse ------------------------------------------------------------------
def _as_float(value: Any) -> float | None:
    """Coerce a JSON number; nulls and garbage stay None, never 0."""
    if value is None or isinstance(value, bool):
        return None
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def _series(block: dict[str, Any], key: str, size: int) -> tuple[float | None, ...]:
    """Pad or truncate one daily series to ``size``, preserving nulls."""
    raw = block.get(key)
    values = [_as_float(item) for item in raw[:size]] if isinstance(raw, list) else []
    return tuple(values + [None] * (size - len(values)))


def parse_weather(payload: dict[str, Any], fetched_at: datetime) -> Weather:
    """Normalise a payload, or raise ForecastError on structural breakage.

    Null numbers are kept as None (so R1 can call the data incomplete) rather
    than raising: a trace of missing values is still worth reporting.
    """
    daily = payload.get("daily")
    if not isinstance(daily, dict):
        raise ForecastError("response has no 'daily' block")
    times = daily.get("time")
    if not isinstance(times, list) or not times:
        raise ForecastError("response has no daily 'time' array")
    dates: list[date] = []
    for stamp in times:
        try:
            dates.append(date.fromisoformat(str(stamp)))
        except ValueError as exc:
            raise ForecastError(f"bad daily timestamp {stamp!r}") from exc

    hourly = payload.get("hourly")
    if not isinstance(hourly, dict):
        raise ForecastError("response has no 'hourly' block")
    hours, precip_hourly = hourly.get("time"), hourly.get("precipitation")
    if not isinstance(hours, list) or not hours:
        raise ForecastError("response has no hourly 'time' array")
    if not isinstance(precip_hourly, list):
        raise ForecastError("response has no hourly 'precipitation' array")
    entries = []
    for index, stamp in enumerate(hours):
        parsed = _parse_timestamp(stamp)
        if parsed is not None:  # an unusable hour simply cannot cover a window
            value = _as_float(precip_hourly[index]) if index < len(precip_hourly) else None
            entries.append((parsed, value))

    today = fetched_at.date()
    if today not in dates:
        raise ForecastError(
            f"forecast does not cover {today} (daily range {dates[0]}..{dates[-1]})")
    return Weather(
        fetched_at=fetched_at,
        dates=tuple(dates),
        et0=_series(daily, "et0_fao_evapotranspiration", len(dates)),
        precip=_series(daily, "precipitation_sum", len(dates)),
        prob=_series(daily, "precipitation_probability_max", len(dates)),
        wind=_series(daily, "wind_speed_10m_max", len(dates)),
        hourly=tuple(entries),
        today_index=dates.index(today),
    )


# --- maths ------------------------------------------------------------------
def effective_rain_mm(precipitation_mm: float, runoff: float) -> float:
    """Rain that reaches the root zone: part of a shower runs off or stays on
    the leaves, so crediting every millimetre would systematically under-water."""
    return precipitation_mm * runoff


def water_balance_mm(et0_mm: float, rain_mm: float, kc: float, runoff: float) -> float:
    """Cumulative deficit = crop-adjusted ET0 - effective rain.

    WHY Kc: ET0 is defined for a well-watered grass reference; a domestic lawn
    (Kc ~0.8) transpires less, so scaling avoids over-watering.  Rain is scaled
    per day, but the factor is linear, so summing first is equivalent.
    """
    return kc * et0_mm - effective_rain_mm(rain_mm, runoff)


def recommended_minutes(deficit_mm: float, precip_rate_mm_h: float, cap: int) -> int:
    """Minutes of run time that replace ``deficit_mm`` at the emitter's rate."""
    return max(0, min(int(round(max(0.0, deficit_mm) / precip_rate_mm_h * 60.0)), cap))


def _collect(series: tuple[float | None, ...], indices: list[int], name: str,
             dates: tuple[date, ...], missing: list[str], anchor: int) -> list[float]:
    """Gather a window of values, recording each gap as ``missing``.

    ``anchor`` is today's index so a gap beyond the payload reads "day +2"
    instead of an ambiguous array position.
    """
    values: list[float] = []
    for index in indices:
        value = series[index] if 0 <= index < len(series) else None
        if value is None:
            label = (dates[index].isoformat() if 0 <= index < len(dates)
                     else f"day +{index - anchor}")
            missing.append(f"{name} ({label})")
        else:
            values.append(value)
    return values


def _tonight_precip(weather: Weather) -> tuple[float, str]:
    """Hourly rain for the next TONIGHT_HOURS, or a description of the gap.

    The hourly series is the only sub-daily signal we have; it does not override
    a daily rule, but a null inside that window still makes the payload
    incomplete and must not be reported as trustworthy.
    """
    start = weather.fetched_at
    end = start + timedelta(hours=TONIGHT_HOURS)
    window = [(stamp, value) for stamp, value in weather.hourly if start <= stamp <= end]
    if not window:
        return 0.0, "hourly precipitation (next 12 h)"
    nulls = [stamp for stamp, value in window if value is None]
    if nulls:
        return 0.0, f"hourly precipitation at {nulls[0]:%Y-%m-%dT%H:%M}"
    return sum(value for _, value in window if value is not None), ""


def compute_metrics(weather: Weather, cfg: Config, now: datetime) -> Metrics:
    """Reduce the weather to the numbers the rules need.

    Windows: the balance and ET0 cover every past day in the lookback (today
    included -- its sums are partial but real); recent rain is the last
    ``rain_window`` of those days; the forecast window starts tomorrow so
    today's partial rain is never counted twice; wind is the max over tonight
    and tomorrow, exactly the interval the sprinkler would spray.
    """
    age_hours = (now - weather.fetched_at).total_seconds() / 3600.0
    today_index, dates = weather.today_index, weather.dates
    past = list(range(0, today_index + 1))
    forecast = list(range(today_index + 1, today_index + 1 + cfg.forecast_window))
    missing: list[str] = []

    et0 = _collect(weather.et0, past, "et0_fao_evapotranspiration", dates, missing, today_index)
    rain = _collect(weather.precip, past, "precipitation_sum", dates, missing, today_index)
    recent = _collect(weather.precip, past[-cfg.rain_window:], "precipitation_sum",
                      dates, missing, today_index)
    fc_rain = _collect(weather.precip, forecast, "precipitation_sum", dates, missing, today_index)
    fc_prob = _collect(weather.prob, forecast, "precipitation_probability_max",
                       dates, missing, today_index)
    wind = _collect(weather.wind, [i for i in (today_index, today_index + 1) if i < len(dates)],
                    "wind_speed_10m_max", dates, missing, today_index)
    tonight, tonight_gap = _tonight_precip(weather)
    if tonight_gap:
        missing.append(tonight_gap)

    if age_hours > cfg.max_age:
        return Metrics(age_hours=round(age_hours, 2), stale=True,
                       stale_reason=f"data is {age_hours:.1f} h old (max {cfg.max_age:g} h)")
    if age_hours < -1.0:
        return Metrics(age_hours=round(age_hours, 2), stale=True,
                       stale_reason=f"data timestamp is {abs(age_hours):.1f} h in the future")
    if missing:
        shown = "; ".join(missing[:3]) + (f" (+{len(missing) - 3} more)" if len(missing) > 3 else "")
        return Metrics(age_hours=round(age_hours, 2), stale=True,
                       stale_reason=f"incomplete forecast: {shown}")

    balance = water_balance_mm(sum(et0), sum(rain), cfg.kc, cfg.runoff)
    return Metrics(
        et0_mm=round(sum(et0), 2),
        rain_mm=round(effective_rain_mm(sum(recent), cfg.runoff), 2),
        balance_mm=round(balance, 2),
        forecast_rain_mm=round(sum(fc_rain), 2),
        forecast_prob=round(max(fc_prob), 1),
        wind_kmh=round(max(wind), 1),
        tonight_rain_mm=round(tonight, 2),
        minutes=recommended_minutes(balance, cfg.precip_rate, cfg.max_minutes),
        age_hours=round(age_hours, 2),
    )


# --- decide -----------------------------------------------------------------
def _make(verdict: str, rule: str, reason: str, metrics: Metrics,
          fetched_at: datetime) -> Decision:
    """Assemble a decision.  OFF reports 0 minutes on purpose: the operator must
    not run the sprinkler against the rule, and ``balance_mm`` still shows need."""
    if verdict == "off":
        metrics = replace(metrics, minutes=0)
    return Decision(verdict, rule, reason, metrics, fetched_at, metrics.stale)


def decide(weather: Weather, cfg: Config, last_run: datetime | None, now: datetime) -> Decision:
    """Run the fixed chain; first match wins and reports its own numbers."""
    m = compute_metrics(weather, cfg, now)
    when = weather.fetched_at

    # R1: nothing else may fire on untrusted data, so staleness is checked first.
    if m.stale:
        return _make("off", "R1", f"no fresh forecast: {m.stale_reason}", m, when)

    # R2: an ON always lands in the state file, so this is what stops a second
    # watering on the same night (cron overlap, manual run, repeated CLI calls).
    if last_run is not None:
        since = (now - last_run).total_seconds() / 3600.0
        if 0.0 <= since < cfg.cooldown:
            return _make("off", "R2",
                         f"already watered {since:.1f} h ago (cooldown {cfg.cooldown:g} h)",
                         m, when)

    # R3: rain that already fell beats a dry-looking balance, because that
    # balance was measured before the shower.
    if m.rain_mm >= cfg.rain_threshold:
        return _make("off", "R3",
                     f"effective rain {m.rain_mm:.2f} mm in the last {cfg.rain_window} d "
                     f">= {cfg.rain_threshold:g} mm", m, when)

    # R4: needs both probability and amount -- a likely trace is no reason to
    # skip watering, and neither is 20 mm at 20%.
    if m.forecast_prob >= cfg.rain_prob and m.forecast_rain_mm >= cfg.rain_threshold:
        return _make("off", "R4",
                     f"rain forecast {m.forecast_rain_mm:.2f} mm @ {m.forecast_prob:.0f}% "
                     f"in the next {cfg.forecast_window} d", m, when)

    # R5: spraying above the wind limit throws water onto paths and walls.
    if m.wind_kmh > cfg.max_wind:
        return _make("off", "R5",
                     f"wind {m.wind_kmh:.1f} km/h tonight/tomorrow > {cfg.max_wind:g} km/h "
                     f"(spray drift)", m, when)

    # R6 folds equality in (not just "<") so no value can fall through the
    # chain; a balance sitting exactly on the threshold is not worth a run.
    if m.balance_mm <= cfg.min_deficit:
        return _make("off", "R6",
                     f"water balance {m.balance_mm:.2f} mm <= {cfg.min_deficit:g} mm "
                     f"(lawn does not need water)", m, when)

    # R7: the only ON.  Minutes are what the operator acts on.
    return _make("on", "R7",
                 f"deficit {m.balance_mm:.2f} mm > {cfg.min_deficit:g} mm, "
                 f"water {m.minutes} min", m, when)


# --- state ------------------------------------------------------------------
def read_state(path: str) -> datetime | None:
    """Last run time, or None when absent/unreadable.

    A corrupt state file fails open (no cooldown): broken JSON must not block
    watering forever, and R1/R3/R4 still guard the decision.
    """
    try:
        with open(path, "r", encoding="utf-8") as handle:
            payload = json.load(handle)
    except FileNotFoundError:
        return None
    except (OSError, ValueError):
        print(f"sprinkler.py: warning: ignoring unreadable state {path}", file=sys.stderr)
        return None
    return _parse_timestamp(payload.get("last_run")) if isinstance(payload, dict) else None


def write_state(path: str, when: datetime) -> None:
    """Record a run so R2 enforces the cooldown next time."""
    try:
        with open(path, "w", encoding="utf-8") as handle:
            json.dump({"last_run": when.isoformat(timespec="seconds"), "decision": "on"}, handle)
    except OSError as exc:
        print(f"sprinkler.py: warning: cannot write state {path}: {exc}", file=sys.stderr)


def clear_state(path: str) -> bool:
    """Delete the state file; True when something was removed."""
    if os.path.exists(path):
        os.remove(path)
        return True
    return False


# --- report -----------------------------------------------------------------
def as_json(decision: Decision) -> dict[str, Any]:
    """The documented machine-readable shape (exactly these keys)."""
    m = decision.metrics
    return {
        "decision": decision.decision,
        "rule": decision.rule,
        "reason": decision.reason,
        "balance_mm": round(m.balance_mm, 2),
        "et0_mm": round(m.et0_mm, 2),
        "rain_mm": round(m.rain_mm, 2),
        "forecast_rain_mm": round(m.forecast_rain_mm, 2),
        "wind_kmh": round(m.wind_kmh, 1),
        "minutes": int(m.minutes),
        "source": SOURCE_NAME,
        "fetched_at": decision.fetched_at.isoformat(timespec="minutes"),
        "stale": decision.stale,
    }


def report(decision: Decision, cfg: Config) -> str:
    """Compact human report: verdict, rule, reason, then the numbers used."""
    m = decision.metrics
    return "\n".join([
        f"decision  {decision.decision.upper()}  (rule {decision.rule})",
        f"reason    {decision.reason}",
        f"balance   {m.balance_mm:.2f} mm   ET0 {m.et0_mm:.2f} mm, "
        f"effective rain {m.rain_mm:.2f} mm",
        f"forecast  {m.forecast_rain_mm:.2f} mm @ {m.forecast_prob:.0f}% "
        f"over next {cfg.forecast_window} d, tonight {m.tonight_rain_mm:.2f} mm",
        f"wind      {m.wind_kmh:.1f} km/h (max tonight/tomorrow)",
        f"minutes   {m.minutes}",
        f"data      {decision.fetched_at:%Y-%m-%d %H:%M} "
        f"({m.age_hours:.1f} h, {'STALE' if decision.stale else 'fresh'})",
    ])


# --- CLI --------------------------------------------------------------------
class _Parser(argparse.ArgumentParser):
    """argparse that turns usage errors into exit code 1, never a traceback."""

    def error(self, message: str) -> None:  # type: ignore[override]
        raise UsageError(message)


def build_parser() -> argparse.ArgumentParser:
    p = _Parser(prog="sprinkler.py",
                description="Decide whether the lawn sprinkler should run tonight.",
                epilog="example: python3 sprinkler.py --lat 52.37 --lon 4.90")
    p.add_argument("--lat", type=float, help="latitude (-90..90)")
    p.add_argument("--lon", type=float, help="longitude (-180..180)")
    p.add_argument("--json", dest="as_json", action="store_true", help="one JSON object")
    p.add_argument("--offline", metavar="FILE", help="saved Open-Meteo response")
    p.add_argument("--dry-run", action="store_true", help="do not record the run")
    p.add_argument("--force-state", action="store_true", help="record a run now and exit")
    p.add_argument("--clear-state", action="store_true", help="forget the last run and exit")
    # numeric options: (flag, type, default, help) -- the table is the docs.
    for flag, kind, default, text in (
        ("--past-days", int, DEFAULT_PAST_DAYS, "lookback days (7)"),
        ("--max-age", float, 6.0, "max data age hours (6)"),
        ("--cooldown", float, 12.0, "no re-run within hours (12)"),
        ("--rain-window", int, 2, "recent rain window days (2)"),
        ("--rain-threshold", float, 5.0, "rain threshold mm (5)"),
        ("--forecast-window", int, 2, "forecast window days (2)"),
        ("--rain-prob", float, 60.0, "rain probability percent (60)"),
        ("--max-wind", float, 20.0, "wind limit km/h (20)"),
        ("--min-deficit", float, 5.0, "deficit threshold mm (5)"),
        ("--kc", float, 0.8, "crop coefficient (0.8)"),
        ("--runoff", float, 0.8, "effective-rain factor (0.8)"),
        ("--precip-rate", float, 12.0, "sprinkler output mm/h (12)"),
        ("--max-minutes", int, 45, "run-time cap in minutes (45)"),
        ("--timeout", float, 10.0, "HTTP timeout seconds (10)"),
    ):
        p.add_argument(flag, type=kind, default=default, help=text)
    p.add_argument("--state", default=DEFAULT_STATE, help=f"state file ({DEFAULT_STATE})")
    return p


_CFG_KEYS = ("lat", "lon", "past_days", "max_age", "cooldown", "rain_window",
             "rain_threshold", "forecast_window", "rain_prob", "max_wind",
             "min_deficit", "kc", "runoff", "precip_rate", "max_minutes")


def config_from_args(args: argparse.Namespace) -> Config:
    """Validate every CLI number and build a Config; raises UsageError."""
    if args.lat is None or args.lon is None:
        raise UsageError("--lat and --lon are required")
    checks = (
        (-90.0 <= args.lat <= 90.0, f"--lat out of range: {args.lat}"),
        (-180.0 <= args.lon <= 180.0, f"--lon out of range: {args.lon}"),
        (1 <= args.past_days <= 92, "--past-days must be 1..92"),
        (args.max_age >= 0, "--max-age must be >= 0"),
        (args.cooldown >= 0, "--cooldown must be >= 0"),
        (args.rain_window >= 1, "--rain-window must be >= 1"),
        (args.rain_threshold >= 0, "--rain-threshold must be >= 0"),
        (args.forecast_window >= 1, "--forecast-window must be >= 1"),
        (0 <= args.rain_prob <= 100, "--rain-prob must be 0..100"),
        (args.max_wind >= 0, "--max-wind must be >= 0"),
        (args.min_deficit >= 0, "--min-deficit must be >= 0"),
        (args.kc > 0, "--kc must be > 0"),
        (0 < args.runoff <= 1, "--runoff must be in (0, 1]"),
        (args.precip_rate > 0, "--precip-rate must be > 0"),
        (args.max_minutes >= 0, "--max-minutes must be >= 0"),
        (args.timeout > 0, "--timeout must be > 0"),
    )
    for ok, message in checks:
        if not ok:
            raise UsageError(message)
    return Config(state_path=args.state, **{key: getattr(args, key) for key in _CFG_KEYS})


def main(argv: list[str] | None = None) -> int:
    """Wire the stages together; returns the process exit code."""
    try:
        args = build_parser().parse_args(argv)
        if args.clear_state:
            print(f"state cleared ({args.state})" if clear_state(args.state)
                  else f"no state at {args.state}")
            return EXIT_OK
        if args.force_state:
            now = datetime.now()
            write_state(args.state, now)
            print(f"recorded run at {now:%Y-%m-%d %H:%M} in {args.state}")
            return EXIT_OK
        cfg = config_from_args(args)
    except UsageError as exc:
        print(f"usage: {USAGE_LINE}", file=sys.stderr)
        print(f"sprinkler.py: error: {exc}", file=sys.stderr)
        return EXIT_USAGE

    now = datetime.now()
    try:
        if args.offline:
            payload, fetched_at = load_offline(args.offline)
        else:
            payload, fetched_at = fetch_open_meteo(build_url(cfg), args.timeout), now
        weather = parse_weather(payload, fetched_at)
    except ForecastError as exc:
        print(f"sprinkler.py: error: {exc}", file=sys.stderr)
        return EXIT_NO_DATA

    decision = decide(weather, cfg, read_state(cfg.state_path), now)
    if decision.decision == "on" and not args.dry_run:
        write_state(cfg.state_path, now)
    print(json.dumps(as_json(decision)) if args.as_json else report(decision, cfg))
    return EXIT_NO_DATA if decision.stale else EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
