# Test plan: one diagnostic logger and a numeric flight record (card `logger-design`)

Card: `logger-test-plan` [tester]. Written in parallel with `logger-build`. Plan version **v3**,
re-derived line by line from **`docs/DESIGN_LOGGER.md` v4** (260 lines, on disk) after two rounds of
review: v1 of this plan was written against design v1 (a 96-line ring, a 25-point record and the
3,072 B arithmetic that went with them), v2 against v3. Every number below now comes from v4 and is
re-derived, not carried over. Written against the tree as it stands **before** the logger exists.

| design change | where this plan follows |
|---|---|
| `LG_RING_LINES` 96 -> **128** (14,336 B) | §0.3, L6 (kept 128, drops 9,872), L15's budget bound |
| `pt[HEIGHTMAP_MAX_GRID*HEIGHTMAP_MAX_GRID]` -> **81 points, ~1,348 B**, `ms_total`/per-point `ms` are `uint32` | §0.3, L10 (81-point round trip, a 70,000 ms dwell) |
| budget **~14 KB flash / ~16.9 KB RAM** | L15 bounds 14,336 B / 16,908 B |
| `/api/hmlog` **caps at 24 lines** (`LG_HMLOG_MAX`), a bare array plus `X-LG-Omitted: n`, and guard **LG9** now covers **both** readers' arithmetic | L17, §6.2 (tally becomes `GUARD 33 ok, 0 failed`) |
| `/api/log` **streams** (`httpd_resp_send_chunk`: a head chunk with `drops/lines/omitted/cap/run`, one chunk per line, then `]}`), `cap` = `LG_RING_LINES`, **no static JSON buffer and no line cap** | §0.3, L5 (the handler holds no `char buf[N]`), L6 (`limit=128` streams all 128, omitted 0) |
| §5 gains **row 14** (soft limit logged via the state handler, not from `limits_soft_check`) | L12 (14 rows), L13 (no token inside `limits_soft_check` either) |
| the firmware build **works in this container** | §2.2, L15 - corrected; v1's F1 was wrong and says so |

Scope: every DONE-WHEN bullet of the card, one or more cases each:

| DONE-WHEN bullet | cases |
|---|---|
| the gate: disabled formats nothing, enabled emits exactly one line | L1, L2 |
| per-module levels at runtime, surviving a reboot | L3, L4, L5, L19 |
| the ring: bounded, drop-oldest, drop count, burst never blocks, count never lost | L6, L7, L19 |
| timestamps monotonic at write time, run id per run | L8, L9 |
| the flight record: success **and** failure, persisted, readable after reset, fields match the run | L10, L11, L19 |
| the content list: every call site exists and fires on a real code path | L12 |
| the hot path stays clean | L13 |
| `LOG_MAX_LEVEL=0` strips info+debug strings, as a number | L14, L15 |
| the storage budget, in bytes against 1,422,541 / 78,740 | L15 (+ the host `sizeof` pins in L6, L7, L10, L17) |

Everything is stated as a number or as a literal output line. "Nothing is formatted" is not a
case; `0 argument evaluations, buffer UNTOUCHED, 0 lg_emit calls` is. "Smaller" is not a case;
`+16,140 B of 16,908 B` is.

---

## 0. Reading this plan

### 0.1 The tree and the environment this plan was written against (read, not remembered)

| fact | evidence |
|---|---|
| there is no logger | `ls main/lg*` -> nothing; `grep -rn 'lg_emit\|LG_IS_ON\|LOG_MAX_LEVEL' main/` -> **0 hits**; `grep -rn 'LG_' main/grbl/stepper.c main/grbl/planner.c` -> **0 hits** |
| the ring that exists today is the plugin's | `main/hm_ring.c` (67 lines, 24 × 96 B, `hm_ring_logf/logv/json/clear`), host-tested by `tests/test_hm_ring.c` (7 cases), wired at `tests/run_host_tests.sh:12` |
| `/api/hmlog` exists and is its only reader | route at `main/ui.c:1792`, handler `ui_hm_log_handler` at `main/ui.c:1335`, `static char buf[3072]` at `main/ui.c:1337`, `heightmap_plugin_log_json()` at `main/heightmap_plugin.c:104` -> `hm_ring_json()` |
| **no page and no script reads `/api/hmlog`** | `grep -c 'api/hmlog' main/index.html` = **0**; `grep -c api/hmlog scripts/*.mjs scripts/lib/*.mjs` = **0 for all 11 files** |
| persistence today | `main/log.c` (1 KB RAM ring, `log_write()`, `/logs/session.log` on the SD card, flushed by `task_add_delayed` every 1 s) |
| littlefs mounts at `/littlefs`, not `/` | `LITTLEFS_MOUNT_DIR "/littlefs"` for `LITTLEFS_ENABLE == 1` (`main/grbl/driver_opts.h:740-742`); the build passes `-DLITTLEFS_ENABLE=1` |
| no `/cfg` and no `/hm` path exists anywhere | `grep -rn '"/cfg\|"/hm\|/hm/' main/*.c main/*.h` -> 0 hits |
| the operator-message counts LG6 protects | `report_message` **6** hits and `hm_report_msg(` **19** hits in `main/heightmap_plugin.c` |
| the hot path, and the one next to it | `st_prep_buffer` `main/grbl/stepper.c:890`, two `ISR_FUNC` entries at `:255` and `:466`, `plan_buffer_line` `main/grbl/planner.c:399`; `limits_soft_check` `main/grbl/machine_limits.c:628` is called **from `mc_line()`** (`main/grbl/motion_control.c:100`), i.e. per planned move - design row 14 logs it from the state handler, not there |
| the state hook is free | `grbl.on_state_change` is called by `main/grbl/state_machine.c:367` and **nothing installs it** today (`grep -rn on_state_change main/*.c` -> 0) |
| the alarm source | `ui_status.alarm = (ui_status.state & STATE_ALARM) ? (uint8_t)sys.alarm : 0;` (`main/ui.c:314`), and `sys.alarm` is **cleared on any transition out of alarm** (`main/grbl/state_machine.c:363-364`) |
| the route budget | 43 entries in `routes[]` (`main/ui.c:1759`), +3 under `OTA_ENABLE` (`main/my_machine.h:83` = 1) = **46 registered**, `config.max_uri_handlers = 52` (`main/ui.c:1815`) |
| the largest legal grid | `HEIGHTMAP_MAX_GRID 9` (`main/heightmap.h:32`) -> 81 points; v3's record holds all 81 |
| **the build works in this container** | `/home/node/.platformio/packages/toolchain-xtensa-esp32s3/bin/xtensa-esp32s3-elf-gcc --version` -> `xtensa-esp32s3-elf-gcc (crosstool-NG esp-2021r2-patch5) 8.4.0`; `ls ~/.platformio/packages` -> `framework-espidf`, `toolchain-xtensa-esp32s3`, `tool-scons`, `tool-ninja`, `tool-esptoolpy`, `tool-cmake`, `toolchain-esp32ulp`, `toolchain-riscv32-esp`; `.pio/build/dlc32-max/dlc32-max.elf` was relinked at **2026-12-07 01:26:43** by a real `pio run` (`SUCCESS ... Took 106.27 seconds`, `RAM 24.0%`, `Flash 77.5%`) |
| the build baseline | flash **1,422,541** of 1,835,008 B (77.5 %), static RAM **78,740** of 327,680 B (24.0 %) - `docs/DESIGN_LOGGER.md:8-9` |

### 0.2 Run tokens

| token | command |
|---|---|
| `host` | `tests/run_host_tests.sh`, or the single `cc -std=c99 -Wall -Wextra -Werror -I main tests/<t>.c main/<pure>.c -lm -o /tmp/<b> && /tmp/<b>` it runs |
| `guard` | `tests/test_source_invariants.sh` - **`GUARD 24 ok, 0 failed` today**, **`GUARD 33 ok, 0 failed`** after LG1..LG9 |
| `wizard` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_wizard_flow.mjs` |
| `sweep` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_all_pages.mjs` (regenerates `docs/UI_COMMANDS.md`) |
| `all` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers scripts/test_all.sh` |
| `build` | `.venv/bin/pio run -e dlc32-max` (works here; prints the RAM/Flash numbers L15 reads) |
| `bench` | a real controller on the LAN. **There is none in this environment: such cases are `NOT RUN` and may never be recorded as passed.** |

Classes in this plan: **H** host, **G** guard (source invariant), **B** browser mock,
**F** firmware build (`pio run`, a real measured size, run here - not bench), **bench** (NOT RUN).

New host cases must be **in `tests/run_host_tests.sh`** and new guards **in
`tests/test_source_invariants.sh`**, or `all` is green while nothing ran - `tests/run_host_tests.sh`
is the only place the guard script is called (line 26 today).

### 0.3 The fixture (v3 numbers)

Pure-module cases use these, so every expected value below is arithmetic, not a copy of the
implementation:

```
modules     LG_MOD_PROBE..LG_MOD_SDCARD, LG_MOD_COUNT = 9, in enum order (the file bit position)
levels      err 1, warn 2, info 3, debug 4 - a THRESHOLD: on + warn means err and warn, not info
ring        128 lines, 112 B each -> 128 * 112 = 14,336 B static (design §2, §7)
text        100 B field; a longer line is stored truncated as 99 chars + '~'
ts          4 B (uint32 ms since boot; monotonic for 49.7 days, then wraps - by design)
record      81 x 16 B + 52 B = 1,348 B; magic 0x48524D31 ("HMR1"), version 1
            per point: touch_mz f32, dev f32, ms u32, result u8, pad[3]
run volume  a 9x9 run at info is ~5 header + 81 pt = 86 lines (fits 128);
            at debug the per-attempt probe lines add ~81 -> ~167 lines (drops 39, reported)
config      /cfg/log.json -> `{"v":1,"mods":[{"on":1,"lvl":2},...]}` in enum order (design §3)
api         /api/log?limit=N&mod=&min= -> {"drops":n,"lines":k,"omitted":o,"cap":128,"run":r,"log":[...]}
            streamed as chunks (head chunk, one per line, then "]}"): no static buffer, no line cap
            /api/hmlog -> ["...", ...] (array of plain strings, SHAPE UNCHANGED, capped at
            LG_HMLOG_MAX = 24 lines: 24 * 103 = 2,472 B <= the 3,072 B handler buffer)
```

---

## 1. Findings: where the design, the tree and this environment disagree

Read before the cases. Each finding names the case it lands in. None is a reason to drop a case;
each is the reason a case is written the way it is.

| # | finding | evidence | lands in |
|---|---|---|---|
| **F1** | **~~The firmware build cannot run in this container.~~ WRONG in v1 of this plan - the build works, and L15 is a normal case.** v1 generalised from `.venv/bin/pio pkg list -e dlc32-max` printing **"No packages"**, which is a PlatformIO-CLI quirk and not the build process's view: all packages are installed under `~/.platformio/packages` (`framework-espidf`, `toolchain-xtensa-esp32s3`, ...), the compiler runs (`xtensa-esp32s3-elf-gcc ... 8.4.0`), and a full `.venv/bin/pio run -e dlc32-max` relinked `dlc32-max.elf` at 01:26:43 with `SUCCESS`, `RAM 24.0%`, `Flash 77.5%`. L15 therefore runs here: baseline build, card build, both numbers, delta, and the `LOG_MAX_LEVEL=0` build for the string delta. The one operational note that survives: the build's `pre:` scripts (`scripts/gen_assets.py`, `scripts/build_stamp.py`) rewrite `main/app_assets.h` and `main/build_stamp.h`, so a tester must expect those two generated files to change and must not "fix" them. | `xtensa-esp32s3-elf-gcc --version`, `ls ~/.platformio/packages`, `ls -l .pio/build/dlc32-max/dlc32-max.elf`, `platformio.ini:368-372` (`extra_scripts`) | L15 |
| **F2** | **The design's paths are bare roots on a filesystem that is mounted at `/littlefs`.** §3 and §4 write `/cfg/log.json`, `/hm/last_run.bin` and `/hm/bundle.json`; littlefs is mounted at `LITTLEFS_MOUNT_DIR` = `/littlefs` (`LITTLEFS_ENABLE=1`), and no `/cfg` or `/hm` directory exists in the tree. A literal `vfs_open("/cfg/log.json", "w")` resolves against no mounted drive: the config would silently never persist (the design's own "survives a reboot" requirement, lost to a missing path prefix). The path must be `LITTLEFS_MOUNT_DIR "/cfg/log.json"` and one helper must own it. | `main/grbl/driver_opts.h:740-742`, `-DLITTLEFS_ENABLE=1`, `main/log.c:26` (`/logs/` is on the **SD**, a different filesystem - not a precedent) | L4, L5, L10, L11 |
| **F3** | **`/api/hmlog` cannot return a filtered 128-line ring through a 3,072 B buffer - and v3 answers it with a cap.** The handler keeps `static char buf[3072]` and sends it as-is; a truncated array is not JSON. Worst cases: 24 lines x (99 + 3) + 2 = **2,354 B** (fits, today's ring), 128 lines x (99 + 3) + 2 = **13,058 B** (does not). v3 caps the alias at `LG_HMLOG_MAX` = 24 -> worst case **24 x 103 = 2,472 B <= 3,072 B** (600 B margin) and adds guard LG9 asserting that number. **This finding is closed by the design; L17 and LG9 are the cases that keep it closed.** | `main/ui.c:1337`, `tests/test_hm_ring.c:118-127`, `docs/DESIGN_LOGGER.md:100-106`, `:215-216` | L17, §6.2 (LG9) |
| **F4** | **"`/api/hmlog` keeps its shape so `main/index.html` needs no change" is true but vacuous.** No page and no script reads `/api/hmlog`: 0 hits in `main/index.html`, 0 in all 11 files under `scripts/`, and `scripts/api_json_check.mjs`'s `ENDPOINTS` list has no entry for it (nor for `/api/log`, `/api/log?cfg=1`, `/api/hmrun`). v3 agrees ("the shape is pinned by a host test on the alias plus a guard, not through the page"). The shape case must therefore live at the endpoint, and the page case (L16) must not pretend to cover it. | `grep -c 'api/hmlog' main/index.html` = 0; `scripts/api_json_check.mjs:20-33`; `docs/DESIGN_LOGGER.md:104-106` | L17, L19 |
| **F5** | **"Survives a reboot" is not observable from the host.** What is observable is the storage layer: the exact bytes `lg_cfg_format()` produces and whether `lg_cfg_parse()` turns them back into the same nine `(on, level)` pairs, plus a fail-closed answer for an absent/version-mismatched file. The reboot itself is a bench case. A plan that claimed a host case proves a reboot would be lying. | `docs/DESIGN_LOGGER.md:117-119`, §9 ("the littlefs writes ... are firmware-only") | L4, L19 |
| **F6** | **v3 sizes the record from the constant, so v1's "81 measured, 25 stored" ambiguity is gone - and a new one appears in the same place.** `pt[HEIGHTMAP_MAX_GRID * HEIGHTMAP_MAX_GRID]` = 81 entries, so a 9×9 run stores every point: no cap, no half-truth, and `sizeof(lg_record_t)` becomes a number the host can pin (81 x 16 + 52 = **1,348 B**). What is *not* pinned anywhere is the size of the file on littlefs: the struct is stored raw, so a build that adds a field silently changes the format. L10 pins the size and the magic/version pair; §8 records that a format change is a version bump. | `docs/DESIGN_LOGGER.md:126-143,198` | L10 |
| **F7** | **`lg_run_id()` is `uint16_t` and 0 is its boot value.** A counter that wraps `65535 -> 0` makes run 0 indistinguishable from "not in a run". The wrap must skip 0. (v3 documents the *timestamp* wrap at 49.7 days and accepts it; the run id's wrap is undocumented, which is why it is a case.) | `docs/DESIGN_LOGGER.md:60,76,95-97` | L8 |
| **F8** | **The gate's contract is the one thing a green host build can lie about.** `#define LG_D(mod, fmt, ...) lg_emit(mod, LG_LVL_DEBUG, fmt, ##__VA_ARGS__)` - a plain wrapper with no `if` - compiles, passes every "the line appears when enabled" test, and evaluates `fmt` and every argument on every disabled call (a `%f` on a machine position, a floating subtract, a `vsnprintf`). That is the entire point of the gate (§1) and it is invisible to any test that only looks at output. Hence the counter in §2.1 and the guard in L2, and hence the rule: **no case in this plan may claim the gate works because the code reads correctly.** | `docs/DESIGN_LOGGER.md:49-66`, guard LG8 (`:220`) | L1, L2 |
| **F9** | **The route budget has two slots of margin, not more.** 43 entries + 3 under `OTA_ENABLE` = 46 registered against `config.max_uri_handlers = 52`. The design adds four handlers: `GET /api/log`, `POST /api/log` (a different method is a different entry), `POST /api/log/bundle`, `GET /api/hmrun` -> **50**. It fits, and it fits only because `/api/log/bundle` reuses `/api/file` for the download (§2). A fifth handler, or `httpd_register_uri_handler` returning an error ignored at boot, fails silently: the endpoint 404s while the build log says nothing. L5 computes and asserts the arithmetic. | `main/ui.c:1759,1815`, `main/my_machine.h:83` | L5 |
| **F10** | **A drop count that a reader resets is not a count.** The ring drops the oldest line and reports `drops`; §2 says "a short log must be a visible fact, never a silent gap". If `lg_drops()` is reset by the reader, the fact disappears exactly when the log is short. There is no `lg_clear()` in the API (§1), which is good, but nothing forbids a `drops = 0` inside the endpoint handler. L6 pins monotonicity and that a read does not clear it. | `docs/DESIGN_LOGGER.md:56-59,93-94` | L6, L7 |
| **F11** | **Folding `hm_ring` out breaks the host runner unless the new binaries go in the same edit.** `tests/run_host_tests.sh:12` compiles `tests/test_hm_ring.c main/hm_ring.c`; work-order step 1 (§11) folds `main/hm_ring.c` out. Deleting it without touching the runner makes `all` fail at the compiler, and deleting the test in the same breath would lose the suite's only assertions about ring order and the buffer fit. The new `tests/test_lg_ring.c` must inherit them. | `tests/run_host_tests.sh:12`, `tests/test_hm_ring.c:1-138`, `docs/DESIGN_LOGGER.md:245-247` | L6, L18, §6 |
| **F12** | **The alarm code must be read at the transition, not later.** `sys.alarm` is cleared on any transition into a non-alarm state (`state_machine.c:363-364`), so a handler (row 12) that reads `sys.alarm` unconditionally reports 0 - the same trap `ui.c:314` avoids by testing `STATE_ALARM` first. Row 12's own text says "the same source `ui_snapshot_task()` reads", so the guard asserts the same expression, not just "a call exists". | `main/ui.c:314`, `main/grbl/state_machine.c:363-368`, `docs/DESIGN_LOGGER.md:169` | L12 |
| **F13** | **v3's reader still says `cap: 96` and "max 96" while the ring is 128.** `LG_RING_LINES` is 128 (§2 `:82-83`) but the `/api/log` contract is `{"drops":n,"lines":k,"cap":96,...}` with "default 40 lines, max 96" (`:98-99`). Either `cap` is the ring (128) and the max limit is 128, or the reader has its own cap and must say so - as written, a reader is told it can get 96 of a 128-line log while `drops` counts lines that were evicted. **Fixed in v4**: `cap` is `LG_RING_LINES` and "a reader that wants fewer lines asks with `limit`" (`:102-103`). L6 asserts `cap == 128` and prints it. | `docs/DESIGN_LOGGER.md:82-83`, `:102-103` (v4) | L6 |
| **F14** | **LG2 counts 13 call sites; §5 now has 14 rows.** Row 14 is the soft-limit alarm, and §5 says it is "logged via the `on_state_change` handler, not from there", so it is not a grep for an `LG_` token in `machine_limits.c` - it is a *pair* of facts: `hm_move_to()` captures the refused target, and the handler emits it with `Alarm_SoftLimit` on an alarm transition. LG2's "13 greps, one per row" (`:213`) is stale against the 14-row table (`:158-171`). L12 checks 14 rows and states the shape of row 14; §6.2 records that LG2's count must read 13 tokens + 1 handler pair, or the design drops row 14. **Fixed in v4**: §8 LG2 now reads "13 `LG_` tokens plus row 14's pair ... **14 rows**, not 13" (`:218`). | `docs/DESIGN_LOGGER.md:158-171`, `:218` (v4) | L12 |
| **F15** | **The `/api/hmlog` response cannot both be "an array of plain strings" and "report how many lines it left out".** §2 keeps the shape (`:100-101`) and, in the same paragraph, says "the endpoint reports how many lines it left out" (`:104`). A bare array has nowhere to put a count. L17 pins the array (the stronger, twice-stated constraint) and requires the omitted count in a **response header** (`X-LG-Omitted: <n>`); if review prefers a JSON envelope, L17's shape row and its guard change together. A design that leaves this open ships an endpoint whose contract depends on who reads it. **Resolved in v4** exactly as proposed here: a **bare array** plus a response header **`X-LG-Omitted: n`** (`:107-111`). L17 as written is correct and unchanged. | `docs/DESIGN_LOGGER.md:105-111` (v4) | L17 |
| **F16** | **`/api/log` could not have fitted a 128-line answer into any static buffer - and v4 answers it by streaming.** The arithmetic: a worst-case ring JSON line is `{"t":4294967295,"m":"sdcard","l":"debug","s":"<99 chars>"},` = **148 B**, so a 128-line answer is **18,944 B**; the 6 KB buffer v3 promised held **41** of them, and v3's own "max 96" (`:98`) would have needed 96 x 148 = **14,208 B** - 2.3x the buffer, i.e. invalid JSON for any large `limit`. **Fixed in v4, further than this plan proposed:** the handler now **streams** with `httpd_resp_send_chunk` - a head chunk `{"drops":n,"lines":k,"omitted":o,"cap":128,"run":r,"log":[`, one chunk per line, then `]}` - with **no static JSON buffer and no line cap** (`:98-104`). L5 asserts the handler holds no `char buf[N]` (so it cannot truncate); L6 asserts a `limit=128` read streams all 128 lines with `omitted 0`. | `docs/DESIGN_LOGGER.md:98-104` (v4), `main/ui.c:1337` (the sibling `/api/hmlog` buffer, still 3,072 B) | L5, L6 |

---

## 2. The two measurements that must not be adjectives

### 2.1 "The arguments are not evaluated" - a counter and a controlled buffer

The claim is in the expansion, so the test must **observe an evaluation that would have happened**.
A test that only compares output cannot see it (F8). `tests/test_lg_gate.c` therefore supplies its
own `lg_emit` (so it links against the *pure* table module only, not the firmware `lg.c`), and calls
the macros with arguments that leave a mark:

```c
/* tests/test_lg_gate.c - the gate, observed from the caller's side. */
#include "lg.h"                       /* the macros + lg_enabled/lg_set, no mutex, no fs */

static int  evals, emits;
static char buf[32] = "UNTOUCHED";

static int  arg_int (void)  { evals++; return 42; }
static const char *arg_str (void) { evals++; strcpy(buf, "TOUCHED"); return buf; }

/* the stub the logger would provide in the firmware */
void lg_emit (lg_module_t mod, lg_level_t lvl, const char *fmt, ...)
{ emits++; last_mod = mod; last_lvl = lvl; snprintf(last_text, sizeof last_text, fmt, ...); }
```

The case then asserts, for a module set to `warn` (so `info` and `debug` are **off**):

```
LG_I(LG_MOD_PROBE, "i %d %s", arg_int(), arg_str());
LG_D(LG_MOD_PROBE, "d %d %s", arg_int(), arg_str());
```

| what is observed | before the card (a plain wrapper) | after the card (the `if` gate) |
|---|---|---|
| `evals` | **4** (both calls, both arguments) | **0** |
| `buf` | `"TOUCHED"` | `"UNTOUCHED"` |
| `emits` | 2 | 0 |
| `lg_ring_json(buf)` | two lines | `"[]"` |
| `lg_drops()` | 0 | 0 |

and then, for the same module, that `LG_E`/`LG_W` **do** fire: `emits == 2`, `lg_ring_json` holds
exactly those two lines in order, and a single `LG_D` after `lg_set(probe, 1, LG_LVL_DEBUG)` gives
`emits == 3` and **exactly one** new line with `mod == LG_MOD_PROBE`, `lvl == LG_LVL_DEBUG` and the
formatted text. "Exactly one" is `lines_after - lines_before == 1`, not "at least one".

Three consequences the build must respect for this case to be writable at all, and the plan says so
instead of discovering it later (they are inside the card's own work order, §11 step 1):

1. `lg_enabled()` and the module/level table must live in a **pure** translation unit the host can
   compile (`main/lg_cfg.c` or a `main/lg_level.c`), with no `esp_*`, no FreeRTOS, no littlefs.
   §9 of the design already promises this ("the level filter itself").
2. `lg_emit` must be **declared** in `lg.h` and **defined** in the firmware `lg.c`, so the test can
   provide its own definition and observe the call count. A `static inline lg_emit` in the header
   would make L1 unwritable - it would also make the guard L2's question ("is `lg_emit` guarded?")
   unaskable.
3. The macros must be usable from a test without a mutex, i.e. the gate is `lg_enabled()` and
   nothing else - the lock belongs to `lg_emit` (§1).

The falsification is explicit, so the case cannot be satisfied by a wrapper: with the wrapper macro,
`evals` is 4 and `buf` is `"TOUCHED"`, and L1 prints
`FAIL  gate: a disabled module evaluated 2 arguments (expected 0) - the macro is not a gate`.

### 2.2 Flash and RAM, as bytes against bytes (this build works here - see F1)

Two numbers, one command, one subtraction. The build runs in this container (F1: the packages are
installed, `xtensa-esp32s3-elf-gcc 8.4.0` runs, `.pio/build/dlc32-max/dlc32-max.elf` was relinked by
a real `pio run` at 01:26:43). The baseline is the design's measured build and the case **re-measures
it** rather than trusting it, because a different IDF patch level moves the baseline by more than the
whole 14 KB budget:

```sh
# 1. baseline: the tree WITHOUT the logger (the commit this card starts from), same toolchain
git worktree add /tmp/base HEAD            # or: the pre-change commit checked out
( cd /tmp/base && .venv/bin/pio run -e dlc32-max 2>&1 | tee /tmp/build_base.log )
# 2. the card's tree
.venv/bin/pio run -e dlc32-max 2>&1 | tee /tmp/build_new.log
# 3. the two numbers, from the two log files - pio prints exactly these lines
for f in /tmp/build_base.log /tmp/build_new.log; do
  sed -n 's/^RAM:.*used \([0-9]*\) bytes from \([0-9]*\) bytes.*/RAM \1 of \2/p;
          s/^Flash:.*used \([0-9]*\) bytes from \([0-9]*\) bytes.*/FLASH \1 of \2/p' "$f"
done
```

Expected literal output shape (the design's own baseline, `docs/DESIGN_LOGGER.md:8-9`, and the
`pio run` line that produced it: `SUCCESS ... Took 168.xx seconds`, `RAM 24.0%`, `Flash 77.5%`):

```
RAM 78740 of 327680
FLASH 1422541 of 1835008
```

The case's arithmetic, and its PASS line (numbers printed as measured, bounds from v3's budget table,
`docs/DESIGN_LOGGER.md:195-201`):

```
delta_flash = new_flash - 1422541     PASS when 0 < delta_flash <= 14336    (~14 KB)
delta_ram   = new_ram   -   78740     PASS when 0 < delta_ram   <= 16908    (14,336 + 2,372 + 200)
```

```
MEASURED flash 1434977 of 1835008 B (78.2%), delta +12436 of the design's 14336
MEASURED RAM 94880 of 327680 B (29.0%), delta +16140 of the design's 16908
PASS  budget: the logger costs 12436 B flash and 16140 B RAM, both at or under the design's numbers
```

  (the pair above is illustrative of the *format*: the case prints the measured pair and asserts
  `0 < delta_flash <= 14336` and `0 < delta_ram <= 16908`, so a run that measures 16,909 fails.)

A delta **below** the design's is also a finding worth printing (`delta 6200 B, design 14336 - the
design's estimate was high`), never a pass by itself: a logger that costs 6 KB may be missing
content, which L12 catches. A delta of 0 fails: it means the logger is not in the image.

The same command pair with `LOG_MAX_LEVEL=0` is L15's second number:

```sh
PLATFORMIO_BUILD_FLAGS=-DLOG_MAX_LEVEL=0 .venv/bin/pio run -e dlc32-max 2>&1 | tee /tmp/build_l0.log
delta = flash(default) - flash(L0)     PASS when delta >= 11000      (~11 KB of strings, §7)
```

Two operational facts the tester must expect, both from `platformio.ini`:

- the build's `pre:` scripts rewrite `main/app_assets.h` (`scripts/gen_assets.py`) and
  `main/build_stamp.h` (`scripts/build_stamp.py`); those two generated files will differ after every
  build and are not part of this card's diff (`platformio.ini:368-372`);
- `.venv/bin/pio pkg list -e dlc32-max` prints `No packages` even when the build has everything it
  needs (F1). The evidence for "the toolchain works" is a `pio run` that links, not `pkg list`.

The parts of the same budget that need no toolchain at all are host cases with `sizeof`, and they are
worth having precisely because they cannot be renegotiated:

```
PASS  size: sizeof(lg_line_t) 112 B, LG_RING_LINES 128 -> 14336 B static (design 14336)
PASS  size: sizeof(lg_record_t) 1348 B, 81 points of 16 B + 52 B header (design ~1348)
PASS  size: the emit local is 108 B, no /api/log static buffer at all (it streams), the /api/hmlog buffer 3072 B
PASS  size: the /api/hmlog worst case is 24 x 103 = 2472 B <= 3072 B (600 B margin)
```

---

## 3. Summary table

`class`: **H** host, **G** guard, **B** browser mock, **F** firmware build (`pio run`, measured),
**bench** (NOT RUN here). A case may be two classes; both halves must run.

| id | class | proves (DONE-WHEN / design §) | input | expected | how | PASS (literal) |
|---|---|---|---|---|---|---|
| L1 | H | the gate: disabled formats **nothing**, enabled emits **exactly one** line (§1, LG8) | a `warn` module; `LG_I`/`LG_D` with `arg_int()`/`arg_str()` that leave marks; then `LG_E`/`LG_W`; then `lg_set(…, debug)` | `evals 0`, `buf "UNTOUCHED"`, `emits 0`, ring `"[]"`; then `emits 2` + 2 lines; then exactly 1 more line | host | `PASS  gate: a disabled module evaluated 0 of 4 arguments (buffer UNTOUCHED, 0 lg_emit calls, ring "[]")` |
| L2 | G | the macro expansion **is** the gate: `if(LG_IS_ON(…)) lg_emit(…)`, never a bare wrapper; `LOG_MAX_LEVEL` wraps the four macros (LG8, §7) | `main/lg.h` | 4 macros, 4 `if`s, 0 `lg_emit` outside an `if`; `LOG_MAX_LEVEL` default 4 and each of `LG_I`/`LG_D` inside an `#if` | guard | `GUARD ok    the gate macros expand to an if that guards lg_emit (4 macros, 4 ifs, 0 bare lg_emit)` |
| L3 | H | per-module level changes take effect **at runtime**, threshold semantics, off beats level (§3, API) | `lg_set(mod, on, lvl)` over 9 modules × 4 levels × {on, off} | 72 answers, `err<=warn<=info<=debug`, off = all four false, applied on the next `LG_IS_ON` | host | `PASS  levels: lg_set(probe,1,warn) is true for err+warn and false for info+debug on the next call (36/36 combinations)` |
| L4 | H | the level survives a reboot **at the storage layer**: format→parse round trip, defaults, version mismatch, absent, truncated (§3) | 9 `(on,lvl)` pairs; `{"v":2,…}`; no file; a 7-entry array | round trip 0 differing; defaults err+warn on / info+debug off (36/36); v2 and a truncated array -> `false` and the caller keeps defaults | host | `PASS  cfg: format->parse keeps all 9 on/level pairs and the text is {"v":1,"mods":[…9…]} (128 B)` |
| L5 | G | the change is **reachable and persistent**: routes exist, one codec, one path, the route budget holds, and the reader **streams instead of buffering** (LG4, LG9, F2, F9, F16) | `routes[]`, the `/api/log` handler **body**, `lg_cfg_parse/format` sites, `max_uri_handlers` | 4 new handlers, 46+4 = 50 of 52; exactly 2 codec call sites; 1 path definition; 0 `char buf[N]` in the `/api/log` handler (it streams, so it cannot truncate) | guard | `GUARD ok    the /api/log handler holds no static JSON buffer and streams (0 char buf[N], httpd_resp_send_chunk present), so no limit can truncate it` |
| L6 | H | the ring: bounded at 128, oldest dropped first, drop count exposed, a burst larger than the ring never loses the count, a 9×9 run at info does **not** wrap and at debug it does (§2, F10, F13, F16) | pushes `1..129`, then `1..10000`, then 4 more; an 86-line and a 167-line run; filters; limit=128 | kept 128 (9873..10000), `drops 9872` -> `9876`; 86 lines -> 0 drops, 167 -> 39; a `limit=128` read streams all 128 lines, valid JSON, `omitted 0` | host | `PASS  ring: 10000 lines -> kept 128 (9873..10000), drops 9872, order intact, drops unchanged by a read` |
| L7 | G | the ring costs no heap and blocks no one: static array of `LG_RING_LINES`, no `malloc`/`free`, the lock covers one `memcpy` and no file/report work, `drops` only increments (LG3) | `main/lg*.c` | 0 `malloc`/`free`; 1 lock/unlock pair; 0 `vfs_`/`report_message` inside it; 1 `++` on the drop counter, 0 resets | guard | `GUARD ok    the ring is a static array of LG_RING_LINES and the logger contains no malloc/free (128 lines, 0 malloc, 0 free)` |
| L8 | H | timestamps are monotonic and taken at **write** time; the run id is stable within a run, changes between runs, never wraps to 0 (F7) | a fake clock stepping 1000,1001,…; `lg_run_begin()` twice; a run id of 65535 | strictly increasing ts, `min step 1 ms`; 128 lines carry one id; the next run is `+1`; `65535 -> 1` | host | `PASS  run: 65535 wraps to 1, never 0 (0 means "no run"); 128 lines of a run carry one id, the next run differs` |
| L9 | G | the ts is taken inside `lg_emit` at write time, not at read/flush; `lg_run_begin()` is called at the run's entry (row 1) | `main/lg.c`, the reader, `main/lg_ring.c`, `hm_start_probe` | exactly 1 `esp_timer_get_time()` (÷1000) in `lg.c`, inside `lg_emit`; 0 in the readers; 0 in `lg_ring.c`; 1 `lg_run_begin()` call | guard | `GUARD ok    the timestamp is taken at write time inside lg_emit (1 esp_timer_get_time/1000 in lg.c, 0 in the readers, 0 in lg_ring.c)` |
| L10 | H | the flight record holds the **largest legal grid**: 81 points, 1,348 B, `uint32` durations, magic/version = "no usable record", JSON numbers only (F6, §4) | a 9×9 record: 81 points, dwells 70,000 ms, `ms_total 180000`, ref -90.958, floor -91.158; then magic `"HMR2"`; version 2 | 0 fields differ over 81 points; 1,348 B; a 70,000 ms dwell survives (not 4,464); both mismatches -> false | host | `PASS  record: 81 points encode->decode differ in 0 fields, 1348 B, a 70000 ms per-point dwell survives` |
| L11 | G | the record is written on **success and on failure**, to one path, and its fields come from the run (LG5, rows 5/9/14, §4) | both exits of `hm_start_probe`, the assignment block, the path expression | 2 `lg_record_write()` calls (the ready return and `failed:`); 1 path definition; ref/floor/count/n/ms/alarm from the run's variables; 0 literals | guard | `GUARD ok    lg_record_write() is called from both exits of hm_start_probe (2 calls: the ready return and the failed: path)` |
| L12 | G | all **14** call sites exist **and fire on a real path**, including the five the card names and v3's row 14; operator messages are not replaced (LG2, LG6, F12, F14) | the 14 rows of §5, the handler `lg_init` installs, the `hm_report_msg` count | 14/14 in the named function, not in a comment, not under `#if 0`, not after the last `return`/`goto failed`; row 14 = target captured at `hm_move_to` + handler alarm line; `report_message` 6 and `hm_report_msg(` 19 or more | guard | `GUARD ok    14/14 call sites present and reachable, incl. reference probe, probe point, both clamps, sequence step, state change, soft-limit alarm` |
| L13 | G | the hot path stays clean: no `LG_`/`lg_emit` in `stepper.c` at all, in `st_prep_buffer`, in any `ISR_FUNC` body, in `plan_buffer_line`, or in `limits_soft_check` (LG1, §6, row 14) | `main/grbl/stepper.c`, `planner.c`, `machine_limits.c`, `main/grbl/*.c` | 0 hits in all five places; 2 `ISR_FUNC` bodies checked | guard | `GUARD ok    no LG_/lg_emit token in main/grbl/stepper.c (0 hits), st_prep_buffer (0), 2 ISR_FUNC bodies (0), plan_buffer_line (0), limits_soft_check (0)` |
| L14 | H | `LOG_MAX_LEVEL=0` strips the info+debug **strings**, as a number, without a board: the same TU compiled at 4, 2 and 0 | one TU with one `LG_E/W/I/D` each, marker strings | 2 info/debug literals at 4 -> 0 at 0; warn+err kept at 2; rodata bytes printed for all three | host | `PASS  LOG_MAX_LEVEL: info+debug literals 2 at level 4, 1 at 2, 0 at 0 (rodata <r4> B / <r2> B / <r0> B, r0 < r2 < r4)` |
| L15 | F | the storage budget and the `L0` flash saving, in bytes against 1,422,541 / 78,740 (§7) | `.venv/bin/pio run -e dlc32-max` on the pre-change tree and on this tree, then with `-DLOG_MAX_LEVEL=0` | flash delta ≤ 14,336, RAM delta ≤ 16,908; `L0` saves ≥ 11,000 B | build | `MEASURED flash 1434977 (delta +12436 of 14336) RAM 94880 (delta +16140 of 16908)` |
| L16 | B | the page: a Logging card with one row per module, the drop count and ring usage in its header, a level change that posts, and "Copy debug bundle" -> file (§3, §2) | `scripts/lib/mock-controller.mjs` serving `/api/log?cfg=1`, `/api/log` POST, `/api/log/bundle`, plus the real page | 9 rows; header `3 dropped, 12 of 128`; one POST body `{"id":"probe","on":1,"lvl":4}`; bundle then `GET /api/file?path=/hm/bundle.json` | wizard, sweep | `PASS  log card: toggling probe posts {"id":"probe","on":1,"lvl":4} and the row shows debug` |
| L17 | H+G | `/api/hmlog` keeps **exactly** today's shape, caps at `LG_HMLOG_MAX` = 24 and its worst case fits 3,072 B (LG4, LG7, LG9, F3, F15) | the pure alias over a full 128-line ring of maximal lines; `main/ui.c`'s handler and `ui_rb` | array of plain strings, PROBE+HMRUN only, 24 lines / 2,472 B ≤ 3,072 B, omitted count in a header; handler still calls the alias; `ui_rb` untouched | host, guard | `PASS  hmlog: 128 maximal lines -> 24 returned, 2472 B, valid JSON, 104 omitted in X-LG-Omitted` |
| L18 | all | nothing above ran against a broken tree, and the new cases are **in** the two entry points | the tree after the build | host green, `GUARD 33 ok, 0 failed`, walkthrough, sweep | all | `GUARD 33 ok, 0 failed` … `ALL TESTS PASSED` |
| L19 | bench | the physical half: the config survives a real reboot, a real burst does not block a run, the record is readable after a reset, the bundle downloads, `/api/hmlog` of a real run | board on the LAN | see L19 | bench (**NOT RUN**) | `NOT RUN - no controller on the LAN` |

---

## 4. Per-case detail

### L1 - the gate: a disabled line evaluates nothing; an enabled one emits exactly one line

- **Proves:** the DONE-WHEN bullet that the whole feature's cost model rests on (§1: "when the
  level is off, `fmt` and all arguments are unevaluated - no `vsnprintf`, no `(double)`
  conversions, no subtraction of machine positions"). Observed from the caller's side: a counter
  that would be incremented is not, a buffer that would be written still reads `UNTOUCHED`, and the
  emit counter does not move. Also that the enabled path emits **one** line, with the module, the
  level and the formatted text.
- **Input:** `tests/test_lg_gate.c` (new, on the host), compiled against the pure table module only
  (`main/lg_cfg.c` or `main/lg_level.c`, design §9) with its own `lg_emit` stub - see §2.1 for the
  file's shape and the reasoning. Concretely: `lg_set(LG_MOD_PROBE, 1, LG_LVL_WARN)`, then
  `LG_I`/`LG_D` with `arg_int()`/`arg_str()` arguments; then `LG_E`/`LG_W`; then
  `lg_set(LG_MOD_PROBE, 1, LG_LVL_DEBUG)` and one `LG_D`; then `lg_set(LG_MOD_PROBE, 0, LG_LVL_DEBUG)`
  and one more of each.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  gate: a disabled module evaluated 0 of 4 arguments (buffer UNTOUCHED, 0 lg_emit calls, ring "[]")
PASS  gate: a disabled module leaves the ring and the drop count alone (ring "[]", drops 0)
PASS  gate: err and warn still fire on a warn module (2 lg_emit calls, 2 lines, mod probe)
PASS  gate: one enabled debug line emits exactly one line (1 call, 1 line, lvl 4, text "d 42 TOUCHED")
PASS  gate: off beats the level - lg_set(probe,0,debug) silences err/warn/info/debug (0 calls)
```

- **Pre-fix verdict:** **fails** - `main/lg.h` does not exist (`ls main/lg*` -> nothing), so the file
  does not compile. Its *behaviour* is also the one this tree has no equivalent of: the plugin's
  `hm_log()` (`main/heightmap_plugin.c:95`) formats unconditionally into `hm_ring_logv`, i.e. today
  every argument of every line is always evaluated - the exact cost F8 describes.
- **Deliberate failure:** with the wrapper macro of F8 this case prints
  `FAIL  gate: a disabled module evaluated 2 arguments (expected 0)`, which is the reason it exists.
- **Does not prove:** that a *real* disabled call site in the firmware is cheap - that is L12 (the
  sites exist) plus the design's argument that they are operation boundaries; nor that `vsnprintf`
  is never linked (L14/L15 cover size, not the call).

### L2 - the expansion is the gate (LG8), and `LOG_MAX_LEVEL` wraps it

- **Proves:** the source-level half of L1's behaviour, so a build cannot pass L1 by accident and then
  wrap a macro in a helper that evaluates its arguments. Plus `LOG_MAX_LEVEL` being a wrapper around
  the definitions (§7) rather than a runtime `if`.
- **Input:** `main/lg.h`. For each of `LG_E/W/I/D`: the macro body must contain `if(` **and**
  `lg_emit(` inside it, and `lg_emit` must not appear as the whole body. `LG_I` and `LG_D` must be
  inside an `#if LOG_MAX_LEVEL >= 3` / `>= 4` block, `LOG_MAX_LEVEL` must default to 4 (`#ifndef`),
  and the header must not define `lg_emit` as `static inline`.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    the gate macros expand to an if that guards lg_emit (4 macros, 4 ifs, 0 bare lg_emit)
GUARD ok    LOG_MAX_LEVEL wraps the four macro definitions (default 4, LG_I under >=3, LG_D under >=4, 0 inline lg_emit)
```
  Failure lines:
  `GUARD FAIL  LG_D expands to a bare lg_emit call - the arguments are evaluated when the line is off`
  `GUARD FAIL  LOG_MAX_LEVEL is not wrapping LG_I/LG_D (found: 4 unwrapped definitions)`
- **Pre-fix verdict:** **fails** - `main/lg.h` is absent; 0 hits of `LOG_MAX_LEVEL` in the tree.
- **Does not prove:** that a caller *used* the macro (L12) or that formatting is cheap when enabled.

### L3 - a level change takes effect at runtime, as a threshold

- **Proves:** §3's "per-module level changes take effect at runtime, no reboot". The API is
  `lg_set(mod, on, lvl)` and `lg_enabled(mod, lvl)` is "one array load + one compare" (§1), so the
  case drives the pair directly: after a set, the next `lg_enabled` for that module reflects it, for
  every module and every level, with threshold semantics (a `warn` module still reports `err`).
- **Input:** a loop over `LG_MOD_PROBE .. LG_MOD_SDCARD` (9) × `LG_LVL_ERR..LG_LVL_DEBUG` (4) ×
  `{on, off}` = 72 pairs, with the expected answer computed from the rule, not from the code:
  `on && lvl <= set_lvl`, and `false` for every level when `on == 0`. Plus the module identity: the
  9 enum values are 0..8 (`LG_MOD_COUNT`), so the file's bit position is the module and a
  format/parse round trip cannot renumber them.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  levels: 72 (module, enable, level) combinations give the threshold answer (on && level <= set)
PASS  levels: lg_set(probe,1,warn) answers true for err+warn and false for info+debug on the next call
PASS  levels: off beats the level - lg_set(probe,0,debug) answers false for all four levels
PASS  levels: 9 modules keep their identity (LG_MOD_COUNT 9, probe 0 .. sdcard 8) through set and enable
```
- **Pre-fix verdict:** **fails** - no `lg_set`, no `lg_enabled`.
- **Does not prove:** that a *caller* was compiled after the change - C has no such thing; the gate is
  a runtime read by design (§1), which L1 observes at the caller's side.

### L4 - the config survives a reboot, at the storage layer

- **Proves:** §3's persistence, at the only layer the host can see (F5): the exact bytes the encoder
  produces, the parser reading them back, the defaults, and a fail-closed answer for a file that is
  absent, version-mismatched or short. This is what makes "survive a reboot" a *testable* claim
  rather than a hope: same bytes in, same table out.
- **Input:** `lg_cfg_parse(const char *text, lg_cfg_t *out)` and `lg_cfg_format(const lg_cfg_t *, char *buf, size_t)`:
  1. the default table -> format -> parse: 9 pairs, 0 differing;
  2. the formatted text is exactly `{"v":1,"mods":[{"on":1,"lvl":2},…]}` with 9 entries in **enum
     order** (bytes, and a length ≤ 256);
  3. `{"v":2,"mods":[…9…]}` -> `false` (version mismatch) and `out` untouched;
  4. `""` / `NULL` -> `false` (absent);
  5. a 7-entry `mods` array -> `false`, whole, not half applied (a half-applied file is a per-module
     level nobody set);
  6. a table with `probe` off/warn, `hmrun` on/debug -> round trip keeps exactly those two edits.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  cfg: defaults are err+warn on, info+debug off for all 9 modules (36/36 fields)
PASS  cfg: format->parse keeps every (on, level) pair (9 modules, 0 differing) after 2 edits
PASS  cfg: the stored text is {"v":1,"mods":[…9 entries in enum order…]} (128 B, <= 256)
PASS  cfg: a version-mismatched file parses to false and the caller keeps the defaults (v 2)
PASS  cfg: an absent file and a 7-of-9 mods array are both rejected whole, not half applied
```
- **Pre-fix verdict:** **fails** - no config module, and no file of this shape exists anywhere in the
  tree (the only persisted settings are the core's `settings_t` blob, which D3 explicitly refuses to
  extend).
- **Does not prove:** that littlefs actually kept the bytes across a reset (L19), or that the path is
  the one littlefs can open (L5).
- **Build note (F2):** the case asserts on the codec's text, not on a path, precisely so that a wrong
  path fails in L5's guard rather than being hidden inside a "round trip" that never touched a disk.

### L5 - the change is reachable, one codec, one path, and the reader cannot truncate (guard)

- **Proves:** the endpoint half of the level requirement - without it, L3/L4 are a library nobody
  calls. Four routes present, exactly one place that encodes and one that decodes (so the boot read
  and the POST can never disagree about the file format), the path prefix littlefs requires, the
  route table's budget arithmetic (F9), the logger's `lg_set` wiring, and - the number F16 produced -
  that the `/api/log` handler **holds no static JSON buffer at all**: it streams, so there is no
  buffer for a large `limit` to overflow and no cap to explain away (v4).
- **Input:** `routes[]` in `main/ui.c`, the `ui_log_handler` (GET+POST) **and its body**, the bundle
  handler, the `ui_hmrun_handler`, `lg_init()`, `config.max_uri_handlers`, and the handler bodies'
  local declarations (`char buf[...]`).
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    /api/log GET+POST, /api/log/bundle POST and /api/hmrun GET are in the route table (4 handlers, 46+4 = 50 of max_uri_handlers 52)
GUARD ok    one config codec: lg_cfg_parse and lg_cfg_format are called from exactly 2 sites (lg_init, the POST handler)
GUARD ok    the config path is LITTLEFS_MOUNT_DIR "/cfg/log.json" (1 definition, 0 bare "/cfg/" literals)
GUARD ok    the /api/log handler holds no static JSON buffer and streams (0 char buf[N], 3 httpd_resp_send_chunk sites: head, per line, tail), so no limit can truncate it
GUARD ok    the POST handler applies the change it persists (1 lg_set( in the handler, 1 per module in lg_init's loop)
```
  Failure lines:
  `GUARD FAIL  the route table has 4 new handlers and only 2 free slots (46 + 4 > 52) - raise max_uri_handlers or merge a route`
  `GUARD FAIL  the config file is opened from 2 different format strings (lg_init and the POST handler disagree)`
  `GUARD FAIL  the /api/log handler keeps a static char buf[N] - a 128-line worst-case answer is 18944 B and the buffer truncates it (stream it, or make the cap a constant the reader can see)`
- **Pre-fix verdict:** **fails** on all five: no `/api/log`, no `/api/log/bundle`, no `/api/hmrun`
  in `routes[]`; nothing reads a config file; and there is no log reader at all, so there is no
  streaming handler to inspect (the only static JSON buffer in the tree today is the sibling
  `/api/hmlog` handler's 3,072 B, `main/ui.c:1337`).
- **Does not prove:** that a real reader's response parses on a browser - that is L16 (the page) and
  L19 (a real controller); nor that the JSON writer escapes a `"` inside a log line (a log line is a
  printf format, but `%s` arguments can carry one: see L6's escaping row).

### L6 - the ring: bounded at 128, drop-oldest, a count a read cannot hide

- **Proves:** §2 and the DONE-WHEN ring bullet, as numbers: 128 slots, the oldest line leaves first,
  `lg_drops()` counts exactly what was overwritten, a burst three orders of magnitude larger than the
  ring loses no count, a read does not reset it (F10), the reported `cap` is the ring the writer owns
  (F13), a full read streams without loss or truncation (F16), and - the design's own
  sizing argument, `:86-91` - **a 9×9 run at `info` does not wrap and at `debug` it does**.
- **Input:** the pure ring (`main/lg_ring.c`): push `seq 1..129`; then clear and push `1..10000`; then
  read and push 4 more; then a run-shaped sequence of 86 lines (5 header + 81 `pt`) and of 167 (adds
  81 `pt` probe lines), at the design's own volume; then the filters and a `limit=128` read, taken as
  the chunks the handler would send; then a line containing a `"` and a `\` to pin the escaping.
  Lines are `"L%05u"` so order is checkable by name, as in the existing test.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  ring: the 129th line pushes out the oldest (first 2, last 129, 128 lines)
PASS  ring: 10000 lines -> kept 128 (9873..10000), drops 9872, order intact, drops unchanged by a read
PASS  ring: 4 more lines -> drops 9876 (monotone; nothing in the reader clears it)
PASS  ring: a 9x9 run at info (86 lines) wraps nothing (drops 0, 86 of 128); at debug (167) it drops 39 and says so
PASS  ring: the JSON reports cap 128 (= LG_RING_LINES) and drops 9876, not cap 96
PASS  ring: a limit=128 read streams all 128 lines and the assembled JSON is valid, omitted 0 (128 line chunks, ends with ']')
PASS  ring: a line containing " and \ is escaped, so the JSON still parses (0 unescaped quotes inside a string)
PASS  truncate: a 240-byte line is stored as 99 bytes plus '~', never an overrun
PASS  size: sizeof(lg_line_t) 112 B, 128 lines static 14336 B (no heap)
```
- **Pre-fix verdict:** **fails, except two rows that are regression pins on today's ring**: the
  oldest-first/order property and the truncation property **already hold** in `main/hm_ring.c` and are
  asserted by `tests/test_hm_ring.c:68-90,99-102`. They are pins, and the failing case in this plan
  that names the difference is L6's burst row (no drop counter exists today at all: `grep -c drops
  main/hm_ring.c` = 0) and L1 (no gate). A case that only re-tested order would pass today and would
  be a bad case - which is why the burst, the drop count, the 9×9 sizing and the streamed read are
  the case.
- **Does not prove:** that a real 128-line ring cannot block a producer on a lock - that is L7 (no
  blocking primitive in the pure module) and L19 (a real run with a reader attached).
- **Note on the numbers:** 10,000 - 128 = **9,872** and 167 - 128 = **39** are arithmetic on the
  design's constants, so a build that changes `LG_RING_LINES` fails this case instead of silently
  changing the claim. The `limit=128` row has no arithmetic to get wrong any more: with the streamed
  handler (v4) every requested line is sent, so `omitted` is `0` unless the request exceeds the ring.

### L7 - no heap, and the lock covers one memcpy (LG3)

- **Proves:** the two properties the design states as *facts* rather than hopes: the ring is a static
  array (§2: "no heap"), and `lg_emit` "takes the ring mutex for one `memcpy` and releases it" with
  "no file access, no allocation, no `report_message()` inside the mutex" (§1). Together with F10's
  monotone counter.
- **Input:** `main/lg.h`, `main/lg.c`, `main/lg_ring.c`, `main/lg_cfg.c`, `main/lg_record.c`
  (comments stripped before counting, because the design's own comments name `malloc` and
  `report_message` on purpose).
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    the ring is a static array of LG_RING_LINES and the logger contains no malloc/free (128 lines, 0 malloc, 0 free)
GUARD ok    lg_emit holds the mutex for one memcpy and does no file or report work inside it (1 lock, 1 memcpy, 0 vfs_/log_write/report_message)
GUARD ok    the drop counter is only ever incremented (1 ++ on the counter, 0 assignments to 0)
```
- **Pre-fix verdict:** **fails** as written (the files are absent, so the guard reports them
  missing), while the *property* "no malloc/free in the ring" is already true of `main/hm_ring.c`
  today - a pin, not evidence. The failing case that this guard is written for is L6's burst (a ring
  that grew with the burst would need the heap) and L1 (the format happens off the lock).
- **Does not prove:** that the mutex is never held across a long format - the ordering is a source
  fact and is asserted; the *duration* is a bench question (L19).

### L8 - the run id and the timestamp

- **Proves:** the DONE-WHEN bullet "timestamps are monotonic and taken at write time; run id changes
  between runs and is stable within one", plus the run-id wrap F7 and the timestamp's documented
  4-byte/49.7-day horizon (§2 `:95-97`, asserted as a `sizeof`, not as a hope).
- **Input:** the pure ring written through the emit path with a **fake clock**: lines 1..128 pushed at
  ts 1000..1127 while `lg_run_id()` is 7; then `lg_run_begin()` and three more; then a run begun with
  the counter at 65535. The clock is injected by pushing a `lg_line_t` through the ring's append (the
  ring stores the ts it is given; the firmware's `lg_emit` reads `esp_timer_get_time()/1000`, which is
  L9's guard).
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  ts: 128 lines pushed with a clock stepping 1 ms come back strictly increasing (min step 1, no pair out of order)
PASS  ts: the ring stores the timestamp it was given at push time (line 3 carries 1002, not the read time)
PASS  ts: the field is 4 B (uint32 ms since boot) - the documented 49.7-day horizon, not a 64-bit field
PASS  run: 128 lines of a run carry one id and the next run's lines carry the next id (7, then 8)
PASS  run: 65535 wraps to 1, never 0 (0 means "no run")
```
- **Pre-fix verdict:** **fails** - there is no run id and no timestamp anywhere in the current ring
  (`main/hm_ring.c` stores a bare string, so there is no field to be 4 B).
- **Does not prove:** that the firmware's clock is monotonic across a deep sleep or an SNTP step -
  `esp_timer_get_time()` is monotonic by contract; nor that a real run never spans the 49.7-day wrap
  (the design says it cannot; L19 sees a real run's timestamps).
- **New number from v3:** `sizeof(lg_line_t) == 112` implies `ts_ms` is 4 B, not 8 - a build that
  "fixes" the wrap with a `uint64_t` grows the ring by 512 B and fails L6's size row and L15's RAM
  delta, which is the design's stated intent (`:95-97`).

### L9 - the timestamp is taken at write time, in one place (guard)

- **Proves:** the half of L8 a host test cannot see: the firmware's writer reads the clock, the
  readers do not, and the run id is begun at the run's entry rather than on demand.
- **Input:** `main/lg.c`, `main/lg_ring.c`, and `hm_start_probe()`'s entry (the §5 row-1 site).
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    the timestamp is taken at write time inside lg_emit (1 esp_timer_get_time()/1000 in lg.c, 0 in the readers, 0 in lg_ring.c)
GUARD ok    lg_run_begin() is called once, at hm_start_probe's entry (row 1 site, 1 call)
```
- **Pre-fix verdict:** **fails** - no `esp_timer_get_time` in a logger (the only users in the tree are
  `driver.c`'s delay/millis, `:898`, `:900`, `:2753`).
- **Does not prove:** the *value* of a timestamp against a wall clock - `esp_timer_get_time()` is
  microseconds since boot, by definition not a wall clock; the record's `ms_total` is a duration and
  L10 covers it.

### L10 - the flight record: 81 points, 1,348 B, `uint32` durations

- **Proves:** §4's "the artifact that makes a bad run explainable from a shipped image", at v3's
  sizes: the record holds the **largest legal grid** (81 points, `pt[HEIGHTMAP_MAX_GRID *
  HEIGHTMAP_MAX_GRID]`), every field round-trips, a wrong magic or version is "no usable record"
  rather than an error, the JSON is numbers only, and the file's size is a pinned number (F6).
- **Input:** `lg_record_pack/unpack` and `lg_record_json` (pure): a 9×9 record - `n = 9`, `count = 81`,
  `x0 -1.0`, `y0 -2.0`, `step 12.5`, `z0_mz -90.958`, `ref_mz -90.958`, `floor_mz -91.158`,
  `travel 3.0`, `depth 0.2`, `ms_total 180000` (three minutes), `failed 0`, `alarm 0`,
  `probe_result 0`, and per-point dwells of **70,000 ms** (deliberately > 65,535: a `uint16` field
  would truncate it to 4,464, so the row proves v3's widening); then magic `"HMR2"`; then
  `version 2`; and the JSON of the first record.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  record: 81 points encode->decode differ in 0 fields, 1348 B, one write
PASS  record: a 70000 ms per-point dwell survives (70000, not 4464) and ms_total 180000 survives
PASS  record: sizeof(lg_record_t) is 1348 B (81 x 16 + 52) and pt[80] is the last legal point
PASS  record: magic "HMR2" and version 2 are "no usable record" (false), not an error (-1 or abort)
PASS  record: /api/hmrun JSON is numbers only (12 keys, 0 quote characters inside the object)
```
- **Pre-fix verdict:** **fails** - no record type exists; today's equivalent is 24 log strings with no
  structure (`main/hm_ring.c`), which is exactly what §4 says is not enough. And the "81 points"
  half cannot be satisfied by v1's 25-point design: a build that keeps `pt[25]` passes a 5×5 test and
  fails this one at `pt[80]`.
- **Does not prove:** that the values written are the run's real values - that is L11 (which variables
  feed the fields) plus the run itself (L19). Nor that the 1,348 B file survives a reset (L19).
- **Format note (F6):** the struct is stored raw, so its size **is** the format. A build that adds a
  field must bump `version` and L10's size row changes with it; the plan pins both so the bump cannot
  be silent.

### L11 - written on success **and** on failure, from the run's own numbers (LG5)

- **Proves:** the half of the flight-record bullet that only the source can show: two exits, one
  path, and fields fed by the run rather than by literals or by the console.
- **Input:** `hm_start_probe()` (`main/heightmap_plugin.c:560`) - its ready return at `:794-799` and
  the `failed:` label at `:801`; the record fill block; the path definition.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    lg_record_write() is called from both exits of hm_start_probe (2 calls: the ready return and the failed: path)
GUARD ok    the record file is LITTLEFS_MOUNT_DIR "/hm/last_run.bin" (1 definition, 0 other writers of that path)
GUARD ok    the fields come from the run: n, count from the live map, ref/floor from hm_ref_mz/hm_floor_mz, travel/depth from the constants (0 literals)
GUARD ok    every exit that sets why= also sets the record's failure code (8 assignments, 10 reason strings, 1 mapping, 0 unmapped)
GUARD ok    alarm is sys.alarm read under STATE_ALARM, the expression main/ui.c:314 uses (1 site, 0 gc_get_offset)
GUARD ok    the per-point touch_mz/dev/ms come from the measured machine_z and hm_ref_mz (0 literals, dev = touch - ref)
```
- **Pre-fix verdict:** **fails** on all six: no record, no file, no second write, no alarm read, no
  per-point capture, and the failure path's own evidence today is a formatted string
  (`hm_log("failed: %s after %u/%u")`).
- **Does not prove:** that a *reset* can still read the file (L19) or that the numbers are right for a
  given physical run (L19). The 8-assignment / 10-string count is a number the guard computes from the
  `why =` assignments, so adding a reason without a code fails the guard rather than silently
  recording "failed: unknown".
- **Row 14 lands here too:** the soft-limit alarm's target is captured in `hm_move_to` and written by
  the handler into `alarm` plus the refused target; L12 pins the capture and the emission, this case
  pins that the record's `alarm` field is that value.

### L12 - the fourteen call sites, and that each one can actually run (LG2, LG6)

- **Proves:** §5's own words - "plumbing without content was the previous card's failure" - as **14**
  rows (v3 adds row 14) **plus** a reachability check, because an `LG_I` inside `#if 0`, in a comment,
  or after the function's last `return` satisfies a grep and fires on no run. The card names five:
  the reference probe, a probe point, both clamps, a sequence step, a state change. Row 14 is the
  sixth shape and the one the design corrects explicitly: a soft-limit violation is **not** a clamp,
  it is an `Alarm_SoftLimit` that aborts the run (`machine_limits.c:628-660`), so it is logged from
  the state handler carrying the refused target (F14).
- **Input:** the 14 rows of §5, each pinned to its function and its module/level; plus
  `grbl.on_state_change`, the target capture, and `hm_report_msg`'s count.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    14/14 call sites present: hm_start_probe entry/ref/point/end, hm_set_reference, hm_probe_z, hm_move_to, hm_move_up, hm_mc_line, ui_seq_start, ui_seq_commit, the state handler, the ui endpoints
GUARD ok    each site is inside the function §5 names, outside comments and #if 0, and before the function's last return/goto failed (0 unreachable)
GUARD ok    the named five are present with their module and level: reference probe (PROBE info), a probe point (HMRUN info), both clamps (MOTION warn), a sequence step (SEQ info), a state change (MOTION info/warn)
GUARD ok    row 14: hm_move_to captures the refused target once (1 assignment) and the state handler emits it with Alarm_SoftLimit (1 site, 0 LG_ tokens in machine_limits.c)
GUARD ok    grbl.on_state_change is installed by lg_init (1 assignment) and reads sys.alarm only under STATE_ALARM
GUARD ok    report_message still carries the operator messages (report_message 6, hm_report_msg( 19 - neither drops)
```
- **Pre-fix verdict:** **fails** on the first five rows (0 `LG_` tokens in the tree) and **passes the
  last as a pin** - `report_message` 6 / `hm_report_msg(` 19 today. Failing cases it sits next to:
  L1 (no macros), its own five greps, and L11 (a failure with no record). The pin is the guard that
  stops a build from replacing operator messages with log lines.
- **Does not prove:** that a line's *content* is useful or its level right for an operator - that is
  review of the log lines themselves; nor that a site fires on a real run (L19). It does prove each
  site is on a path a call can reach, which is the card's wording.
- **Build note (F12/F14):** the handler's `sys.alarm` must be read under the `STATE_ALARM` test, and
  row 14 must **not** add an `LG_` call inside `limits_soft_check()` - that function is called from
  `mc_line()` per planned move (`motion_control.c:100`), so a line there is a per-move log, which §5
  and §6 forbid. L13 checks the absence.

### L13 - the hot path stays clean (LG1)

- **Proves:** §6's forbidden list, by name: `st_prep_buffer()`, every `ISR_FUNC(...)` body in
  `main/grbl/stepper.c`, and `plan_buffer_line()` - "enforced, not trusted" - **plus** the one v3
  adds by implication, `limits_soft_check()`, which runs per planned move from `mc_line()` and is
  therefore exactly the place the soft-limit line must not live (row 14).
- **Input:** `main/grbl/stepper.c` (whole file), its two `ISR_FUNC` bodies (`:255`, `:466`),
  `main/grbl/planner.c`'s `plan_buffer_line` (`:399`), `main/grbl/machine_limits.c`'s
  `limits_soft_check` (`:628`), and `main/grbl/*.c` for the general case.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    no LG_/lg_emit token in main/grbl/stepper.c (0 hits)
GUARD ok    no LG_/lg_emit in st_prep_buffer (0) and no ISR_FUNC body carries one (2 bodies, 0)
GUARD ok    no LG_/lg_emit in plan_buffer_line (0) and none in limits_soft_check (0)
GUARD ok    no LG_/lg_emit anywhere under main/grbl/ (0 files)
```
- **Pre-fix verdict:** **passes today, trivially** - there are no `LG_` tokens anywhere, so this
  guard is a **regression pin**, not evidence for this card. It is listed anyway because the pin is
  the thing that keeps working *after* the content lands: a build that puts a debug line in
  `plan_buffer_line()` or in `limits_soft_check()` passes L12 and fails L13. That is the exact trade
  §6 makes, and the plan says so rather than counting a green line as a fix.
- **Does not prove:** that no indirect path reaches `lg_emit` from the stepper (a function pointer, a
  callback the planner calls); the design's rule is a token rule and the plan does not pretend
  otherwise (§8).

### L14 - `LOG_MAX_LEVEL=0` strips the strings, counted

- **Proves:** §7's knob as a **number that needs no board**: compile one translation unit that
  contains one `LG_E`, `LG_W`, `LG_I` and `LG_D` with distinctive markers, at `LOG_MAX_LEVEL` 4, 2
  and 0, and count what is left in the object.
- **Input:** `tests/test_lg_maxlevel.c` (markers `LGMARKERR`, `LGMARKWARN`, `LGMARKINFO`,
  `LGMARKDEBUG`) compiled three times:
  `cc -std=c99 -I main -DLOG_MAX_LEVEL=4 -c tests/test_lg_maxlevel.c -o /tmp/lg4.o` (and `=2`, `=0`),
  then `strings -a /tmp/lg4.o | grep -c LGMARK` and `size -A /tmp/lg4.o` for the rodata bytes.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  LOG_MAX_LEVEL=4: 4 marker strings present (err, warn, info, debug), .rodata <r4> B
PASS  LOG_MAX_LEVEL=2: info+debug gone (2 markers), warn+err kept, .rodata <r2> B (< r4)
PASS  LOG_MAX_LEVEL=0: only err remains (1 marker), info+debug 0, .rodata <r0> B (< r2)
```
  The three rodata numbers are printed as measured by the host compiler, in placeholders here because
  a host object's byte counts are not the ESP32 image's: the assertion is the marker counts
  (4 -> 2 -> 1, never "smaller") **and** `r0 < r2 < r4`, with all three numbers printed.
- **Pre-fix verdict:** **fails** - no `LOG_MAX_LEVEL`, no `LG_` macros: the file does not compile.
- **Does not prove:** the **image** size (a host object is not the ESP32 image) - that is L15, and the
  two are deliberately separate so that a host-only environment cannot turn the string-stripping claim
  into an unverified adjective.

### L15 - the budget, in bytes against 1,422,541 / 78,740 (firmware build, runs here)

- **Proves:** the DONE-WHEN budget bullet and §7's second half. Method, commands and arithmetic in
  **§2.2**; this case is that method, run. Corrected from v1 of this plan: the build works in this
  container (F1), so this is a normal case, not `NOT RUN`.
- **Input:** `.venv/bin/pio run -e dlc32-max` on the pre-change tree and on this card's tree, then the
  same with `PLATFORMIO_BUILD_FLAGS=-DLOG_MAX_LEVEL=0`.
- **Run:** `build`
- **Expected / literal PASS:**

```
MEASURED flash 1434977 of 1835008 B (78.2%), delta +12436 of the design's 14336
MEASURED RAM 94880 of 327680 B (29.0%), delta +16140 of the design's 16908
MEASURED LOG_MAX_LEVEL=0 flash <n> B, saving <d> B of info+debug strings (>= 11000)
PASS  budget: the logger costs 12436 B flash and 16140 B RAM, both at or under the design's numbers
```
  The three `MEASURED` lines carry the numbers the two builds printed; the assertion is
  `0 < delta_flash <= 14336`, `0 < delta_ram <= 16908`, `d >= 11000`.
- **Pre-fix verdict:** n/a on this tree - the case **cannot be satisfied before the card** (no logger
  to measure: a delta of 0 fails). Verdict on the current tree, if run today: `delta_flash 0,
  delta_ram 0` -> `FAIL  budget: the logger is not in the image (delta 0 B)`.
- **Does not prove:** that the image behaves - that is L19. Nor that the RAM delta lands inside the
  linker's 327,680 B total if another card lands first: both builds must be made in the same session,
  from the same tree, with the same toolchain (`§2.2`), or the delta measures someone else's commit.
- **Tester note:** the build rewrites `main/app_assets.h` and `main/build_stamp.h` (its `pre:` scripts)
  - expected, not a diff (`platformio.ini:368-372`).

### L16 - the page: a Logging card that is connected to the endpoints (browser)

- **Proves:** §3's page half, which is the only part of the feature an operator touches: one row per
  module, the effective level, the drop count and ring usage in the header (§3 says so explicitly),
  a level change that posts, and one button that produces the bundle. It also proves the endpoints
  the page uses agree with the shapes §2/§3 specify - through the mock, which is where the page can be
  driven at all.
- **Input:** `scripts/lib/mock-controller.mjs` (which needs the four routes: `/api/log?cfg=1`,
  `POST /api/log`, `POST /api/log/bundle`, and `GET /api/file` for the download - a test-file change,
  §7), the real `main/index.html`, and `scripts/test_wizard_flow.mjs` for the assertions.
  Fixture: `{"max":4,"drops":3,"cfg":[9 rows…]}` and `{"ok":true,"path":"/hm/bundle.json"}`, with the
  ring usage in the header at `12 of 128` (v3's ring).
- **Run:** `wizard`, `sweep`
- **Expected / literal PASS:**

```
PASS  log card: 9 module rows with an enable and a level each, the effective level shown (probe debug, sdcard warn)
PASS  log card: the header shows the drop count and the ring usage from /api/log?cfg=1 (3 dropped, 12 of 128)
PASS  log card: toggling probe to debug posts {"id":"probe","on":1,"lvl":4} and the row shows debug
PASS  log card: Copy debug bundle posts /api/log/bundle, then fetches /api/file?path=/hm/bundle.json
PASS  page sweep: 18/18 pages walked, the two log actions captured in docs/UI_COMMANDS.md
```
- **Pre-fix verdict:** **fails** - there is no Logging card, no `/api/log` route in the mock (it falls
  through to `default: done({ok:true})`, which would make a naive case pass on a request the firmware
  does not serve - the mock's `reqs[]` log is what the case must read), and no bundle button.
- **Does not prove:** anything about the real firmware's JSON (the mock is a model) - **and
  deliberately not `/api/hmlog`'s shape**, which no page reads (F4); that stays in L17. The sweep's
  18-page count must not change: the card lives inside an existing page, it does not add one.

### L17 - `/api/hmlog`: same shape, capped at 24, and the worst case fits (host + guard)

- **Proves:** the design's hard constraint ("`/api/hmlog` keeps its exact current shape ... so
  `main/index.html` needs no change") **and** the two things v3 added to keep it possible: the
  `LG_HMLOG_MAX` = 24 cap (F3) and the omitted-count report (F15), plus that the console stream was
  not merged (LG7, D2).
- **Input:** the pure alias `lg_hmlog_json(char *buf, size_t len)` over: (a) 3 lines of two modules,
  (b) a full **128**-line ring of maximal lines, (c) a ring of 128 lines of nine different modules.
  Then the source: `main/ui.c`'s handler, `heightmap_plugin_log_json`, `ui_rb`.
- **Run:** `host`, `guard`
- **Expected / literal PASS:**

```
PASS  hmlog: the alias is a JSON array of plain strings, same shape as today (["move rapid x=…","pt 1/81 …"])
PASS  hmlog: only PROBE and HMRUN lines are included (0 of 128 lines from other modules leak)
PASS  hmlog: 128 maximal lines are capped at LG_HMLOG_MAX 24 -> 24 lines, 2472 B <= 3072 B, valid JSON (ends with ']')
PASS  hmlog: the cap is reported, not silent (X-LG-Omitted: 104 for a 128-line ring, 0 when nothing is left out)
GUARD ok    ui.c still calls heightmap_plugin_log_json once and /api/hmlog is still registered (1 call, 1 route)
GUARD ok    LG_HMLOG_MAX is 24 and 24 x 103 = 2472 B <= the handler's 3072 B buffer (LG9, 600 B margin)
GUARD ok    ui_rb is unchanged (UI_RB_SIZE 8192, ui_write still appends and calls log_write, 0 lg_ tokens in main/ui.c)
```
- **Pre-fix verdict:** **the shape row passes today** - `tests/test_hm_ring.c:110-112` asserts exactly
  `["L01","L02","L03","L04","L05"]` and `:118-127` asserts 24 maximal lines fit 3,072 B. **These are
  regression pins, and the plan says so.** The rows that **fail** on the current tree are the filter
  row (no module/level exists, so nothing can be filtered), the cap row (today's ring is 24 lines, so
  no cap is needed or present: `LG_HMLOG_MAX` does not exist), the omitted-count row (there is no
  header) and the LG9 row. The failing case that would catch a bad port end-to-end is L6's burst
  combined with this row: 128 lines in, invalid JSON out if the cap is dropped.
- **Does not prove:** that `main/ui.c`'s 3,072-byte buffer is the right size (the design chose a cap
  over growth; the case asserts the number that results). Nor that any page reads it - nothing does
  today (F4), which is why this case is at the endpoint and not in L16.
- **Open contract (F15):** the array shape and "reports how many lines it left out" cannot both live
  in one JSON body. The case pins the array (twice-stated) + `X-LG-Omitted`; if review prefers a
  JSON envelope, the shape row and LG9 change in the same commit.

### L18 - the gate every case must be inside of

- **Run:** `all`
- **Expected:** `tests/run_host_tests.sh` green **with** the new binaries (`tests/test_lg_gate.c`,
  `test_lg_cfg.c`, `test_lg_ring.c`, `test_lg_record.c`, `test_lg_maxlevel.c`) wired in, and the
  extended `tests/test_source_invariants.sh` with LG1..LG9 in it.
- **Literal PASS:**

```
GUARD 33 ok, 0 failed
…
ALL TESTS PASSED
```
- **Pre-fix verdict:** n/a (wrapper). Listed because a plan that does not name the entry point ships
  cases nobody runs: `tests/run_host_tests.sh:26` is the only place the guard script is called, and
  that same file is where `test_hm_ring.c` must be replaced (F11).
- **Note:** the wizard count in `scripts/test_wizard_flow.mjs`'s final line and the sweep's `18/18`
  must not change - this card adds no page and no step.

### L19 - bench: the physical half (NOT RUN)

A real controller on the LAN is needed for every row. **There is none in this environment, so this
case is reported `NOT RUN` and may never be counted as passed.**

| what | how it would be checked | expected |
|---|---|---|
| the config survives a reboot | set `probe` to `debug` over the page, power-cycle, `curl -s $B/api/log?cfg=1` | `probe` still `on:1, lvl:debug` (`"lv":4`), and the file is at `/littlefs/cfg/log.json` |
| the level takes effect on the machine | with `probe` at debug, run a 3×3 probe | ~35 lines in `/api/log`, per-point lines present; at `warn` only the clamps and the failure line |
| a 9×9 run's volume vs the 128-line ring | a 9×9 run at `info`, then at `debug` | `info`: `drops` 0, ~86 lines; `debug`: `drops` ~39 and reported - the design's sizing claim (`:86-91`) on real hardware |
| the burst does not block a run | a 9×9 run with a page polling `/api/log` continuously | the run completes, `drops` reported, no missed step, no watchdog reset |
| the record survives a reset | fail a run (clip off), reset, `curl -s $B/api/hmrun` | `count`, `failed`, `alarm`, the 81-point `pt[]` of the attempt, all present; 1,348 B file |
| a soft limit is recorded, not clamped | start a run whose grid leaves the soft-limit envelope | the handler's `MOTION warn` line with the refused target, `Alarm_SoftLimit` in the record's `alarm`, and **no** motion past the limit |
| the bundle downloads | Copy debug bundle, then fetch the path it returned | one JSON file with the ring, `/api/diag`, the config and the record; `python3 -c 'json.load(...)'` accepts it |
| `/api/hmlog` of a real run | `curl -sD- $B/api/hmlog \| tail -1 \| python3 -c 'import json,sys; print(len(json.load(sys.stdin)))'` and the `X-LG-Omitted` header | an array of strings, non-empty, valid JSON, the ref line first, omitted count consistent with 24 |
| the API shapes, for real | `node scripts/api_json_check.mjs $B` with `/api/log`, `/api/log?cfg=1`, `/api/hmrun`, `/api/hmlog` added to its `ENDPOINTS` list | every endpoint parses and carries its keys |
| timestamps on hardware | `curl -s "$B/api/log?limit=128" \| jq '[.log[].t] \| . == (sort)'` | `true`: the array is already sorted |

Literal report line: `NOT RUN - no controller on the LAN (L19 a..j)`.

---

## 5. What each case does on the CURRENT tree (the pre-fix verdict)

A case that passes without the fix is not evidence. One line per case; where a case or a row passes
today, the plan says so and names the failing case beside it.

- **L1** - pre-fix: no `main/lg.h` (does not compile); and the property is absent by construction -
  `hm_log()` (`heightmap_plugin.c:95`) formats unconditionally - **fails**.
- **L2** - pre-fix: 0 hits of `LOG_MAX_LEVEL` in the tree, no macros - **fails**.
- **L3** - pre-fix: no `lg_set`/`lg_enabled` - **fails**.
- **L4** - pre-fix: no config codec and no such file in the tree - **fails**.
- **L5** - pre-fix: none of the four routes exist (`grep -c '/api/log' main/ui.c` = 0), and no
  buffer-vs-limit arithmetic exists for a log reader - **fails**.
- **L6** - pre-fix: **two rows pass as pins** (oldest-first order and truncation, asserted by
  `tests/test_hm_ring.c:68-90,99-102`) on a 24-slot ring. The burst, drop-count, 9×9-sizing,
  cap-and-buffer rows **fail** (`grep -c drops main/hm_ring.c` = 0). The failing case that separates
  the two: **L6's 10,000-line burst**.
- **L7** - pre-fix: the files are absent, so the guard fails on "missing file"; the *no-malloc*
  property already holds for `main/hm_ring.c` (a pin). The failing case it exists for: **L6's burst**.
- **L8** - pre-fix: no run id, no timestamp, no 112 B line struct - **fails**.
- **L9** - pre-fix: no `esp_timer_get_time()` in a logger, no `lg_run_begin` - **fails**.
- **L10** - pre-fix: no record type - **fails**; and a build that kept v1's `pt[25]` would fail at
  `pt[80]`, which is why the case uses `n = 9`.
- **L11** - pre-fix: no `lg_record_write`, no second exit, no path - **fails** on all six rows.
- **L12** - pre-fix: 0 `LG_` tokens in the tree, so five of the six rows **fail**; the
  `report_message` 6 / `hm_report_msg(` 19 row **passes as a pin**. The case that would catch a build
  that replaces operator messages with log lines is that pin, and it is a pin, not evidence.
- **L13** - pre-fix: **passes trivially and is a regression pin** (0 tokens anywhere, including
  `stepper.c` and `machine_limits.c`); it cannot be this card's evidence. The failing cases it
  protects are L12's greps.
- **L14** - pre-fix: does not compile (no macros) - **fails**.
- **L15** - pre-fix: no logger to measure, so `delta_flash 0 / delta_ram 0` - **fails** (a delta of 0
  is "not in the image"). The build itself works here (F1), so this case runs.
- **L16** - pre-fix: no card, and the mock's `default: done({ok:true})` answers any unknown route -
  **fails** once the case reads `mock.reqs` instead of the page's silence.
- **L17** - pre-fix: the **shape row passes** (`tests/test_hm_ring.c:110-112,118-127`) - a pin. The
  filter, cap, omitted-count and LG9 rows **fail**. The failing case: **L17's 128-line cap**.
- **L18** - wrapper, n/a.
- **L19** - **NOT RUN** (no controller). Never counted as passed.

---

## 6. Classes, and the nine new guards

### 6.1 Which class, and why

| class | cases | why this class |
|---|---|---|
| **host** (`tests/run_host_tests.sh`) | L1, L3, L4, L6, L8, L10, L14, L17 (host half) | the pure modules the design names in §9: the gate and the level table, the config codec, the ring, the record codec, and the `/api/hmlog` alias. `lg.c` itself (mutex, littlefs, `esp_timer_get_time`) is **not** host-compilable - the design says so, and the plan does not pretend otherwise. |
| **guard** (`tests/test_source_invariants.sh`) | L2, L5, L7, L9, L11, L12, L13, L17 (guard half) | call sites, ordering inside a function, "which variable feeds this field", the path prefix, the macro expansion, the buffer arithmetic, and the hot-path ban. Labelled `GUARD`, not `PASS`: a guard is weak by construction and says so. |
| **browser mock** (`test_wizard_flow.mjs`, `test_all_pages.mjs`) | L16 | the operator-visible card and the endpoints the page uses, driven through the mock. |
| **firmware build** (`pio run -e dlc32-max`) | L15 | real bytes in the real image: the only place a "delta" means anything. Runs in this container (F1). |
| **bench** (**NOT RUN**) | L19 | a reboot, a real burst, a 9×9 run's volume, a soft-limit alarm, a real record after a reset. |

Host cases that **need a guard to be complete** (they assert a pure module the firmware might not
call): L1->L2/L12, L3/L4->L5, L6->L7, L8->L9, L10->L11, L14->L15, L17->LG9. A host case alone proves
the arithmetic exists, not that the firmware uses it.

### 6.2 The nine new guards, by name (expected `GUARD 33 ok, 0 failed`)

The script prints `GUARD ok    <text>` (four spaces) and prints **24** lines today (measured:
`sh tests/test_source_invariants.sh | tail -1` -> `GUARD 24 ok, 0 failed`). This card adds LG1..LG9.

| id | case | the invariant, in one line |
|---|---|---|
| LG1 | L13 | no `LG_`/`lg_emit` token in `main/grbl/stepper.c` (whole file), in `st_prep_buffer`, in any `ISR_FUNC` body, in `plan_buffer_line`, or in `limits_soft_check` |
| LG2 | L12 | all **14** rows of §5 exist: 13 `LG_` call sites inside the function each names, outside comments and `#if 0`, before that function's last `return`/`goto failed`; plus row 14's pair (the target captured in `hm_move_to`, the alarm line in the handler) |
| LG3 | L7 | the ring is a static array of `LG_RING_LINES` (128); the logger files contain no `malloc`/`free`; the lock covers one `memcpy` with no `vfs_`/`log_write`/`report_message` inside; the drop counter only increments |
| LG4 | L5, L17 | `/api/log` (GET and POST), `/api/log/bundle` (POST) and `/api/hmrun` (GET) are in the route table, `/api/hmlog` still is, the total stays inside `max_uri_handlers`, and the alias caps at `LG_HMLOG_MAX` |
| LG9 | L17, L5 | both readers, as numbers: the alias' worst case `LG_HMLOG_MAX (24) x 103 B = 2,472 B <= 3,072 B`, **and** the `/api/log` handler holds **no static JSON buffer** (it streams, so it cannot truncate) |
| LG5 | L11 | `lg_record_write()` is called from both exits of `hm_start_probe` (the ready `return` and the `failed:` label), to one path |
| LG6 | L12 | `report_message()` still carries the operator messages: `report_message` ≥ 6 and `hm_report_msg(` ≥ 19 in `main/heightmap_plugin.c` |
| LG7 | L17 | `ui_rb` is unchanged (`UI_RB_SIZE` 8192, `ui_write` still appends and still calls `log_write`) and no `lg_` token appears in `main/ui.c`'s ring block |
| LG8 | L2 | each of `LG_E/W/I/D` expands to an `if` that guards `lg_emit`, and `LOG_MAX_LEVEL` (default 4) wraps the `info`/`debug` definitions |

**Every one of the nine fails on the current tree** (the files it counts do not exist, the routes are
not in the table, `LG_HMLOG_MAX` does not exist, there is no streaming handler, or the macro has no
`if`), which is the test that a guard is worth writing at all. Two of them (LG1, LG6) fail *as guards* - missing files aside - only
because the property they protect is currently true; §5 labels them pins rather than counting them as
this card's evidence. LG2's count is **14**, not the "13 greps" its design text still says (F14).

---

## 7. Ripples: files that must move, and who catches a drift

| site | what it is today | must become | caught by |
|---|---|---|---|
| `main/hm_ring.c`, `main/hm_ring.h` | 24 × 96 B ring, `hm_ring_logf/logv/json/clear` | folded out; `heightmap_plugin_log_json()` becomes the `/api/hmlog` alias over the new ring (§11 step 1) | L17 (shape/cap), L6 (order/truncation rows inherit its two assertions) |
| `tests/test_hm_ring.c` | 7 cases, including the 3,072 B fit and the oldest-first pair | replaced by `tests/test_lg_ring.c`, **keeping** the order, truncation and buffer-fit rows | L6, L17 (and F11: `run_host_tests.sh:12` compiles it) |
| `tests/run_host_tests.sh:12` | compiles `test_hm_ring.c main/hm_ring.c` | compiles the five new `test_lg_*.c` binaries against the pure `lg_*` modules | L18 |
| `main/ui.c:1759-1793` (`routes[]`) | 43 entries; `/api/hmlog` at `:1792` | +4 handlers (50 of 52 with OTA) and `/api/hmlog` still registered | L5, L17 |
| `main/ui.c:1337` (`static char buf[3072]`) | the `/api/hmlog` send buffer | unchanged; the **alias** caps at 24 (F3, LG9) | L17 |
| the new `/api/log` handler in `main/ui.c` | does not exist | `httpd_resp_send_chunk`: a head chunk (`drops/lines/omitted/cap/run`), one chunk per line, then `]}` - **no** `static char buf[N]` (v4, F16) | L5 (LG9), L6 (`limit=128`) |
| `main/ui.c:102-124` (`ui_rb`, `ui_write`) | the console stream, unchanged by D2 | **do not touch** | L17's guard (LG7) |
| `main/heightmap_plugin.c:95` (`hm_log`) | the 24-line ring writer, unconditional format | the plugin's calls go through `LG_*`; the two clamps and the per-point line get module+level | L12 |
| `main/heightmap_plugin.c:560-801` (`hm_start_probe`) | one exit (`return;`) and a `failed:` label | `lg_run_begin()` at entry, `lg_record_write()` at **both** exits, the 81-point `pt[]` filled per point | L10, L11, L12 |
| `main/heightmap_plugin.c:174-215` (`hm_move_to`) | builds the target, clamps a supplied Z | also captures the refused target for row 14 (1 assignment) | L12 |
| `main/grbl/state_machine.c:367` | calls `grbl.on_state_change` if set; nothing sets it | installed by `lg_init()`, reading `sys.alarm` under `STATE_ALARM`, carrying the refused target on `Alarm_SoftLimit` | L12 (F12, F14) |
| `main/grbl/machine_limits.c:628` (`limits_soft_check`) | called from `mc_line()` per move; raises `Alarm_SoftLimit` | **no** `LG_` call here - the handler logs it | L13 |
| `tests/test_source_invariants.sh` | 24 guards, 0 failed | + LG1..LG9 -> `GUARD 33 ok, 0 failed` | L18 |
| `scripts/lib/mock-controller.mjs` | no `/api/log*`, `/api/hmrun`; unknown paths answer `{ok:true}` | serve the four log endpoints with a 9-row config, a drop count and a bundle path | L16 |
| `scripts/api_json_check.mjs:20-33` | no log endpoints in `ENDPOINTS` | `/api/log`, `/api/log?cfg=1`, `/api/hmrun`, `/api/hmlog` added | L19 (bench: it needs a real controller) |
| `main/index.html` | no Logging card, no `/api/hmlog` reader | one card in the settings area: 9 rows, header with drops and ring usage, one "Copy debug bundle" button | L16 |
| `main/app_assets.h` | generated by `scripts/gen_assets.py`, a `pre:` step of the **build** | regenerate with the page change; it is rewritten by every `pio run` anyway | L16 (the served copy is what the browser gets) |
| `docs/UI_COMMANDS.md` | generated by the sweep | gains the two log actions; the page count stays 18 | L16 |
| `docs/DESIGN_LOGGER.md` §2 `:98-99`, §8 `:213` | `cap: 96` / "max 96" on a 128-line ring; LG2 "13 greps" for a 14-row table | the reader's cap and the guard's count, or L6/L12 fail with the numbers printed | L6 (F13), L12 (F14) - a design edit, not a product one |

---

## 8. Deliberately not asserted, and what that costs

| not asserted | why | who will assert it |
|---|---|---|
| that a real reboot keeps the config | only the storage layer is host-observable (F5); the reboot needs a board | bench L19 |
| that a real 9 × 9 run's log volume is ~86 (`info`) / ~167 (`debug`) lines | the design's estimate, not a property of the code; L6 asserts the *ring's* answer to a run of that shape, not that the firmware writes that many | bench L19 (counts the real lines) |
| that the record's file format is stable across firmware versions | littlefs stores the struct raw, so `sizeof` **is** the format; the magic+version pair is the mechanism, and L10 pins both rather than a schema | review; a future card that changes the struct bumps `version` |
| that the timestamp can survive its 49.7-day wrap | §2 accepts the wrap in writing for a 32-bit target; L8 pins the 4 B field instead, so nobody "fixes" it with a 64-bit one and a 512 B RAM bill | the design's sentence (`:95-97`); L6/L15 catch the size |
| that the mutex is never held long enough to matter | a duration is a bench number, not a source fact | bench L19 |
| that no *indirect* path reaches `lg_emit` from the stepper (function pointer, callback) | LG1 is a token rule by design (§6); a call-graph proof is out of scope for a shell script | nothing; the design accepts the rule |
| the JSON escaping of arbitrary `%s` arguments beyond one case | L6 has one escaping row (a `"` and a `\` in a line); a full fuzz is not worth a shell script | the one row, plus review of the writer |
| the exact wording of every log line | prose; L12 pins the site, the module and the level, not the sentence | review of the diff |
| `logs/session.log` (the existing SD log) | D2: deliberately not merged, and `main/log.c` is untouched | the existing behaviour, unchanged |
| the bundle file's content beyond "it holds the four parts and parses" | §2 says the ring, `/api/diag`, the config and the record; a field-by-field case would pin a file format the design does not version | bench L19 (it parses) + review |
| that the page's card survives a narrow phone viewport | a layout question the page's own idioms answer | the sweep's screenshots, not this plan |
| the `LOG_MAX_LEVEL` **runtime** semantics (a build with 0 must still run) | §7 says it is a flash knob for a size-constrained variant, one image ships and one is tested; testing a second flavour contradicts the design | nobody - and `docs/DESIGN_LOGGER.md:203-206` is the sentence that justifies it |

### And the three things this plan cannot prove, stated so they are not mistaken for coverage

1. **A cheap disabled line in the firmware is a host claim only.** L1 proves the *macro* evaluates
   nothing; it cannot prove that a given call site in `heightmap_plugin.c` is compiled against that
   macro rather than a hand-written `if(lg_enabled(...))` around a formatting call whose arguments are
   evaluated *before* the `if`. The second half is a review question over the 14 sites, and it is the
   one place where a green suite can still hide the cost the design is trying to avoid.
2. **The build numbers are only as good as the pair of builds.** §2.2 requires the baseline and the
   card's tree to be built in the same session with the same toolchain: a delta against a baseline
   from a different IDF patch level means something other than what the card asks. (v1 of this plan
   wrongly declared the build impossible here; F1 is the correction and says what the evidence was.)
3. **A `cap` on `/api/hmlog` is a real loss of diagnostic data, only made visible.** The design chose
   the cap over a bigger buffer; L17 proves the cap is applied and reported, not that 24 lines are
   enough to explain a bad run. The full ring is still reachable through `/api/log` and the bundle,
   which is why the bundle exists (`:107-110`).
