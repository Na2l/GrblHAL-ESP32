"""Tests for sprinkler.py.

No network: every case either builds an Open-Meteo payload in memory or writes
one to a temporary file and runs the CLI with ``--offline``.

Run with:
    python3 -m unittest discover -s /workspace/sprinkler -p 'test_*.py'
"""

from __future__ import annotations

import io
import json
import os
import shutil
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime, timedelta
from unittest import mock

import sprinkler
from sprinkler import Config, Decision, ForecastError, Weather

NOW = datetime(2026, 6, 15, 20, 0, 0)  # 8 pm: the moment the night is decided
HERE = os.path.dirname(os.path.abspath(__file__))
SAMPLE = os.path.join(HERE, "sample.json")


# --- fixture builders -------------------------------------------------------
def build_payload(
    *,
    past_days: int = 7,
    forecast_days: int = 2,
    et0: float = 4.0,
    precip: float = 0.0,
    prob: float = 0.0,
    wind: float = 10.0,
    et0_at: dict[int, float | None] | None = None,
    precip_at: dict[int, float | None] | None = None,
    prob_at: dict[int, float | None] | None = None,
    wind_at: dict[int, float | None] | None = None,
    anchor: datetime = NOW,
    hourly: list[float] | None = None,
) -> dict:
    """Build a minimal but realistic Open-Meteo response.

    Indices are 0-based over the daily arrays: 0..past_days-1 are the past,
    ``past_days`` is today, and the rest are forecast days.
    """
    first = anchor.date() - timedelta(days=past_days)
    days = [first + timedelta(days=i) for i in range(past_days + 1 + forecast_days)]
    size = len(days)

    def series(default: float, overrides: dict[int, float | None] | None) -> list:
        values: list = [default] * size
        for index, value in (overrides or {}).items():
            values[index] = value
        return values

    hours = [
        datetime(d.year, d.month, d.day, h).strftime("%Y-%m-%dT%H:%M")
        for d in days
        for h in range(24)
    ]
    return {
        "latitude": 1.0,
        "longitude": 1.0,
        "timezone": "Europe/Amsterdam",
        "daily_units": {"time": "iso8601"},
        "daily": {
            "time": [d.isoformat() for d in days],
            "et0_fao_evapotranspiration": series(et0, et0_at),
            "precipitation_sum": series(precip, precip_at),
            "precipitation_probability_max": series(prob, prob_at),
            "wind_speed_10m_max": series(wind, wind_at),
            "temperature_2m_max": [20.0] * size,
            "temperature_2m_min": [11.0] * size,
        },
        "hourly_units": {"time": "iso8601", "precipitation": "mm"},
        "hourly": {
            "time": hours,
            "precipitation": hourly if hourly is not None else [0.0] * len(hours),
        },
    }


def live_payload(**overrides) -> dict:
    """Same fixture anchored to the real clock, for CLI runs (mtime == now)."""
    return build_payload(anchor=datetime.now(), **overrides)


def as_weather(payload: dict, fetched_at: datetime = NOW) -> Weather:
    return sprinkler.parse_weather(payload, fetched_at)


def make_cfg(**overrides) -> Config:
    base = dict(lat=1.0, lon=1.0, state_path=os.path.join(tempfile.gettempdir(), "unused.json"))
    base.update(overrides)
    return Config(**base)


def decide(
    payload: dict | None = None,
    last_run: datetime | None = None,
    fetched_at: datetime = NOW,
    now: datetime = NOW,
    **cfg_overrides,
) -> Decision:
    weather = as_weather(payload if payload is not None else build_payload(), fetched_at)
    return sprinkler.decide(weather, make_cfg(**cfg_overrides), last_run, now)


def run_cli(argv: list[str]) -> tuple[int, str, str]:
    """Invoke main() capturing stdout/stderr; returns (code, out, err)."""
    out, err = io.StringIO(), io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        code = sprinkler.main(argv)
    return code, out.getvalue(), err.getvalue()


class TempDirCase(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = self._tmp.name
        self.addCleanup(self._tmp.cleanup)

    def write_payload(self, payload: dict, name: str = "data.json") -> str:
        path = os.path.join(self.tmp, name)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(payload, handle)
        return path


# --- maths ------------------------------------------------------------------
class MathTests(unittest.TestCase):
    def test_effective_rain_applies_runoff_factor(self) -> None:
        self.assertAlmostEqual(sprinkler.effective_rain_mm(10.0, 0.8), 8.0)
        self.assertAlmostEqual(sprinkler.effective_rain_mm(0.0, 0.8), 0.0)

    def test_water_balance_uses_kc_and_effective_rain(self) -> None:
        # 0.8 * 10 mm ET0 - 0.8 * 5 mm rain = 8 - 4
        self.assertAlmostEqual(sprinkler.water_balance_mm(10.0, 5.0, 0.8, 0.8), 4.0)
        # Kc 1.0, dry: the balance is exactly ET0
        self.assertAlmostEqual(sprinkler.water_balance_mm(10.0, 0.0, 1.0, 0.8), 10.0)

    def test_balance_is_linear_in_rain_and_et0(self) -> None:
        a = sprinkler.water_balance_mm(7.0, 2.0, 0.8, 0.8)
        b = sprinkler.water_balance_mm(3.5, 1.0, 0.8, 0.8)
        self.assertAlmostEqual(a / 2, b)

    def test_minutes_from_deficit(self) -> None:
        # 6 mm at 12 mm/h = 30 min
        self.assertEqual(sprinkler.recommended_minutes(6.0, 12.0, 45), 30)
        self.assertEqual(sprinkler.recommended_minutes(2.0, 12.0, 45), 10)

    def test_minutes_capped_and_never_negative(self) -> None:
        self.assertEqual(sprinkler.recommended_minutes(100.0, 12.0, 45), 45)
        self.assertEqual(sprinkler.recommended_minutes(30.0, 12.0, 10), 10)
        self.assertEqual(sprinkler.recommended_minutes(-4.0, 12.0, 45), 0)
        self.assertEqual(sprinkler.recommended_minutes(6.0, 12.0, 0), 0)

    def test_metrics_uses_lookback_for_et0_but_window_for_recent_rain(self) -> None:
        # 0.2 mm seven days ago is outside the 2-day rain window
        payload = build_payload(precip_at={0: 0.2})
        decision = decide(payload)
        self.assertEqual(decision.rule, "R7")
        self.assertAlmostEqual(decision.metrics.et0_mm, 32.0)
        self.assertAlmostEqual(decision.metrics.rain_mm, 0.0)
        # the 0.2 mm still counts in the balance (0.16 effective), just not in R3
        self.assertAlmostEqual(decision.metrics.balance_mm, 25.6 - 0.16)


# --- parsing ----------------------------------------------------------------
class ParseTests(unittest.TestCase):
    def test_build_url_is_one_forecast_call_with_past_days(self) -> None:
        url = sprinkler.build_url(make_cfg(lat=52.37, lon=4.9))
        self.assertTrue(url.startswith("https://api.open-meteo.com/v1/forecast?"))
        self.assertIn("latitude=52.3700", url)
        self.assertIn("longitude=4.9000", url)
        self.assertIn("past_days=7", url)
        self.assertIn("timezone=auto", url)
        self.assertIn("hourly=precipitation", url)
        for field in sprinkler.DAILY_FIELDS:
            self.assertIn(field, url)

    def test_parse_keeps_nulls_instead_of_zero(self) -> None:
        weather = as_weather(build_payload(et0_at={3: None}))
        self.assertIsNone(weather.et0[3])
        self.assertEqual(weather.et0[2], 4.0)
        self.assertEqual(weather.today_index, 7)

    def test_parse_rejects_structural_breakage(self) -> None:
        for payload in (
            {"hourly": {"time": ["2026-06-15T00:00"], "precipitation": [0.0]}},
            {"daily": {"time": []}, "hourly": {"time": ["x"], "precipitation": []}},
            {
                "daily": {"time": ["not-a-date"]},
                "hourly": {"time": ["2026-06-15T00:00"], "precipitation": [0.0]},
            },
            {"daily": {"time": ["2026-06-15"]}, "hourly": {}},
            {"daily": {"time": ["2026-06-15"]}, "hourly": {"time": ["2026-06-15T00:00"]}},
        ):
            with self.subTest(payload=payload), self.assertRaises(ForecastError):
                as_weather(payload)

    def test_parse_requires_payload_to_cover_today(self) -> None:
        stale_payload = build_payload(anchor=NOW - timedelta(days=20))
        with self.assertRaises(ForecastError) as caught:
            as_weather(stale_payload)
        self.assertIn("does not cover", str(caught.exception))

    def test_fetch_uses_single_http_call(self) -> None:
        body = json.dumps(build_payload()).encode("utf-8")

        class FakeResponse:
            def read(self) -> bytes:
                return body

            def __enter__(self) -> "FakeResponse":
                return self

            def __exit__(self, *exc) -> bool:
                return False

        calls: list[str] = []

        def fake_urlopen(url: str, timeout: float | None = None) -> FakeResponse:
            calls.append(url)
            return FakeResponse()

        with mock.patch("sprinkler.urllib.request.urlopen", fake_urlopen):
            payload = sprinkler.fetch_open_meteo(sprinkler.build_url(make_cfg()), 5.0)
        self.assertEqual(len(calls), 1)
        self.assertEqual(payload["daily"]["time"][0], "2026-06-08")

    def test_fetch_wraps_network_errors(self) -> None:
        with mock.patch("sprinkler.urllib.request.urlopen", side_effect=OSError("boom")):
            with self.assertRaises(ForecastError):
                sprinkler.fetch_open_meteo("https://example.invalid", 1.0)

    def test_offline_uses_file_mtime_as_capture_time(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "saved.json")
            with open(path, "w", encoding="utf-8") as handle:
                json.dump(build_payload(), handle)
            payload, fetched_at = sprinkler.load_offline(path)
            self.assertIsInstance(payload, dict)
            self.assertLess(abs((fetched_at - datetime.now()).total_seconds()), 120)

    def test_offline_honours_explicit_capture_time(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            body = build_payload()
            body["_captured_at"] = "2026-06-15T20:00:00"
            path = os.path.join(tmp, "saved.json")
            with open(path, "w", encoding="utf-8") as handle:
                json.dump(body, handle)
            _, fetched_at = sprinkler.load_offline(path)
            self.assertEqual(fetched_at, NOW)

    def test_offline_missing_or_broken_file_raises(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ForecastError):
                sprinkler.load_offline(os.path.join(tmp, "absent.json"))
            broken = os.path.join(tmp, "broken.json")
            with open(broken, "w", encoding="utf-8") as handle:
                handle.write("{not json")
            with self.assertRaises(ForecastError):
                sprinkler.load_offline(broken)


# --- rules ------------------------------------------------------------------
class RuleTests(unittest.TestCase):
    """Each rule must fire on its own condition, in the documented order."""

    def test_r1_stale_age(self) -> None:
        decision = decide(fetched_at=NOW - timedelta(hours=7))
        self.assertEqual((decision.decision, decision.rule), ("off", "R1"))
        self.assertTrue(decision.stale)
        self.assertIn("7.0 h old", decision.reason)

    def test_r1_fresh_age_is_not_stale(self) -> None:
        decision = decide(fetched_at=NOW - timedelta(hours=5, minutes=30))
        self.assertFalse(decision.stale)
        self.assertEqual(decision.rule, "R7")

    def test_r1_missing_field_marks_data_stale_and_zero_is_not_used(self) -> None:
        decision = decide(build_payload(precip_at={2: None}))
        self.assertEqual(decision.rule, "R1")
        self.assertTrue(decision.stale)
        self.assertIn("precipitation_sum", decision.reason)
        self.assertEqual(decision.metrics.balance_mm, 0.0)
        self.assertEqual(decision.metrics.minutes, 0)

    def test_r1_missing_forecast_day_beyond_payload(self) -> None:
        decision = decide(build_payload(forecast_days=1), forecast_window=2)
        self.assertEqual(decision.rule, "R1")
        self.assertIn("day +2", decision.reason)

    def test_r1_future_timestamp_is_stale(self) -> None:
        decision = decide(fetched_at=NOW + timedelta(hours=3))
        self.assertEqual(decision.rule, "R1")
        self.assertIn("in the future", decision.reason)

    def test_r1_beats_every_other_rule(self) -> None:
        decision = decide(
            build_payload(precip_at={6: 30.0}, wind_at={8: 40.0}),
            last_run=NOW - timedelta(hours=1),
            fetched_at=NOW - timedelta(hours=30),
        )
        self.assertEqual(decision.rule, "R1")
        self.assertIn("30.0 h old", decision.reason)

    def test_r2_cooldown(self) -> None:
        decision = decide(last_run=NOW - timedelta(hours=3), cooldown=12)
        self.assertEqual((decision.decision, decision.rule), ("off", "R2"))
        self.assertIn("3.0 h ago", decision.reason)

    def test_r2_expired_cooldown_falls_through(self) -> None:
        decision = decide(last_run=NOW - timedelta(hours=13), cooldown=12)
        self.assertEqual(decision.rule, "R7")

    def test_r2_wins_over_rain_and_wind(self) -> None:
        decision = decide(
            build_payload(precip_at={6: 30.0}, wind_at={8: 40.0}),
            last_run=NOW - timedelta(minutes=30),
        )
        self.assertEqual(decision.rule, "R2")

    def test_r3_recent_rain_uses_effective_amount(self) -> None:
        # 8 mm raw * 0.8 = 6.4 mm effective >= 5 mm
        decision = decide(build_payload(precip_at={6: 8.0}))
        self.assertEqual((decision.decision, decision.rule), ("off", "R3"))
        self.assertAlmostEqual(decision.metrics.rain_mm, 6.4)

    def test_r3_threshold_is_not_reached_before_runoff(self) -> None:
        # 6 mm raw -> 4.8 mm effective, below the 5 mm threshold
        decision = decide(build_payload(precip_at={6: 6.0}))
        self.assertEqual(decision.rule, "R7")
        self.assertAlmostEqual(decision.metrics.balance_mm, 25.6 - 4.8)

    def test_r3_ignores_rain_outside_the_window(self) -> None:
        decision = decide(build_payload(precip_at={0: 20.0}), rain_window=2)
        self.assertEqual(decision.rule, "R7")

    def test_r3_beats_forecast_and_wind(self) -> None:
        decision = decide(
            build_payload(precip_at={6: 9.0}, prob_at={9: 95}, wind_at={8: 40.0})
        )
        self.assertEqual(decision.rule, "R3")

    def test_r4_forecast_rain_needs_probability_and_amount(self) -> None:
        decision = decide(build_payload(prob_at={9: 85}, precip_at={9: 12.0}))
        self.assertEqual((decision.decision, decision.rule), ("off", "R4"))
        self.assertAlmostEqual(decision.metrics.forecast_rain_mm, 12.0)
        self.assertAlmostEqual(decision.metrics.forecast_prob, 85.0)

    def test_r4_low_probability_does_not_fire(self) -> None:
        decision = decide(build_payload(prob_at={9: 30}, precip_at={9: 12.0}))
        self.assertEqual(decision.rule, "R7")

    def test_r4_low_amount_does_not_fire(self) -> None:
        decision = decide(build_payload(prob_at={9: 90}, precip_at={9: 1.0}))
        self.assertEqual(decision.rule, "R7")

    def test_r4_ignores_forecast_outside_window(self) -> None:
        decision = decide(
            build_payload(forecast_days=4, prob_at={11: 95}, precip_at={11: 20.0}),
            forecast_window=2,
        )
        self.assertEqual(decision.rule, "R7")

    def test_r4_beats_wind(self) -> None:
        decision = decide(
            build_payload(prob_at={9: 85}, precip_at={9: 12.0}, wind_at={8: 40.0})
        )
        self.assertEqual(decision.rule, "R4")

    def test_r5_wind_tonight_or_tomorrow(self) -> None:
        decision = decide(build_payload(wind_at={8: 26.0}))
        self.assertEqual((decision.decision, decision.rule), ("off", "R5"))
        self.assertIn("spray drift", decision.reason)
        self.assertAlmostEqual(decision.metrics.wind_kmh, 26.0)

    def test_r5_exactly_at_limit_is_allowed(self) -> None:
        decision = decide(build_payload(wind_at={7: 20.0, 8: 20.0}), max_wind=20)
        self.assertEqual(decision.rule, "R7")

    def test_r6_low_deficit(self) -> None:
        decision = decide(build_payload(et0=0.5))
        self.assertEqual((decision.decision, decision.rule), ("off", "R6"))
        self.assertAlmostEqual(decision.metrics.balance_mm, 3.2)

    def test_r6_exact_threshold_is_not_watered(self) -> None:
        # 0.625 mm ET0 per day * 8 days * Kc 1.0 = exactly 5.0 mm
        decision = decide(build_payload(et0=0.625), kc=1.0, min_deficit=5.0)
        self.assertEqual((decision.decision, decision.rule), ("off", "R6"))
        self.assertAlmostEqual(decision.metrics.balance_mm, 5.0)

    def test_r7_high_deficit_is_on_with_minutes(self) -> None:
        decision = decide()
        self.assertEqual((decision.decision, decision.rule), ("on", "R7"))
        self.assertAlmostEqual(decision.metrics.balance_mm, 25.6)
        # 25.6 mm / 12 mm/h * 60 = 128 min, capped at 45
        self.assertEqual(decision.metrics.minutes, 45)

    def test_r7_minutes_are_uncapped_when_cap_allows(self) -> None:
        decision = decide(max_minutes=200)
        self.assertEqual(decision.metrics.minutes, 128)

    def test_precedence_order_is_fixed(self) -> None:
        # Build a payload where R3, R4, R5 and R6 all want to fire; R3 must win.
        payload = build_payload(
            precip_at={6: 9.0}, prob_at={9: 90}, wind_at={8: 40.0}, et0=0.2
        )
        self.assertEqual(decide(payload).rule, "R3")
        # Drop the recent rain: R4 wins over wind and deficit.
        payload = build_payload(prob_at={9: 90}, precip_at={9: 12.0}, wind_at={8: 40.0})
        self.assertEqual(decide(payload).rule, "R4")
        # Drop the forecast rain: wind wins over the deficit.
        payload = build_payload(wind_at={8: 40.0}, et0=0.2)
        self.assertEqual(decide(payload).rule, "R5")

    def test_off_decisions_report_zero_minutes(self) -> None:
        decision = decide(build_payload(et0=0.5))
        self.assertEqual(decision.decision, "off")
        self.assertEqual(decision.metrics.minutes, 0)


# --- state ------------------------------------------------------------------
class StateTests(TempDirCase):
    def test_write_then_read(self) -> None:
        path = os.path.join(self.tmp, "state.json")
        sprinkler.write_state(path, NOW)
        self.assertEqual(sprinkler.read_state(path), NOW)

    def test_missing_state_is_none(self) -> None:
        self.assertIsNone(sprinkler.read_state(os.path.join(self.tmp, "nope.json")))

    def test_corrupt_state_is_ignored(self) -> None:
        path = os.path.join(self.tmp, "state.json")
        with open(path, "w", encoding="utf-8") as handle:
            handle.write("garbage")
        err = io.StringIO()
        with redirect_stderr(err):
            self.assertIsNone(sprinkler.read_state(path))
        self.assertIn("warning", err.getvalue())

    def test_clear_state(self) -> None:
        path = os.path.join(self.tmp, "state.json")
        sprinkler.write_state(path, NOW)
        self.assertTrue(sprinkler.clear_state(path))
        self.assertFalse(os.path.exists(path))
        self.assertFalse(sprinkler.clear_state(path))


# --- CLI --------------------------------------------------------------------
class CliTests(TempDirCase):
    def cli(self, *extra: str) -> tuple[int, str, str]:
        state = os.path.join(self.tmp, "state.json")
        return run_cli(["--lat", "1", "--lon", "1", "--state", state, *extra])

    def test_offline_on_decision_writes_state(self) -> None:
        path = self.write_payload(live_payload())
        code, out, _ = self.cli("--offline", path)
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("decision  ON", out)
        self.assertIn("rule R7", out)
        state = sprinkler.read_state(os.path.join(self.tmp, "state.json"))
        self.assertIsNotNone(state)
        self.assertLess(abs((datetime.now() - state).total_seconds()), 60)

    def test_second_run_hits_cooldown(self) -> None:
        path = self.write_payload(live_payload())
        self.cli("--offline", path)
        code, out, _ = self.cli("--offline", path)
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("rule R2", out)

    def test_dry_run_does_not_write_state(self) -> None:
        path = self.write_payload(live_payload())
        state = os.path.join(self.tmp, "state.json")
        code, out, _ = run_cli(["--lat", "1", "--lon", "1", "--state", state, "--offline", path, "--dry-run"])
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("decision  ON", out)
        self.assertFalse(os.path.exists(state))

    def test_off_decision_exit_zero(self) -> None:
        path = self.write_payload(live_payload(prob_at={9: 85}, precip_at={9: 12.0}))
        code, out, _ = self.cli("--offline", path)
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("decision  OFF", out)
        self.assertIn("rule R4", out)

    def test_stale_data_exit_two(self) -> None:
        captured = datetime.now() - timedelta(hours=9)
        payload = build_payload(anchor=captured)
        payload["_captured_at"] = captured.isoformat()
        path = self.write_payload(payload)
        code, out, _ = self.cli("--offline", path)
        self.assertEqual(code, sprinkler.EXIT_NO_DATA)
        self.assertIn("no fresh forecast", out)
        self.assertIn("STALE", out)

    def test_missing_offline_file_exit_two(self) -> None:
        code, out, err = self.cli("--offline", os.path.join(self.tmp, "absent.json"))
        self.assertEqual(code, sprinkler.EXIT_NO_DATA)
        self.assertEqual(out, "")
        self.assertIn("error", err)

    def test_malformed_offline_payload_exit_two(self) -> None:
        path = self.write_payload({"daily": "nope"})
        code, _, err = self.cli("--offline", path)
        self.assertEqual(code, sprinkler.EXIT_NO_DATA)
        self.assertIn("error", err)
        self.assertNotIn("Traceback", err)

    def test_json_output_shape(self) -> None:
        path = self.write_payload(live_payload())
        code, out, _ = self.cli("--offline", path, "--json")
        self.assertEqual(code, sprinkler.EXIT_OK)
        payload = json.loads(out)
        self.assertEqual(
            set(payload),
            {
                "decision",
                "rule",
                "reason",
                "balance_mm",
                "et0_mm",
                "rain_mm",
                "forecast_rain_mm",
                "wind_kmh",
                "minutes",
                "source",
                "fetched_at",
                "stale",
            },
        )
        self.assertEqual(payload["decision"], "on")
        self.assertEqual(payload["rule"], "R7")
        self.assertEqual(payload["source"], "open-meteo")
        self.assertEqual(payload["minutes"], 45)
        self.assertIsInstance(payload["reason"], str)
        self.assertIsInstance(payload["stale"], bool)
        self.assertIsInstance(payload["balance_mm"], float)
        datetime.fromisoformat(payload["fetched_at"])  # parseable ISO timestamp

    def test_json_is_one_line(self) -> None:
        path = self.write_payload(live_payload())
        _, out, _ = self.cli("--offline", path, "--json")
        self.assertEqual(len(out.strip().splitlines()), 1)

    def test_missing_lat_or_lon_is_usage_error(self) -> None:
        for argv in (["--lat", "1"], ["--lon", "1"], []):
            code, out, err = run_cli(argv)
            self.assertEqual(code, sprinkler.EXIT_USAGE)
            self.assertEqual(out, "")
            self.assertIn("usage:", err)
            self.assertNotIn("Traceback", err)

    def test_unknown_argument_is_usage_error(self) -> None:
        code, _, err = run_cli(["--lat", "1", "--lon", "1", "--bogus", "5"])
        self.assertEqual(code, sprinkler.EXIT_USAGE)
        self.assertIn("usage:", err)
        self.assertNotIn("Traceback", err)

    def test_out_of_range_and_bad_numbers_are_usage_errors(self) -> None:
        cases = (
            ["--lat", "95", "--lon", "1"],
            ["--lat", "1", "--lon", "181"],
            ["--lat", "1", "--lon", "1", "--rain-prob", "150"],
            ["--lat", "1", "--lon", "1", "--precip-rate", "0"],
            ["--lat", "1", "--lon", "1", "--past-days", "0"],
            ["--lat", "1", "--lon", "1", "--runoff", "1.5"],
        )
        for argv in cases:
            with self.subTest(argv=argv):
                code, _, err = run_cli(argv)
                self.assertEqual(code, sprinkler.EXIT_USAGE)
                self.assertNotIn("Traceback", err)

    def test_force_and_clear_state_helpers(self) -> None:
        state = os.path.join(self.tmp, "state.json")
        code, out, _ = run_cli(["--state", state, "--force-state"])
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("recorded run", out)
        self.assertIsNotNone(sprinkler.read_state(state))
        code, out, _ = run_cli(["--state", state, "--clear-state"])
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("state cleared", out)
        self.assertIsNone(sprinkler.read_state(state))

    def test_force_state_cli_forces_cooldown(self) -> None:
        state = os.path.join(self.tmp, "state.json")
        path = self.write_payload(live_payload())
        run_cli(["--state", state, "--force-state"])
        code, out, _ = run_cli(
            ["--lat", "1", "--lon", "1", "--state", state, "--offline", path]
        )
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("rule R2", out)


# --- shipped fixture --------------------------------------------------------
class SampleFixtureTests(TempDirCase):
    """The shipped sample.json must work offline and tell a clean story."""

    def copy_sample(self) -> str:
        target = os.path.join(self.tmp, "sample.json")
        shutil.copyfile(SAMPLE, target)
        return target

    def test_sample_needs_no_network_and_hits_r4(self) -> None:
        path = self.copy_sample()
        code, out, _ = run_cli(
            ["--offline", path, "--lat", "1", "--lon", "1",
             "--state", os.path.join(self.tmp, "state.json")]
        )
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("rule R4", out)
        self.assertIn("decision  OFF", out)

    def test_sample_without_forecast_rain_turns_on(self) -> None:
        path = self.copy_sample()
        with open(path, "r", encoding="utf-8") as handle:
            payload = json.load(handle)
        # Index 7 is today; 8.. are forecast days (the rain sits on day +2).
        for offset in range(8, len(payload["daily"]["time"])):
            payload["daily"]["precipitation_sum"][offset] = 0.0
            payload["daily"]["precipitation_probability_max"][offset] = 0
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(payload, handle)
        state = os.path.join(self.tmp, "state.json")
        code, out, _ = run_cli(
            ["--offline", path, "--lat", "1", "--lon", "1", "--state", state]
        )
        self.assertEqual(code, sprinkler.EXIT_OK)
        self.assertIn("rule R7", out)
        self.assertIn("decision  ON", out)
        # 28.32 mm deficit / 12 mm/h * 60 = 141.6 -> capped at 45
        self.assertIn("minutes   45", out)
        self.assertIsNotNone(sprinkler.read_state(state))


if __name__ == "__main__":
    unittest.main()
