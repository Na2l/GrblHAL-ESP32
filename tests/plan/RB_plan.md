# RB_plan.md — Phase B: heightmap correctness & safety (card `pb`, requirements R4–R8)

Tester: `pb`. Developer of the fix: card `tb`. This plan and the gate
`tests/plan/rb_gate.sh` are the definition of done for the Phase B work. The
gate FAILS on the current (buggy) code with every defect named, and must exit 0
once `tb`'s fix is in. No production code is written by this card: the test code
(`tests/test_rb_resume.c`, `tests/test_rb_comp.c`) and the gate are the deliverables.

Run the gate:

```sh
bash tests/plan/rb_gate.sh        # exits 1 today, must exit 0 after the fix
sh tests/run_host_tests.sh        # host regression suite: must stay green (today: all pass)
```

The gate is offline (no network, everything under /workspace). It has four parts:

1. deterministic source checks (python3) — the R4 phantom-field removal pin, the
   R5 inject-safety pins, the R6/R7 plugin-wiring pins, the R8 arc-routing contract;
2. host seam tests (cc) — `tests/test_rb_resume.c` (R6) and `tests/test_rb_comp.c`
   (R7) compiled against `main/heightmap.c` + `main/heightmap_math.c`, plus the R5
   default compile check. Today both seam tests fail to COMPILE because the seam they
   test does not exist yet — a missing-symbol failure (implicit declaration /
   undeclared identifier naming the seam), the expected pre-fix reason. The gate
   verifies the compile failure names the seam symbols; any other compile failure is
   a GATE ERROR (exit 2), never a requirement failure;
3. browser check on the mocked page (R4) — the run-page heightmap note must show the
   real grid size and the real z spread from `/api/heightmap` (Playwright driven
   through `PLAYWRIGHT_BROWSERS_PATH` / `PLAYWRIGHT_MODULE`, the pattern of
   `scripts/test_wizard_flow.mjs`);
4. the host regression suite — `sh tests/run_host_tests.sh` must stay green.

The new tests are deliberately NOT wired into `tests/run_host_tests.sh` (that suite
must stay green today). **`tb` wires `tests/test_rb_resume.c` and
`tests/test_rb_comp.c` into `run_host_tests.sh` as part of the fix**, using the
house compile pattern:

```sh
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_resume.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbresume
/tmp/rbresume
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_comp.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbcomp
/tmp/rbcomp
```

---

## 1. Baseline (recorded so `tb` can prove no new failures)

Verified at the time of writing this plan, on the unmodified tree:

- `sh tests/run_host_tests.sh` → **exit 0**: every host test passes and
  `tests/test_source_invariants.sh` ends with **GUARD 33 ok, 0 failed**.
- Browser environment: `PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers`,
  `PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs`; the mocked page boots without
  script errors (verified by the gate's own part 3 harness).
- Wizard walkthrough (`scripts/test_wizard_flow.mjs`): 168/172 with 4 known
  pre-existing failures (recorded in `tests/plan/RA_plan.md` §1). This card does
  not touch that script; `tb`'s fix must not add walkthrough failures beyond those
  4.
- The R4 defect was observed live on the mocked page before this plan was written:
  with `/api/heightmap` answering a ready 3x3 map with z spread 12.34, the run-page
  note reads `surface compensation: active (5x5 points, spread 0.00 mm)` — the
  phantom fields in action.

Guards in `tests/test_source_invariants.sh` that constrain the fix (keep them green):

- guard 3: `hm_move_to(` is called exactly twice in `heightmap_plugin.c`, both with
  `NAN` for z (the first-point traverse and the grid traverse) — do not add a third.
- guard 8: the resume block still takes `start = live->count;` — the R6 fix adds a
  geometry check around it, it does not remove the resume-at-count behaviour.
- NG4: the reference probe stays before the first traverse and outside the resume
  block.

---

## 2. R4 — the run-page heightmap line shows real values

### Defect (verified)

- `main/index.html:4643` `async function hmRunNote ()`: on `hm.state === 'ready'`
  it renders `` `surface compensation: active (${hm.nx || 5}x${hm.ny || 5} points,
  spread ${(hm.spread || 0).toFixed(2)} mm)` `` (line 4649).
- `hm.nx`, `hm.ny`, `hm.spread` **do not exist**: the API (`main/heightmap.c:203-252`
  `heightmap_json`, served by `ui_heightmap_handler` at `main/ui.c:1714-1748`)
  returns `ok, state, n, count, x0, y0, dx, dy, wco_z, ref_z, z[]`, with
  `z[ix*n+iy]` (`heightmap.c:228`) and `null` for unprobed points (`:237`). The z
  values are deviations from the centre reference when Ready (`:233-234`).
- Consequence (observed on the mocked page): a real ready 3x3 map with spread
  12.34 always shows `5x5 points, spread 0.00 mm`.
- The no-map answer of the API is `{"ok":true,"state":"empty"}` (`ui.c:1736-1740`);
  the state names are `ready` / `probing` / `invalid` / `empty`
  (`heightmap.c:35-51`) — "none" is not a real state value.

### Fix contract (pinned)

`hmRunNote` must read the real fields:

- grid size: `hm.n` (shown as `n x n points`);
- spread: `max(z) - min(z)` over the **finite (non-null)** values of `z[]`, printed
  with `toFixed(2)`;
- `state !== 'ready'` (any state, including `empty`): the existing off line
  (`surface compensation: off - no map, ...` — keep that wording);
- the phantom fields `hm.nx` / `hm.ny` / `hm.spread` are not read anywhere.
- Defensive (not gate-asserted): a `ready` reply with no finite z at all must not
  crash the note (show 0.00 or omit the spread clause).

### Test cases (gate assertion IDs in brackets)

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R4-1 | source scan: every `hm.nx` / `hm.ny` / `hm.spread` read in `main/index.html` | zero hits (line 4649 today) | part 1 `R4` — today FAILs, quoting line 4649 |
| R4-2 | mocked page, `/api/heightmap` answers a READY map: `n=3`, `z=[0,1,2,3,4,5,6,7,12.34]` (spread 12.34, never 0); run `hmRunNote()` into a `#runhmnote` element | the note shows the real grid size (`3x3`, any `x`/`X` separator) and the real spread (`12.34`); it must NOT show `5x5`, must NOT show `0.00`, must NOT be the off line | part 3 browser — today FAILs (shows `5x5` / `0.00`) |
| R4-3 | mocked page, `/api/heightmap` answers the real no-map payload `{"ok":true,"state":"empty"}` | the note is the off line: contains `off` and `no map` | part 3 browser — passes today (pins the existing off branch), must keep passing |
| R4-4 | mocked page, `/api/heightmap` answers `state:"probing"` with partial `z` (`null` tails) | the note is the off line (`state != ready`) | part 3 browser — passes today, must keep passing |

---

## 3. R5 — bench inject unreachable in production, never mid-job

### Defect (verified)

- `main/my_machine.h:94` — `#define HM_TEST_INJECT          1`: the bench hook
  ships ON.
- `main/ui.c:1805-1839` — the `inject` action handler sits inside
  `#if HM_TEST_INJECT` and has **no idle check**: it builds and completes a map at
  any machine state, mid-job included. The `load` handler right above it refuses
  with `machine not idle` unless `state_get() == STATE_IDLE` (`ui.c:1791-1792`).
- The POST `/api/heightmap` route is registered unconditionally (`ui.c:2052`); the
  inject action is reachable whenever the branch is compiled in.
- No build flag overrides `HM_TEST_INJECT` anywhere (checked: no `-D` in
  `platformio.ini`, `CMakeLists.txt`, or any script), so the shipping default IS 1.

### Fix contract (pinned)

1. `main/my_machine.h:94` must leave `HM_TEST_INJECT` evaluating to **0** with no
   external `-D` — the clean form is the `#ifndef` guard so a bench build can still
   override it:

   ```c
   #ifndef HM_TEST_INJECT
   #define HM_TEST_INJECT          0
   #endif
   ```

   (A plain `#define HM_TEST_INJECT 0` also satisfies the gate.)
2. The inject handler gains the same idle guard as `load`: refuse with a
   "machine not idle" style message unless `state_get() == STATE_IDLE`.
3. The inject code stays entirely inside the `#if HM_TEST_INJECT` branch (so the
   shipping default compiles it out), and `main/ui.c` must not redefine or undefine
   `HM_TEST_INJECT` itself — the default comes from the header only.

### Test cases (gate assertion IDs in brackets)

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R5-1 | text scan: every `#define HM_TEST_INJECT <v>` in `main/my_machine.h`; also `#define`/`#undef HM_TEST_INJECT` in `main/ui.c` | every my_machine.h define reads `0`; ui.c has none | part 1 `R5` — today FAILs, quoting my_machine.h:94 (value 1) |
| R5-2 | compile check: a host TU `#include "my_machine.h"` with `#if HM_TEST_INJECT / #error` and NO external -D | the TU compiles: the shipping default is 0, so with the inject branch inside its guard the inject action is not compiled/registered in shipping builds | part 2 `R5` — today FAILs (#error fires: default is 1) |
| R5-3 | source scan: the `inject` action string in `main/ui.c` | appears only inside the `#if HM_TEST_INJECT` … `#endif` region (regression pin; passes today, must keep passing) | part 1 `R5` |
| R5-4 | source scan: the `#if HM_TEST_INJECT` region of `main/ui.c` | contains the `state_get() != STATE_IDLE` refusal mirroring `load` (ui.c:1791-1792), with a "not idle" message | part 1 `R5` — today FAILs (no idle check in the region) |

---

## 4. R6 — resume must not mix geometries

### Defect (verified)

- `main/heightmap_plugin.c:700-714` — the resume block validates only
  `live->n == n && live->count > 0 && live->count < n * n` (line 703), never
  x0/y0/dx/dy, then calls `heightmap_resume_begin()` (line 705).
- `main/heightmap.c:79-87` — `heightmap_resume_begin()` keeps the STORED geometry
  ("points, n, x0/y0, dx/dy are kept", line 84).
- The probe traverse computes `x0/y0/stepx/stepy` from the CURRENT `hm_area`
  (`heightmap_plugin.c:635-648`) and walks `x0 + stepx*ix, y0 + stepy*iy`
  (`:837`, first point `:824`, log `:895`).
- Consequence: probe with area A, fail partway, change the area to B, resume → the
  machine traverses B's coordinates while the stored map keeps A's geometry: two
  geometries mixed in one map, and the measured points land at wrong work positions.

### PINNED behaviour: resume REFUSES a differing area

A resumed run may only continue the stored map on the stored geometry. When the
requested geometry differs from the stored map's, the resume is **refused** with an
operator message and nothing is started; the operator re-probes. Rationale: the
module is fail-closed by design (`heightmap.h:15-17`); the stored map describes the
ORIGINAL area, so traversing new coordinates against it would write points whose
positions contradict the map's own x0/y0/dx/dy; adopting the stored geometry while
silently ignoring the operator's new area would hide the change. (The alternative —
adopting the stored geometry for the traverse — was considered and rejected for the
same reason: it hides an area change the operator never confirmed.)

### The seam `tb` must implement (names and signatures are pinned)

Additions to `main/heightmap.h` (implemented in `main/heightmap.c`):

```c
/// The outcome of a geometry-checked resume (heightmap_resume_begin_ex).
typedef enum {
    Heightmap_Resume_Ok = 0,        //!< Requested geometry == stored map's: resumed.
    Heightmap_Resume_NoMap,         //!< Nothing stored to resume.
    Heightmap_Resume_Geometry       //!< Requested geometry differs from the stored map's: refused.
} heightmap_resume_result_t;

/// Geometry-match tolerance for resume, in mm (the stored values survive a
/// save/load round trip at this precision).
#define HEIGHTMAP_RESUME_TOL_MM 1e-3f

/// True when the requested probe geometry matches the stored map's within
/// HEIGHTMAP_RESUME_TOL_MM (all four values). NULL map, or n < 2: false.
bool heightmap_geometry_matches (const heightmap_t *hm, float x0, float y0, float dx, float dy);

/// Re-open the stored grid for a resumed run, but only when the geometry the run
/// will traverse (x0/y0 + dx/dy steps) is the stored map's. Returns:
///   Heightmap_Resume_Ok        - resumed: state -> Probing, every point kept, the
///                                stored geometry untouched (a resumed run probes the
///                                ORIGINAL area, never the caller's new one).
///   Heightmap_Resume_NoMap     - nothing stored: state Empty, n < 2, or count == 0.
///   Heightmap_Resume_Geometry  - the requested geometry differs: refused; the state
///                                and every stored point are untouched.
heightmap_resume_result_t heightmap_resume_begin_ex (float x0, float y0, float dx, float dy);
```

Semantics pinned for the implementation:

- `Heightmap_Resume_NoMap` when `state == Heightmap_Empty || n < 2 || count == 0`
  (same preconditions as today's `heightmap_resume_begin`, line 81).
- Otherwise compare the requested geometry with the stored one using
  `HEIGHTMAP_RESUME_TOL_MM` (1e-3 mm per value); a mismatch returns
  `Heightmap_Resume_Geometry` and changes NOTHING (state stays `Invalid`, points and
  geometry stay).
- A match sets `state = Heightmap_Probing` and returns `Heightmap_Resume_Ok`; the
  stored geometry is never rewritten.
- `heightmap_geometry_matches(NULL, ...)` and any map with `n < 2`: false.

Plugin wiring `tb` must do (`main/heightmap_plugin.c`, resume block :700-714):

- call `heightmap_resume_begin_ex(x0, y0, stepx, stepy)` with the geometry the run
  is about to traverse (the values computed at :635-648), keeping the existing
  preconditions (including `start = live->count`, guard 8);
- branch on `Heightmap_Resume_Geometry` and report an operator message that names
  the refusal and contains the word "resume" (e.g. "HM: resume refused - the probe
  area changed since the stopped run; the stored map describes the old area"), then
  return without starting;
- the old `heightmap_resume_begin()` may stay or go — nothing outside the plugin
  calls it, and the gate does not pin it.

### Test cases (gate assertion IDs in brackets)

`tests/test_rb_resume.c`, compiled against `main/heightmap.c` +
`main/heightmap_math.c`. The test references the seam without declaring it, so on
the current tree it fails to COMPILE with missing-symbol errors naming
`heightmap_geometry_matches` / `heightmap_resume_begin_ex` — the expected pre-fix
failure (gate part 2 verifies exactly that; any other compile failure is a GATE
ERROR). Seed used throughout: 3x3 plane `z = -90 + 0.5*ix - 0.25*iy`, geometry A
(x0=10, y0=20, dx=dy=5), five points probed ix-major, then `heightmap_fail()`
(state Invalid, points kept).

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R6-1 | `heightmap_resume_begin_ex(10, 20, 5, 5)` — identical geometry | `Heightmap_Resume_Ok`; state Probing; stored geometry and the five points survive | part 2 case A |
| R6-2 | finish the resumed grid (4 more points), `heightmap_complete()` | completes; the resumed map interpolates bilinearly: `heightmap_offset` = -0.250 at (10,20), 0.000 at the centre (15,25), -0.125 at the cell midpoint (12.5,22.5), +0.250 at (20,30) — the exact plane values, verified against the real module when this plan was written | part 2 case A |
| R6-3 | `heightmap_resume_begin_ex` with each of x0/y0/dx/dy changed (30/20/5/5, 10/40/5/5, 10/20/6/5, 10/20/5/4) | `Heightmap_Resume_Geometry` every time; state stays Invalid; count stays 5; stored geometry untouched | part 2 case B |
| R6-4 | `heightmap_geometry_matches`: exact match; 0.5 um off; 2 um off; NULL map | true; true (within the 1e-3 mm tolerance); false; false | part 2 case B |
| R6-5 | `heightmap_resume_begin_ex(10.0005, 20, 5, 5)` — within tolerance | `Heightmap_Resume_Ok`, state Probing | part 2 case B |
| R6-6 | no map at all; fresh run with count == 0 | `Heightmap_Resume_NoMap` both times; state stays Empty | part 2 case C |
| R6-7 | source scan: `heightmap_plugin.c` references `heightmap_resume_begin_ex` and branches on `Heightmap_Resume_Geometry`; within 30 lines of the call site an operator message containing "resume" | all present | part 1 `R6` — today FAILs (the plugin never calls the seam) |

---

## 5. R7 — compensation failures visible, not silent

### Defect (verified)

- `main/heightmap_plugin.c:495-507` `hm_mc_line`: applies the Z offset only when
  `heightmap_offset(...)` succeeds AND `fabsf(offset) < 5.0f` (line 497); on a
  failed lookup, a NaN offset, or an implausible magnitude it silently runs the move
  uncorrected (line 507, fail-open) with no counter of any kind.
- The job verdict (`main/ui.c:269-282` `ui_job_finished`) reports only
  `heightmap_comp_count()` applied moves + range (lines 274-277) and the logger
  line `heightmap_comp_summary` (line 280, `heightmap_plugin.c:466-474`) — nothing
  about skipped moves. A job can run entirely uncorrected and the verdict reads
  "no compensation applied (no map, or outside it)" with no hint that a map WAS in
  effect and every offset was rejected.

### The seam `tb` must implement (names and signatures are pinned)

Additions to `main/heightmap_math.h` (implemented in `main/heightmap_math.c`):

```c
/// The implausibility limit for a compensation offset, in mm: an offset at or above
/// this is never applied - the move runs uncorrected and the skip is counted.
#define HM_COMP_LIMIT_MM 5.0f

/// What the compensation hook does with one move's offset.
typedef enum {
    Hm_Comp_Apply = 0,     //!< The offset is finite and plausible: apply it.
    Hm_Comp_Skip_NaN,      //!< The surface lookup failed or the offset is not finite.
    Hm_Comp_Skip_Large     //!< |offset| >= HM_COMP_LIMIT_MM: implausible.
} hm_comp_decision_t;

/// Pure decision table - no global state, so the hook's behaviour is exactly this
/// function and it is unit-testable on the host. offset_ok is the success of the
/// surface lookup (heightmap_offset()); offset_mm is the offset it produced and is
/// only read when offset_ok is true.
hm_comp_decision_t hm_comp_decide (bool offset_ok, float offset_mm);
```

Decision semantics (pinned): `!offset_ok` → `Hm_Comp_Skip_NaN`;
`offset_ok && !isfinite(offset_mm)` → `Hm_Comp_Skip_NaN`;
`offset_ok && fabsf(offset_mm) >= HM_COMP_LIMIT_MM` → `Hm_Comp_Skip_Large`;
otherwise `Hm_Comp_Apply`. The boundary is `>=` at 5.0 mm — exactly the condition
the hook has always used (`fabsf(offset) < 5.0f` to apply).

Additions to `main/heightmap.h` (implemented in `main/heightmap.c`):

```c
/// Record one compensation decision for the running job: a Skip decision counts a
/// fail-open move (the move ran uncorrected); Apply records nothing here.
void heightmap_skip_note (hm_comp_decision_t decision);

/// How many moves this job ran without compensation because the offset was unusable
/// (fail-open). What the job verdict reports next to the applied count.
uint32_t heightmap_skip_count (void);

/// Zero the skip counter. heightmap_comp_reset() calls it at job end, so the count
/// is per job.
void heightmap_skip_reset (void);
```

Plugin/UI wiring `tb` must do:

- `hm_mc_line`: consult the seam ONLY when compensation applies (map Ready — moves
  with no map in effect are neither applied nor counted; the verdict's "no
  compensation applied" line covers them):

  ```c
  float offset = 0.0f;
  bool offset_ok = heightmap_offset(wx, wy, gc_get_offset(Z_AXIS, false), &offset);
  hm_comp_decision_t decision = hm_comp_decide(offset_ok, offset);
  if(decision == Hm_Comp_Apply) { /* apply as today, hm_applied++ ... */ }
  else { heightmap_skip_note(decision); /* run the move uncorrected */ }
  ```

  (the existing `hm_core_mc_line` precondition for returning `Status_Unhandled`
  stays);
- `heightmap_comp_reset()` calls `heightmap_skip_reset()` so skips are per job
  (also zero the counter in `heightmap_init()`);
- the verdict in `main/ui.c:269-282` reports the skip count: extend the JOB message
  to name it (e.g. `"JOB: compensation on %lu moves, %u skipped, %.4f..%.4f mm"`,
  and the no-applies branch must say how many moves were skipped when that count is
  non-zero). Extending the `heightmap_comp_summary` logger line with the same count
  is allowed but not gate-asserted.

### Test cases (gate assertion IDs in brackets)

`tests/test_rb_comp.c`, compiled against `main/heightmap.c` +
`main/heightmap_math.c`; same missing-symbol discipline as R6 (today it must fail
to COMPILE naming `hm_comp_decide`, `heightmap_skip_note`, `heightmap_skip_count`,
`heightmap_skip_reset`).

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R7-1 | `hm_comp_decide(false, 0.0f)` — the surface lookup failed | `Hm_Comp_Skip_NaN` (a counted fail-open skip) | part 2 |
| R7-2 | `hm_comp_decide(true, NAN / +inf / -inf)` | `Hm_Comp_Skip_NaN` each | part 2 |
| R7-3 | `hm_comp_decide(true, ±HM_COMP_LIMIT_MM)` and `±(HM_COMP_LIMIT_MM + 1)` | `Hm_Comp_Skip_Large` each (the limit is 5.0 mm, boundary `>=`) | part 2 |
| R7-4 | `hm_comp_decide(true, 4.99 / -4.99 / 0.0 / 0.123)` | `Hm_Comp_Apply` each | part 2 |
| R7-5 | counter: reset → note(Skip_NaN) → note(Skip_Large) → note(Apply) → count; repeat notes; reset | 0 → 2 (Apply never counts) → 4 → 0 | part 2 |
| R7-6 | source scan: `heightmap_plugin.c` references `hm_comp_decide` and `heightmap_skip_note`; `heightmap_comp_reset()` calls `heightmap_skip_reset` | all present | part 1 `R7` — today FAILs |
| R7-7 | source scan: `ui_job_finished()` in `main/ui.c` references `heightmap_skip_count` and the verdict text contains "skip" | present | part 1 `R7` — today FAILs |

---

## 6. R8 — (latent) arcs bypass compensation

### Defect (verified)

- G2/G3 dispatch: `main/grbl/gcode.c:4814` calls `grbl.mc_arc` →
  `main/grbl/motion_control.c:229 mc_arc`, whose segments call the DIRECT function
  `mc_line` (`:375` segment call, `:381` final-target call).
- The compensation hook wraps `grbl.mc_line` (`main/heightmap_plugin.c:510-517`:
  `hm_core_mc_line = grbl.mc_line; grbl.mc_line = hm_mc_line;`), and G0/G1 go
  through `grbl.mc_line` (`gcode.c:4781` G1, `:4796` G0) — so lines ARE compensated
  and arc segments are NOT. One G2 in a job runs its whole arc uncorrected while the
  verdict says "compensation on N moves".

### PINNED option: route the arc segments through the hook

Option A of the two offered. Rationale: a warning ("the job contains arcs while the
map is Ready") only narrows the hole — the arc still cuts uncorrected; routing
fixes it. The machinery already exists: `grbl.mc_line` is the installed hook,
`gc_init` assigns `grbl.mc_line` and `grbl.mc_arc` together (`gcode.c:786-787`, so
whenever `mc_arc` is callable `grbl.mc_line` is non-NULL), and `motion_control.c`
already uses `grbl.*` pointers (`:268`, `:814`) via `hal.h` → `core_handlers.h`
(`hal.h:32`).

Contract for `tb` (in `main/grbl/motion_control.c`, inside `mc_arc`):

- BOTH internal line calls — the per-segment call (`:375`) and the final-target call
  (`:381`) — dispatch through the hookable `grbl.mc_line` pointer. Conforming
  forms: direct `grbl.mc_line(position, pl_data)` / `grbl.mc_line(target, pl_data)`,
  or a NULL-guarded fallback (`grbl.mc_line ? grbl.mc_line(...) : mc_line(...)`), or
  a local function pointer initialised once from `grbl.mc_line` (with the `mc_line`
  fallback for the NULL case).
- No bare `mc_line(...)` call site may remain inside `mc_arc` except as such a
  guarded fallback (the gate flags any bare call on a line without `grbl.mc_line`).
- Helical arcs need no special handling: the segments carry the Z travel per segment
  and each segment's Z gets compensated at its own position, which is the correct
  behaviour.
- `gcode.c` stays as it is: G2/G3 still enter through `grbl.mc_arc` (`:4814`) and
  G0/G1 through `grbl.mc_line` (`:4781`, `:4796`) — the gate pins these as
  non-regression.

### Test cases (gate assertion IDs in brackets)

Source-invariant checks on the `mc_arc` body (extracted by brace matching); no pure
seam is designed for this requirement, so there is no host test.

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R8-1 | the `mc_arc` body references `grbl.mc_line` | at least one reference — the hook is on the arc path | part 1 `R8` — today FAILs (0 references) |
| R8-2 | every bare `mc_line(` call inside the `mc_arc` body (regex excluding `.`-prefixed and word-prefixed matches) | each sits on a line that also contains `grbl.mc_line` (a guarded fallback); today the calls at `:375`/`:381` are unguarded | part 1 `R8` — today FAILs, quoting lines 375, 381 |
| R8-3 | `main/grbl/gcode.c` still dispatches arcs through `grbl.mc_arc(` (1 hit, :4814) and lines through `grbl.mc_line(` (2 hits, :4781/:4796) | present | part 1 `R8` — passes today (regression pin), must keep passing |

---

## 7. What `tb` must not break

- `sh tests/run_host_tests.sh` green (including `tests/test_source_invariants.sh`:
  guard 3 — two `hm_move_to` calls with NAN; guard 8 — `start = live->count` in the
  resume block; NG4 — reference probe before the first traverse, outside the resume
  block).
- Wire `tests/test_rb_resume.c` + `tests/test_rb_comp.c` into `run_host_tests.sh`
  with the house compile pattern (§ header).
- `bash tests/plan/rb_gate.sh` exits 0.
- Do not touch `scripts/test_wizard_flow.mjs`; the walkthrough must not gain
  failures beyond the 4 known ones (§1).
- R4's off-branch wording ("off - no map") stays; only the active branch changes.