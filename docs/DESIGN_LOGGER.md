# Design: one diagnostic logger, plus a numeric flight record

Card: `logger-design`. Reviewers: `logger-design-review`, `logger-test-plan`. Builder: `logger-build`.

Requirements are the ones approved in conversation (card `logger-design`). Nothing here changes a
motion value, compensation or the map format.

Measured budget, this build (`.pio/build/dlc32-max`): flash **1,422,541** of 1,835,008 B (77.5%),
static RAM **78,740** of 327,680 B (24.0%). Every number below is against that.

---

## 0. The three decisions worth arguing with

1. **No async queue** (D6). Volume is ~150 lines per heightmap run and producers are operation
   boundaries, not loops, so a synchronous format into the ring costs a few µs at a rate that
   cannot matter. The only work that must stay off the caller is the flash write, and
   `main/log.c` already does that on a delayed task.
2. **Config lives in littlefs, not NVS** (D3). This project's `main/nvs.h` has no key/value API -
   `nvsRead()/nvsWrite()` move a single settings BLOB (`bool nvsRead (uint8_t *dest)`) - so adding
   per-module levels there would mean extending the core's versioned `settings_t`. A small
   `/cfg/log.json` costs one file open per change and touches nothing in the core.
3. **`ui_rb` is not merged** (D2). It is the *console stream* the page drains byte by byte; the
   logger is a *line* store. Merging them would put diagnostics into the operator's console and
   the operator's output into the diagnostic ring.

---

## 1. API

```c
/* main/lg.h - diagnostic logger. Pure parts (ring, config, record) build on the host. */

typedef enum {              /* stable order: the bit position is the NVS/file bit */
    LG_MOD_PROBE = 0,       /* reference probe, probe targets, probe results          */
    LG_MOD_HMRUN,           /* heightmap run: start/end/point/clamps                  */
    LG_MOD_SEQ,             /* ui_seq: each planned step and its line                 */
    LG_MOD_MOTION,          /* planned moves, clamps, state changes                   */
    LG_MOD_COMP,            /* Z compensation: per-job summary, not per move          */
    LG_MOD_UI,              /* page/API boundary events                               */
    LG_MOD_NET,             /* wifi/enet/httpd lifecycle                              */
    LG_MOD_JOB,             /* streaming job start/pause/end                          */
    LG_MOD_SDCARD,          /* mount/unmount/IO errors                                */
    LG_MOD_COUNT
} lg_module_t;

typedef enum { LG_LVL_ERR = 1, LG_LVL_WARN, LG_LVL_INFO, LG_LVL_DEBUG } lg_level_t;

/* gate: arguments are NOT evaluated when the line is disabled */
#define LG_IS_ON(mod, lvl)      lg_enabled((mod), (lvl))
#define LG_E(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_ERR))  lg_emit(mod, LG_LVL_ERR,  fmt, ##__VA_ARGS__); } while(0)
#define LG_W(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_WARN)) lg_emit(mod, LG_LVL_WARN, fmt, ##__VA_ARGS__); } while(0)
#define LG_I(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_INFO)) lg_emit(mod, LG_LVL_INFO, fmt, ##__VA_ARGS__); } while(0)
#define LG_D(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_DEBUG))lg_emit(mod, LG_LVL_DEBUG, fmt, ##__VA_ARGS__); } while(0)

bool lg_enabled (lg_module_t mod, lg_level_t lvl);   /* one array load + one compare */
void lg_emit (lg_module_t mod, lg_level_t lvl, const char *fmt, ...);
void lg_set (lg_module_t mod, bool on, lg_level_t lvl);
size_t lg_drops (void);
uint16_t lg_run_id (void);                            /* incremented by lg_run_begin() */
void lg_run_begin (void);
```

The expansion is the contract: when the level is off, `fmt` and all arguments are unevaluated -
no `vsnprintf`, no `(double)` conversions, no subtraction of machine positions. That is the whole
point of the gate, and a host test asserts it (a counter that would be incremented is not).

`lg_emit` formats into a 108-byte local, then takes the ring mutex for one `memcpy` and releases
it. No file access, no allocation, no `report_message()` inside the mutex.

## 2. The ring and the readers

```c
typedef struct {
    uint32_t ts_ms;     /* esp_timer_get_time()/1000, taken at write time */
    uint16_t run;       /* lg_run_id() at write time                      */
    uint8_t  mod;
    uint8_t  lvl;
    char     text[100]; /* formatted, may be truncated with "~" */
} lg_line_t;            /* 112 bytes with padding */

#define LG_RING_LINES 128
static lg_line_t lg_ring[LG_RING_LINES];   /* 14,336 B static, no heap */
```

**Sized against the largest legal grid** (v2, after review), because a ring that wraps before a run
ends is the defect this card exists to remove: `HEIGHTMAP_MAX_GRID` is **9**, so a 9x9 run is 81
points. At `info` a run writes ~5 header lines + one `pt` line per point = **~86 lines**, which 128
holds with room to spare. At `debug` the per-attempt probe lines add another ~81 (~167 total), so a
maximum grid at debug **does** wrap - that is accepted and visible: `lg_drops` counts it and
`/api/log` reports it. 96 lines would have wrapped even at `info`.

- **Drop-oldest**, `lg_drops` counts what was overwritten and `/api/log` reports it. A short log
  must be a visible fact, never a silent gap.
- `ts_ms` is a `uint32` of milliseconds since boot: monotonic for 49.7 days, then it wraps. Readers
  compare within a run, and a run cannot span the wrap in practice - stated so a future reader does
  not "fix" it with a 64-bit field on a 32-bit target.
- **Readers**: `GET /api/log?limit=N&mod=probe&min=info` **streams** its answer with
  `httpd_resp_send_chunk` - a head chunk `{"drops":n,"lines":k,"omitted":o,"cap":128,"run":r,"log":[`,
  then one chunk per line, then `]}`. There is **no static JSON buffer and no arbitrary line cap**
  (v4, after the test plan's F16: a worst-case line is 148 B, so the 6 KB buffer this paragraph used to
  promise holds 41 of them - and the "max 96" it also promised would have emitted invalid JSON). `cap`
  is `LG_RING_LINES`; a reader that wants fewer lines asks with `limit`.
- **`/api/hmlog` keeps its exact current shape** - a **bare array of plain strings** filtered to
  `LG_MOD_PROBE`/`LG_MOD_HMRUN` - and **caps at `LG_HMLOG_MAX` = 24** (v3, after F3: the handler owns a
  `static char buf[3072]` at `main/ui.c:1337`, today's 24-line ring needs 2,354 B, a full 128-line
  filtered ring would need ~13 KB and truncate into invalid JSON). A bare array has nowhere to put a
  count, so the number it left out goes in a **response header `X-LG-Omitted: n`** (v4, after F15 - the
  paragraph used to promise an array and a count in the same body). Nothing reads `/api/hmlog` today
  (0 hits in `main/index.html` and in `scripts/`), so the shape is pinned by a host test on the alias
  plus a guard, not through the page.
- **The bundle**: `POST /api/log/bundle` writes one JSON file
  (`/hm/bundle.json`: the ring, `/api/diag` fields, the logger config, the flight record) and
  returns its path; the existing `/api/file` endpoint serves it for download. Generating a file
  beats a 12 KB static buffer.

## 3. Config, and the page

- `GET /api/log?cfg=1` -> `{"max":4,"drops":n,"cfg":[{"id":"probe","name":"Probe","on":1,"lvl":"debug","lv":4},...]}`
- `POST /api/log` with `{"id":"probe","on":1,"lvl":2}` -> sets one module, persists, answers with the
  new state.
- Persistence: `/cfg/log.json` (`{"v":1,"mods":[{"on":1,"lvl":4},...]}`), rewritten on POST, read at
  boot by `lg_init()`. Absent or version-mismatched -> defaults: `err`+`warn` on for every module,
  `info` and `debug` off.
- Page: a "Logging" card in the settings area, the same grid idiom as the axes/settings cards -
  rows = module names, columns = enable + level, with the effective level shown and the drop count
  and ring usage in the header. Plus one button: **Copy debug bundle**.

## 4. Tier 0 - the flight record

```c
#define LG_REC_MAGIC 0x48524D31u              /* "HMR1" */
typedef struct {
    uint32_t magic, version;
    uint16_t n;                               /* grid side                          */
    uint16_t count;                           /* points measured                    */
    float    x0, y0, step;                    /* area                               */
    float    z0_mz, ref_mz, floor_mz;         /* the numbers the run ran on          */
    float    travel, depth;
    uint32_t ms_total;                        /* a 9x9 run is minutes, not seconds  */
    uint8_t  failed;                          /* 0 = ready, else failure reason code */
    uint8_t  alarm;                           /* sys.alarm at the end, 0 = none      */
    uint8_t  probe_result;                    /* hm_last_probe at the end            */
    uint8_t  _pad;
    struct { float touch_mz, dev; uint32_t ms; uint8_t result; uint8_t _p[3]; }
             pt[HEIGHTMAP_MAX_GRID * HEIGHTMAP_MAX_GRID];   /* 81 = the largest legal grid */
} lg_record_t;                                 /* 81x16 + 52 = ~1,348 B */
```

- Written at the **end of every run, success or failure** (`lg_record_write()` from both paths of
  `hm_start_probe`), to `/hm/last_run.bin`.
- `GET /api/hmrun` returns it as JSON (numbers only, no strings) and the bundle includes it.
- A version or magic mismatch is not an error: it means "no usable record" and is reported as such.
- This is the artifact that makes a bad run explainable **from a shipped image**, with no debug
  level enabled and no reflash.

## 5. Content - the call sites that must exist

Plumbing without content was the previous card's failure, so each of these is a requirement:

| # | file / function | what is logged | module | level |
|---|---|---|---|---|
| 1 | `heightmap_plugin.c` `hm_start_probe()` entry | `n`, area, `z0_mz`, travel, depth, resume/start | HMRUN | info |
| 2 | `hm_start_probe()` reference block | probe attempt at head X/Y, result, duration | PROBE | info |
| 3 | `hm_latch_reference()` / `hm_set_reference()` | `ref mz`, `floor`, `depth`, `travel` | PROBE | info |
| 4 | `hm_probe_z()` | per attempt: `target_mz`, `start_mz`, `floor_mz`, result code, duration µs | PROBE | debug (one line per point at info) |
| 5 | `hm_start_probe()` per point | `pt i/n`, `touch_mz`, `dev` (vs `hm_ref_mz`), duration | HMRUN | info |
| 6 | `hm_move_to()` | clamp event: requested work Z, machine target, floor | MOTION | warn |
| 7 | `hm_move_up()` | clamp event: negative lift clamped to the floor | MOTION | warn |
| 8 | `hm_mc_line()` | per-job summary: moves compensated, min/max/last offset | COMP | info |
| 9 | `hm_start_probe()` end | ready/failed, `why`, count, total ms | HMRUN | info |
| 10 | `ui_seq.c` `ui_seq_commit()` | sequence name, step `k/total`, the line it produced (or "no line") | SEQ | info |
| 11 | `ui_seq.c` `ui_seq_start()` | sequence start with its parameters | SEQ | info |
| 12 | `grbl.on_state_change` handler (installed by `lg_init()`) | every state transition with the state name; an alarm transition also carries the code from `sys.alarm` (the same source `ui_snapshot_task()` reads at `main/ui.c:314`) | MOTION | info / warn |
| 13 | `ui.c` probe/heightmap endpoints | operator action: which action, with which parameters | UI | info |
| 14 | `machine_limits.c` `limits_soft_check()` - logged via the `on_state_change` handler, not from there | soft-limit event: the offending `target` (captured at `hm_move_to` before the move) + `Alarm_SoftLimit` | MOTION | warn |

**Correction (v2, after review): a soft-limit violation is not a clamp.** `limits_soft_check()`
(`main/grbl/machine_limits.c:628`) sets `sys.flags.soft_limit`, forces a feed hold, calls `mc_reset()`
and raises `Alarm_SoftLimit` - it aborts the run, it does not adjust the target. So it is logged as
an ALARM carrying the target that was refused, and the flight record's `alarm` field captures it. The
earlier "soft-limit clamps" phrasing in requirement 8 was wrong and is corrected here.

Explicitly **not** logged: anything per planner segment, per step pulse, per status report, or per
compensated move during a job (that is #8's summary instead).

## 6. The hot path

The rule is per OPERATION - a planned move, a probe point, a sequence step, a state change. Log the
start of a sequence and its outcome; never per step pulse or per segment.

Forbidden by name: `st_prep_buffer()` (`main/grbl/stepper.c:890`), every `ISR_FUNC(...)` in
`main/grbl/stepper.c`, and `plan_buffer_line()` (`main/grbl/planner.c:399`) - that one is per
planned move, so it is *legal* only at `debug` and never in the shipped path. Enforced, not
trusted: guard G1 fails if an `LG_`/`lg_emit` token appears in `main/grbl/stepper.c` at all, in
`st_prep_buffer`, or in `plan_buffer_line`.

## 7. Budget

| item | flash | static RAM |
|---|---|---|
| `lg_ring[128]` × 112 B | - | 14,336 B |
| flight record struct (81 points) + JSON serving buffer (1 KB) | - | ~2,372 B |
| logger code + config/record encode/decode | ~3,000 B | ~200 B |
| our ~150 log statements (`info` + `debug` strings) | ~11,000 B | - |
| **total** | **~14 KB** of 412,739 B free | **~16.9 KB** of 248,940 B free |

`LOG_MAX_LEVEL` (0..4, default 4) wraps the macro definitions: with `0` the `info`/`debug` macros
compile to nothing and only `err`/`warn` strings remain in the image. It is a flash knob for a
size-constrained variant, **not** a second product flavour - one image ships and one image is
tested.

## 8. Guards (added to `tests/test_source_invariants.sh`)

| id | the invariant |
|---|---|
| LG1 | no `LG_`/`lg_emit` call in `main/grbl/stepper.c` or the planner segment loop |
| LG2 | every call site of section 5 exists: 13 `LG_` tokens plus row 14's pair (the refused target captured in `hm_move_to`, the alarm line in the state handler) - **14 rows**, not 13 |
| LG3 | the ring is a static array of `LG_RING_LINES`, and the logger file contains no `malloc`/`free` |
| LG4 | `/api/log`, `/api/log/bundle` and `/api/hmrun` are in the route table, `/api/hmlog` still is, and the alias caps at `LG_HMLOG_MAX` lines |
| LG9 | the two readers' arithmetic: the `/api/hmlog` alias' worst case fits its handler buffer (`LG_HMLOG_MAX` 24 x 103 B = 2,472 B <= 3,072 B), and the `/api/log` handler holds **no static JSON buffer** (it streams, so it cannot truncate) - both asserted as numbers |
| LG5 | `lg_record_write()` is called from both the success and the failure path of `hm_start_probe` |
| LG6 | `report_message()` still carries the operator messages (count in `heightmap_plugin.c` does not drop) |
| LG7 | `ui_rb` is unchanged (the console stream was not merged) |
| LG8 | the gate macros expand to an `if` that guards `lg_emit` (a plain `lg_emit(...)` wrapper fails) |

## 9. What is host-testable (so the plan can execute it)

Pure modules, compiled on the host like `hm_ring` is today:
`lg_ring.c` (append, wrap, drop count, filter by module/level, JSON shape), `lg_cfg.c`
(parse/format `/cfg/log.json`, defaults, version mismatch), `lg_record.c` (encode/decode, magic
mismatch, field round-trip), and the level filter itself. The mutex, the endpoints, the littlefs
writes and `esp_timer_get_time()` are firmware-only - those are guards, and a bench run.

## 10. Deliberately not done, and why

- **No async queue** (D6): measured volume ~150 lines/run; the flash write already lives on the
  delayed task in `main/log.c`; a queue would add a task, a buffer and a drop policy for a rate
  that cannot matter.
- **No `ui_rb` merge** (D2): different jobs, different readers.
- **No ISR producers**: every line is emitted from task context; an ISR would need a lock-free path
  and a second buffer for no diagnostic value we have asked for.
- **No per-move compensation logging**: `hm_mc_line` runs per G1 during a job; it gets a summary
  (row 8) instead.
- **No `settings_t`/NVS-blob extension** (D3): the core's settings are versioned and shared; the
  logger config is ours.

## 11. Work order for the build

1. `main/lg.h`, `main/lg.c` (gate, module/level table, emit, mutex, ring wiring), `main/lg_ring.c`
   (pure) + host test; fold `main/hm_ring.c` out and keep `heightmap_plugin_log_json()` as the
   `/api/hmlog` alias.
2. `main/lg_cfg.c` (littlefs JSON, defaults) + host test; `/api/log?cfg=1` GET and POST.
3. `main/lg_record.c` + host test; call it from both `hm_start_probe` exits; `/api/hmrun`.
4. The content call sites of section 5, one commit-sized step at a time, with guards LG1/LG2/LG5/LG6
   added as each lands.
5. `/api/log` (filtered ring JSON), `/api/log/bundle` (file + existing `/api/file`), page card.
6. `LOG_MAX_LEVEL` plumbing and a measured build with `0` to prove the strings vanish.
7. Guards LG3/LG4/LG7/LG8, then the three gates: `tests/run_host_tests.sh`,
   `.venv/bin/pio run -e dlc32-max`, `scripts/test_all.sh`.
