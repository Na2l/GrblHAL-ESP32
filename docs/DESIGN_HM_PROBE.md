# Design: making the heightmap/probe fixes checkable

Card: `bugfix-heightmap-probe-shipped` (design answer). Reviewers: `hm-probe-design-review`,
`hm-probe-test-plan`. Builder: `hm-probe-build`.

Hard constraint from the card: **no motion behaviour changes**. FIXBUG.md rows 5, 6, 9 and 10
stay open and nothing in this design touches them (section 8).

The problem this design solves is not "the fixes are missing", it is that most of them cannot
be proven from a command. Four of the eight rows have no assertion at all, one of them has an
assertion that certifies the *opposite* policy, and one number that appears three times is
never compared.

## 0. What review changed (v2, v3)

First draft sent to `hm-probe-design-review` with five defects; the test plan
(`docs/TESTPLAN_HM_PROBE.md`) then checked v2 against the tree and found three more. All are
corrected below.

v2 (design review, R1-R5):

- **R1** claimed the page already fetches `/api/info` at boot. It does not: `index.html:1203` is
  inside `backupSetup()`, and the other call (`:5357`) is `aboutInfo()`. The page therefore has no
  value at boot. Fixed in v2 by moving the number to a status endpoint - and fixed again in v3,
  because the endpoint chosen was still the wrong one (T1).
- **R2** claimed `ensureClear()` depends on the page's number. It does not: `ensureClear`
  (`index.html:3384`) asks the firmware for the `clearance` sequence and the firmware computes the
  height. The page's number is behaviourally load-bearing somewhere else - `WIZ.wosZ`
  (`:3341`) is fed to `wcsSave()` (`:1871`, `:1944`), i.e. it becomes the **stored origin Z** that
  Return-to-WCS restores. A page number that disagrees with the firmware writes a wrong origin.
- **R3** named the single constant after one of its two uses. It is both the retract and the
  default bit-lift distance (`ui_seq_plan.c:121`). Named for the concept: `PCB_CLEARANCE_MM`.
- **R4** left row 12's "machine coordinates" half unasserted. Now covered by a source guard.
- **R5** left `hm_move_up`'s stale-cache read unrecorded (see 8.1). Recorded in FIXBUG.md, not
  fixed here.

v3 (test-plan findings, T1-T3, plus one more open row):

- **T1 / wrong endpoint.** v2 put `clearance_mm` on `/api/status`. The page never calls it:
  `grep -c "api/status" main/index.html` = **0**. It polls `/api/poll` (`index.html:1333`, `:1804`,
  `:4602`; route `ui.c:1793`; handler `:1594`, `static char buf[2048]`). Both browser mocks
  implement `/api/poll` and neither implements `/api/status`, so v2's field would have been
  unreachable and the row-1 case would have failed - correctly. Fixed: the field rides `/api/poll`
  next to `wco_z`.
- **T2 / the trim list was wrong.** v2 said the dead-helper trim removes the locals `off`, `depth`
  and `retract`. `off` is still used by the section that is kept (`tests/test_heightmap_probe.c:44`,
  `float bad_dz = 5.0f - (-off);`). Deleting it does not compile. Fixed: `depth` and `retract` go,
  `off` stays.
- **T3 / the log guard was one field short.** `heightmap_plugin.c:616` formats `touched=%.3f`, not
  `touch_mz`. A guard that knows three field names silently skips that call. Fixed: four fields.
- **T4 / a stale check, in dead code - the plan's conclusion was wrong.** `scripts/test_wizard_flow.mjs:736`
  requires the message to say `retracted 1 mm` while the page renders `2`. But that copy of the
  walkthrough lives inside the `if (LIVE)` branch (`:451` ... `process.exit(0)` at `:964`), so it
  never runs offline: `scripts/test_all.sh` was GREEN (168/168) on a clean tree, and v3's
  "the suite is red" was false. The check is still stale and is still replaced - the value of T4
  was the drift, not the CI status. Verified by the build and re-verified here (the two branches
  are real: an offline copy of the whole walkthrough starts after `:966`).
- **T5 / the success message is wiped.** `index.html:3351` writes "Z zeroed at the surface,
  retracted N mm" and `:3352` calls `wizRender()`, which rebuilds the step's markup
  (`wizProbeStep()` re-creates `#wizprobemsg`, `:3282`) and destroys the text one line later. So
  the operator never sees the number row 1 exists to report, and a case that captures the message
  at the moment it is written (which is what the build's C2 does, for that reason) passes anyway.
  The order has to change: render, then write. Until it does, row 1's user-visible half is not
  delivered even though the arithmetic is right.

---

## 1. The clearance number: three literals, not two

| where | value | used for |
|---|---|---|
| `main/ui_seq_plan.h:15` `UI_CLEARANCE_MM` | `2.0f` | the retract after Probe Z0 (`ui_seq_plan.c:43`), the default bit lift (`:121`) |
| `main/heightmap_plugin.c:67` `PCB_RETRACT_MM` | `2.0f` | the per-point retract of a grid run (`:641`) |
| `main/index.html:1818` `PCB_RETRACT_MM` | `2` | `WIZ.wosZ` (`:3341`) → `wcsSave()` (`:1871`,`:1944`), the message (`:3342`) |
| `main/app_assets.h:9248` | generated copy of the page | what the device actually serves |

Both C definitions carry a "must match the other" comment, i.e. the repo already knows the
number is duplicated. The tests bake it in twice more (`tests/test_ui_seq.c:97,131,143` and the
wizard's expected machine Z `-88.958`).

**Decision D1: the firmware is the only source.**

- New pure header `main/motion_defaults.h`, one line: `#define PCB_CLEARANCE_MM 2.0f`.
- `main/ui_seq_plan.h` includes it; `UI_CLEARANCE_MM` is deleted and its uses renamed to
  `PCB_CLEARANCE_MM` (`ui_seq_plan.c:43,121`, `tests/test_ui_seq.c:97,131,143`). No alias, so
  there is exactly one name for the number and it names the concept, not one of its two users.
- `main/heightmap_plugin.c` includes it and drops the whole `#ifndef PCB_RETRACT_MM` block;
  `HEIGHTMAP_RETRACT_MM` (a rename of the same value) goes with it (`:70,197,641`).
- **`/api/poll` gains `"clearance_mm":%.3f`** (`main/ui.c:1621-1641`, next to `wco_z`). That is
  the endpoint the page actually polls (`index.html:1333`, `:1804`, `:4602`), continuously, and the
  page already reads every field from it - so the value is present before any control is touched,
  with no boot ordering and no extra request. `/api/status` is **never** fetched by the page
  (`grep -c` = 0) and `/api/info` only by `backupSetup()`/`aboutInfo()`: both are the wrong home.
- `main/index.html`: the literal becomes a boot-seeded variable,
  `let PCB_CLEARANCE_MM = PCB_CLEARANCE_MM_FALLBACK;` updated from each `/api/poll` response. The
  literal is renamed `..._FALLBACK` so a search for the constant finds a named fallback instead of
  a silent second definition. `WIZ.wosZ` and the message use the variable.
- **Rejected: substituting the value at build time in `scripts/gen_assets.py`.** Every test serves
  `main/index.html` raw (`scripts/lib/mock-controller.mjs:28`, `scripts/test_wizard_flow.mjs:28`)
  and a developer opens it the same way; a token would be visible wherever the generator did not
  run, and the page's behaviour would depend on the build - the class of bug this card exists to
  remove.
- `main/app_assets.h` must be regenerated (`scripts/gen_assets.py`) in the same change, or the
  device keeps serving the old literal while the source looks fixed.

**Row 1 evidence:** (i) `grep -rn "define PCB_CLEARANCE_MM" main/*.h main/*.c | wc -l` = 1;
(ii) a walkthrough case where the mock `/api/poll` reports `clearance_mm: 2.5` and the page's
message and the Z it hands to `wcsSave()` are both 2.5 (replacing the stale `retracted 1 mm` check
at `scripts/test_wizard_flow.mjs:736`, see T4). (ii) is the real proof: it fails if anyone
re-introduces a page-side number, and it covers the stored-origin consequence of R2.

---

## 2. The dead probe helpers

`hm_probe_target_machine(offset, depth) = offset - depth` and
`hm_clearance_machine(offset, retract) = retract + offset` (`main/heightmap_probe.h:37,52`) are
called by nothing except `tests/test_heightmap_probe.c`. That test passes today while the
firmware does `start_m - HEIGHTMAP_PROBE_TRAVEL_MM` (`heightmap_plugin.c:300`) - it certifies the
opposite policy ("the start position does not move the floor") to the one in the code. A green
suite that asserts the wrong thing is worse than no suite.

**Decision D2: delete both helpers and test sections 2, 3 and 4 of
`tests/test_heightmap_probe.c`**, together with the locals that only they used (`depth`, `retract` -
with `-Werror` they fail the build, which is how the trim was verified). **Keep `off`**: the section
that survives still uses it (`:44`, `float bad_dz = 5.0f - (-off);`), and deleting it does not
compile (T2). Keep `hm_z_window_ok` - the one helper the firmware calls (`heightmap_plugin.c:534`) -
and its window cases, which are genuine.

Verified out-of-tree: trimmed header (one inline helper left) + trimmed test compiles under
`-Wall -Wextra -Werror` and reports `OK (0 failures)`.

Do **not** wire the old floor helper back in: a probe floor is FIXBUG.md rows 5 and 6 and would
change a probe target. When that card runs it adds its own helper with its own test, which is
already the review rule at the bottom of FIXBUG.md.

---

## 3. The stale comment

`main/heightmap_plugin.c:87` says the run log is fetchable from `/api/diag`; the endpoint is
`/api/hmlog` (`main/ui.c:1786`).

**Decision D3: fix the comment**, and name the endpoint in exactly one place (the route table),
so row 12 has no comment that can disagree with it.

---

## 4. Frames: extract, do not rewrite (rows 7 and 8)

`heightmap_plugin.c` cannot be host-compiled (grbl, FreeRTOS, planner), so no host test can reach
`hm_move_to` as it stands. The only honest way to prove row 8 (keep-Z does not add the offset
twice) is to move the arithmetic into the pure header the plugin already includes, without
changing the expressions.

**Decision D4: add to `main/heightmap_probe.h`**

```c
/* steps -> machine mm, one axis per array slot. */
static inline void hm_machine_now (float *out, const int32_t *pos, const float *steps, unsigned n);
/* the ONLY place a work coordinate becomes a machine coordinate */
static inline float hm_work_to_machine (float work, float offset);
```

`hm_move_to` then builds a local `float spm[N_AXIS]` from `settings.axis[i].steps_per_mm` and
calls these in the same order as today; every `mc_line()` call, flag and log line is unchanged.
The existing comment block at `:176-188` stays as the reason.

New `tests/test_heightmap_frames.c` - this is FIXBUG.md's own to-do - with a fake position and
**non-zero** offsets on X, Y and Z:

- keep everything → every machine axis unchanged (this is the ~96 mm plunge of row 8);
- X only, Y only, Z only, X+Y → the target per axis, and each offset applied exactly once
  (an offset applied twice is the bug; assert the number, not "it moved");
- work 0 with offset 100 → machine 100, and *not* 200.

Row 7 also needs the call-site fact, which no host test can see: both `hm_move_to(...)` traverse
calls (`heightmap_plugin.c:596,608`) pass `NAN` for z. **Decision: a small
`tests/test_source_invariants.sh`**, every check labelled as a source guard rather than a test:
the two traverse calls pass `NAN`; the clearance constant is defined once; no `hm_log(` call in
the plugin passes a work coordinate (R4, and see 6).

`hm_probe_z` is **not** touched. Row 9 leaves `target[i] += gc_get_offset(i)` in place (`:288`),
so no test may assert on the probe target yet.

---

## 5. Row 11 - assertions, no product change

The keep-the-points behaviour is already in `heightmap.c` (`heightmap_complete()` sets
`Heightmap_Invalid` and returns false without clearing; `heightmap_resume_begin()` re-enters
`Heightmap_Probing`). What is missing is the proof.

**Decision D5: extend `tests/test_heightmap_live.c`**: a partial map fails `complete()` and is
`Invalid`; the points survive (`get_live()->count` unchanged); `resume_begin()` succeeds with the
same count and no point lost; `heightmap_get()` is still NULL, so nothing applies compensation
from a partial map. Zero product lines change.

That covers the data, not the fix: in this tree the bug was the plugin's `failed:` path calling
`heightmap_reset()`, and `heightmap.c` never had it. So row 11 needs the source guard too - no
`heightmap_reset()` between `failed:` and the end of `hm_start_probe`, and the resume start taken
from `live->count` (`heightmap_plugin.c:566`). Re-adding the reset today leaves every host case
green, which is exactly why the guard is required and not optional (plan case C13).

---

## 6. Row 12 - make the ring testable

The ring and its only reader are static in `heightmap_plugin.c` (`:90-119`); the wrap arithmetic
`first = (head + HM_LOG_LINES - count) % HM_LOG_LINES` (`:111`) is the one thing that can silently
reorder the log, and it is unreadable enough to deserve a test.

**Decision D6: move `hm_log` and the JSON writer into `main/hm_ring.c` + `main/hm_ring.h`**
(pure: `stdarg.h`, `stdio.h` only), add the file to `main/CMakeLists.txt:83`, and keep
`heightmap_plugin_log_json()` in the plugin as a one-line wrapper so `main/ui.c:1786` does not
change. New `tests/test_hm_ring.c`: fewer than 24 lines come out oldest-first; 30 lines wrap and
still come out oldest-first; a 96-byte line truncates instead of overrunning; the JSON is quoted
and comma-separated.

The row's other half - the numbers are **machine** Z - is a fact about the callers, not about the
ring. Stated precisely, because it is not uniform: the log carries machine Z in `mz` (`:208`,
from `target[Z_AXIS]`, the value handed to `mc_line`), `start_mz` (`:616`, `:623`),
`touched` (`:616`, the position the abort stopped at) and `touch_mz` (`:623`), the last three from
`sys.position[Z]/steps` and `sys.probe_position[Z]/steps`; plus exactly one work-frame number,
`dev` (`:623`, the touch minus Z0), which is named `dev` for that reason. So the "the log is in
machine coordinates" claim holds for four field names and excludes the one that says it is a
deviation. A guard that knows only three names silently skips the abort line (T3).

The source guard therefore pins the two machine sources rather than banning offsets outright: for
each `hm_log(` call that formats `mz=`, `start_mz=`, `touch_mz=` **or `touched=`**, the matching
argument must be `target[Z_AXIS]`, `sys.position[...]`/`sys.probe_position[...]` divided by steps,
or one of the two locals that are assigned from exactly those two expressions (`before`, `machine_z`,
`:614`, `:311`). Any rewrite that feeds those fields from a work coordinate or from
`gc_get_offset()` fails it - which is the exact regression row 12 exists to prevent.

Rejected: asserting the log through the browser mock - the mock would be testing the mock.

---

## 7. docs/FIXBUG.md

Row 5's state says *fixed* while the code has no clamp and `HEIGHTMAP_PROBE_DEPTH_MM`
(`heightmap_plugin.c:60`) is unused; row 5 was reverted and the table never caught up.

**Decision D7:** row 5 becomes *not fixed (regressed - no clamp in the code; the depth constant
is unused)*, and three items are recorded there so the next reader does not rediscover them:
the three clearance literals, the dead helpers with a green test, and 8.1 below.

---

## 8. Out of scope, confirmed (card item d)

| FIXBUG row | what stays as-is | line |
|---|---|---|
| 5, 6 | no centre floor; `HEIGHTMAP_PROBE_DEPTH_MM` stays unused; probe target stays `start_m - HEIGHTMAP_PROBE_TRAVEL_MM` | `heightmap_plugin.c:300` |
| 9 | probe X/Y keeps `target[i] += gc_get_offset(i)` | `:288` |
| 10 | the descent guard and `hm_surface_machine` are untouched | `:194`, `:583` |

**8.1 Uncovered risk, recorded not fixed:** `hm_move_up` (`:248`) seeds its target from
`gc_state.position` for the kept X/Y axes. That is the parser's machine position, which is only
fresh once something synced it, and no sync happens after a probe - so a retract can carry a
stale X/Y. It is the same class as rows 9/10 (`gc_state.position` as a position source), it is in
no row of this card, and changing it would change a target. It goes into FIXBUG.md as an open row.

**8.2 Suspected second-order frame bug, recorded not fixed:** `index.html:3341` sets
`WIZ.wosZ = after.mz + clearance`, and that value is stored as the origin Z through `wcsSave()`
(`:1871`, `:1944`). After a probe `mz` is already `surface + clearance`, so the stored origin comes
out at `surface + 2 x clearance` - and Return-to-WCS restores it. Whether that is intended (a
repositioning height rather than the surface) is not adjudicated by this card: it changes a stored
value, not a target, but it is a motion decision. D1 makes it visible by making the number
authoritative; it does not decide it. Recorded as an open row in FIXBUG.md.

If the build finds it needs to change a target value to make a test pass, it stops and returns
the card instead of widening it.

---

## 9. Work order for the build card

1. `motion_defaults.h`, the two includes, `/api/poll` field, page seed, the mock's
   `clearance_mm`, the wizard case, regenerate `app_assets.h`. (row 1)
2. Delete the dead helpers, trim `tests/test_heightmap_probe.c` including the unused locals
   `depth`/`retract` and **keeping `off`** (T2). (row 1's honesty)
3. Comment fix. (row 12)
4. Frames extraction, `tests/test_heightmap_frames.c`, `tests/test_source_invariants.sh`.
   (rows 7, 8)
5. `tests/test_heightmap_live.c` additions. (row 11)
6. Ring extraction, `tests/test_hm_ring.c`, CMake source entry. (row 12)
7. `docs/FIXBUG.md` states, including 8.1 and 8.2. (row 5)

Each step ends with `tests/run_host_tests.sh`; steps 1 and 4 additionally with
`scripts/test_all.sh` (the page changed / the motion path was touched, so the browser tests are
the ones that catch a mistake).

## 10. Evidence matrix

| row | assertion | command |
|---|---|---|
| 1 | one `PCB_CLEARANCE_MM` define; page message and `wcsSave()` Z follow `/api/poll` (2.5 case) | `tests/run_host_tests.sh`, `scripts/test_all.sh` |
| 2 | nothing moves before the probe (existing wizard check, now named in the plan) | `scripts/test_all.sh` |
| 3 | `G38.3`; a miss sends no `G10` and returns the head | `tests/test_ui_seq.c:104,123`, `test_wizard_flow.mjs:703` |
| 4 | probe step 0 is relative (`Z-20.000`) and assumes no Z0 | `tests/test_ui_seq.c:103-105` |
| 7 | both traverse calls pass `NAN`; helper keep-case leaves Z alone | `tests/test_source_invariants.sh`, `tests/test_heightmap_frames.c` |
| 8 | keep-Z target equals the current machine Z with offsets ≠ 0 | `tests/test_heightmap_frames.c` |
| 11 | partial map: Invalid, points kept, resume works, no compensation; and the plugin's `failed:` path does not clear the grid, the resume starts at `live->count` | `tests/test_heightmap_live.c` + `tests/test_source_invariants.sh` |
| 12 | 24-line ring, order, wrap, JSON shape; no offset in a log line | `tests/test_hm_ring.c`, `tests/test_source_invariants.sh` |
