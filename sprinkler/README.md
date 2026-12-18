# sprinkler — should the lawn run tonight?

A tiny, dependency-free CLI for a Raspberry Pi or desktop that decides whether
to run a lawn sprinkler tonight, using one Open-Meteo forecast call (no API key).

```console
$ python3 sprinkler.py --lat 52.37 --lon 4.90
decision  OFF  (rule R4)
reason    rain forecast 12.60 mm @ 85% in the next 2 d
balance   28.32 mm   ET0 35.70 mm, effective rain 0.00 mm
forecast  12.60 mm @ 85% over next 2 d, tonight 0.00 mm
wind      11.2 km/h (max tonight/tomorrow)
minutes   0
data      2026-12-05 17:24 (0.0 h, fresh)
```

Requirements: Python 3.8+ and the standard library only (`argparse`, `json`,
`urllib`, `datetime`, `unittest`). Nothing to install.

## Why one API call

`GET https://api.open-meteo.com/v1/forecast` is called once, with `past_days=N`.
That single response carries the history the water balance needs *and* the
forecast the rain rules need. The archive endpoint (`/v1/archive`) is
deliberately unused: it publishes with a multi-day lag, so it would feed
tonight's decision last week's weather. A `--since` backfill hook is left as a
`TODO` comment only.

## Usage

```console
python3 sprinkler.py --lat 52.37 --lon 4.90            # human report
python3 sprinkler.py --lat 52.37 --lon 4.90 --json     # one JSON object (for cron/HA)
python3 sprinkler.py --offline sample.json --lat 1 --lon 1
python3 sprinkler.py --lat 52.37 --lon 4.90 --dry-run  # decide but record nothing
python3 sprinkler.py --force-state                     # pretend a run just happened
python3 sprinkler.py --clear-state                     # forget the last run
```

Useful options (all have safe defaults):

| Flag | Default | Meaning |
| --- | --- | --- |
| `--past-days` | 7 | lookback days requested from Open-Meteo (1..92) |
| `--max-age` | 6 h | data older than this is stale (R1) |
| `--cooldown` | 12 h | no second run within this window (R2) |
| `--state` | `/tmp/sprinkler.state.json` | where the last run is recorded |
| `--rain-window` | 2 d | recent-rain window (R3) |
| `--rain-threshold` | 5 mm | rain needed to skip watering (R3/R4) |
| `--forecast-window` | 2 d | forecast days looked at (R4) |
| `--rain-prob` | 60 % | minimum rain probability (R4) |
| `--max-wind` | 20 km/h | spray-drift limit (R5) |
| `--min-deficit` | 5 mm | deficit below which the lawn is fine (R6/R7) |
| `--kc` | 0.8 | crop coefficient applied to ET0 |
| `--runoff` | 0.8 | fraction of rain that reaches the roots |
| `--precip-rate` | 12 mm/h | sprinkler output, for the minutes calculation |
| `--max-minutes` | 45 | hard cap on the recommended run time |
| `--dry-run` | off | never write the state file |
| `--offline FILE` | – | read a saved response instead of the network |
| `--json` | off | machine-readable output |

Unknown flags, missing `--lat`/`--lon` and out-of-range numbers print a short
usage line and exit `1` (never a traceback).

## Decision chain

The order is fixed and the **first match wins**; every rule reports the numbers
it used, so the operator can see which fact drove the call.

| Rule | Fires when | Decision | Why it sits here |
| --- | --- | --- | --- |
| R1 | data older than `--max-age`, timestamp in the future, or a required field null/missing | OFF | nothing else may run on untrusted data |
| R2 | last run < `--cooldown` hours ago (state file) | OFF | never water twice in one night |
| R3 | effective rain in the last `--rain-window` days >= `--rain-threshold` | OFF | the sky already did it |
| R4 | forecast rain in the next `--forecast-window` days >= `--rain-threshold` **and** probability >= `--rain-prob` | OFF | rain is coming, save the water |
| R5 | max wind tonight/tomorrow > `--max-wind` km/h | OFF | spray drift wastes water and wets paths |
| R6 | water balance <= `--min-deficit` mm | OFF | the lawn does not need water |
| R7 | water balance > `--min-deficit` mm | **ON** | real deficit: water `minutes` |

R1 is first because everything downstream assumes real numbers. R2 comes before
the weather rules because the state file is a hard "already done" fact. R3/R4
precede the balance because a dry-looking balance was measured *before* the
rain. R5 precedes the deficit because wind makes any run wasteful regardless of
need. R6 folds equality in (a balance exactly on the threshold is not a run).

### The numbers

- `ET0` — FAO reference evapotranspiration, mm/day, summed over the lookback.
- `rain_mm` (reported) — **effective** rain over the recent window:
  `effective = runoff_factor * precipitation` (default `0.8`), because part of a
  shower runs off, evaporates from leaves, or never infiltrates. Summing per day
  and scaling once is equivalent because the factor is linear.
- `balance_mm` — `Kc * sum(ET0) - effective_rain` over the lookback, i.e. the
  cumulative soil-water deficit in mm. `Kc = 0.8` because ET0 is defined for a
  well-watered grass reference and a domestic lawn transpires a bit less.
- `forecast_rain_mm` / probability — sum of daily `precipitation_sum` over the
  forecast window and the max daily `precipitation_probability_max`.
- `wind_kmh` — max daily `wind_speed_10m_max` for tonight and tomorrow.
- `minutes` — `deficit_mm / precip_rate_mm_h * 60`, rounded, capped at
  `--max-minutes` (and 0 on any OFF decision: do not run the sprinkler).

Units: mm for water, km/h for wind, % for probability, hours for ages and
cooldowns, minutes for run time. The balance is a *deficit*: positive means the
lawn is dry.

### Windows

- Balance/ET0: every past day in the lookback, today included (its sums are
  partial but real).
- Recent rain (R3): the last `--rain-window` days of that lookback.
- Forecast rain (R4): starts **tomorrow**, so today's partial rain is never
  counted twice.
- Wind (R5): max of today and tomorrow — exactly the interval being sprayed.

### Missing data

A null or absent number is never treated as 0. It is recorded as a gap, the
payload is marked stale, and R1 returns OFF with the reason naming the field and
date (e.g. `incomplete forecast: precipitation_sum (2026-06-11)`). Exit code 2
signals "no usable data", and `--json` still prints the object with
`"stale": true`.

## State file

`/tmp/sprinkler.state.json` (override with `--state`):

```json
{"last_run": "2026-12-05T17:26:00", "decision": "on"}
```

Written only after an ON decision, and not written under `--dry-run`. An
unreadable/corrupt state file is ignored with a warning (fail open) so a broken
file can never block watering forever.

## Output

`--json` prints exactly one object:

```json
{"decision": "off", "rule": "R4", "reason": "rain forecast 12.60 mm @ 85% in the next 2 d",
 "balance_mm": 28.32, "et0_mm": 35.7, "rain_mm": 0.0, "forecast_rain_mm": 12.6,
 "wind_kmh": 11.2, "minutes": 0, "source": "open-meteo",
 "fetched_at": "2026-12-05T17:24", "stale": false}
```

Exit codes: `0` decision produced (ON or OFF), `2` no usable data (stale fetch,
network/parse failure, unreadable `--offline` file), `1` usage error.

## Offline fixture

`sample.json` is a realistic saved response: 7 past days, a dry spell, rain
forecast on day 2. It needs no network:

```console
python3 sprinkler.py --offline sample.json --lat 1 --lon 1     # -> OFF, R4
```

The fixture's dates are anchored to the day it was generated. Offline files are
aged by their mtime (or a top-level `"_captured_at"` ISO string), so a fixture
replayed long after capture is correctly reported as stale. To replay old data
deliberately, raise the limit, e.g. `--max-age 87600`.

## Tests

```console
python3 -m unittest discover -s /workspace/sprinkler -p 'test_*.py'
```

The suite is offline: fixtures are in-memory dicts or temp files, and the one
HTTP test mocks `urllib.request.urlopen`. It covers R1–R7 including precedence,
the effective-rain/Kc maths, the minutes calculation and cap, state
write/read/cooldown, `--dry-run` not writing state, stale and malformed data,
the JSON shape, and every CLI exit code.

## Limitations

- Times are naive local time (Open-Meteo is queried with `timezone=auto`).
- `hourly=precipitation` is fetched as the spec requires and used only for the
  "tonight" sanity check in the report; it never overrides a daily rule.
- No `--since` backfill: a TODO comment marks the only intended extension point.
