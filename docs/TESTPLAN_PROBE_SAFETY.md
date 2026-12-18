# Test plan: probe descent safety (card `probe-safety-design`)

Card: `probe-safety-test-plan` [tester]. Written in parallel with `probe-safety-build`, from
`docs/DESIGN_PROBE_SAFETY.md` (D1..D10) and `docs/FIXBUG.md` rows 5, 6, 9, 10 and R3.

Plan version: **v1**, written against the tree as it stands **before** the build (behaviour at
`main/heightmap_plugin.c`, `main/heightmap_probe.h`, `main/ui_seq_plan.c/.h`, the mocks and the
suite as committed). Every "pre-fix verdict" below is a statement about *that* tree, read, not
remembered: `hm_probe_floor`, `hm_probe_target_clamped`, `hm_probe_target`, `hm_ref_mz` do not
exist yet (`grep` = 0), `hm_z_window_ok` still allows `-0.5` (`down_max = 0.5f`,
`heightmap_probe.h:21`), `hm_probe_z` still adds the offset to every axis
(`heightmap_plugin.c:279`), and `HM_PROBE_TRAVEL_MM`/`HM_PROBE_DEPTH_MM` are still 3.0/0.2 in the
plugin's `#ifndef` block (`:51-63`).

Scope: rows **5, 6, 9, 10, R3** and the UI probe window. Rows **1, 2, 3, 4, 7, 8, 11, 12** are
already fixed in this tree and are only **regression pinned** here (P9(a) is the one place this
plan asserts an old fixed property, and it says so). Recorded-not-fixed rows **R1, R2, R4, R5,
R6** are out of scope (section 7).

Everything is stated as a number. "It stops earlier" is not a case; `-91.158` is.

---

## 0. Reading this plan

**Fixture, used by every numeric case below** (the board the mocks model,
`tests/test_heightmap_frames.c:30-32`, `scripts/lib/mock-controller.mjs:155-157`):

```
steps_per_mm  = { 796.79, 798.45, 641.03 }      (X, Y, Z)
work offsets  = { -215.0, -120.0, -90.958 }     (non-zero on all three axes)
machine at Z0 = -90.958                         (the surface; work Z0 IS the surface)
ref_mz        = -90.958                         (the latched reference touch)
floor_mz      = ref_mz - HEIGHTMAP_PROBE_DEPTH_MM = -90.958 - 0.200 = -91.158
travel        = HEIGHTMAP_PROBE_TRAVEL_MM = 3.000
```

Work Z of a machine height is `machine - (-90.958)`; the plan prints machine mm, because that is
what `mc_probe_cycle()` and `mc_line()` take and what a failure message must match.

**Run tokens** (the same the repo uses):

| token | command |
|---|---|
| `host` | `tests/run_host_tests.sh`, or the single `cc -std=c99 -Wall -Wextra -Werror -I main tests/<t>.c -lm -o /tmp/<b> && /tmp/<b>` it runs |
| `guard` | `tests/test_source_invariants.sh` (extended by this card; exit 0) |
| `wizard` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_wizard_flow.mjs` |
| `sweep` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_all_pages.mjs` (regenerates `docs/UI_COMMANDS.md`) |
| `all` | `scripts/test_all.sh` (host + CAM helper + wizard + sweep) |
| `bench` | a real controller on the LAN. **There is none in this environment: such cases are `NOT RUN` and may never be recorded as passed.** |

New host cases must be **in `tests/run_host_tests.sh`** and new guards **in
`tests/test_source_invariants.sh`**, or `all` is green while nothing ran
(`tests/run_host_tests.sh:26` is the guard script's only entry point).

Expected guard tally after this card: **`GUARD 24 ok, 0 failed`** (10 existing + NG1..NG14).

---

## 1. Findings: where the design, the mocks or the current suite do not meet the tree

Read before the cases. Each finding says which case it lands in. None of these is a reason to
change a case; they are the reason the case is written the way it is.

| # | finding | evidence | lands in |
|---|---|---|---|
| F1 | **The card's row-9 case cannot be satisfied by the design's stated mechanism.** D8 says the proof is "the probe composition with offsets ≠ 0" in `tests/test_heightmap_frames.c`. That test can only **re-implement** the composition (`hm_machine_now` then `hm_probe_target_clamped`), and a re-implementation certifies nothing: that is exactly R2's failure ("a green test that certifies a policy the firmware does not run"). The card requires the assertion on **the target array the plugin builds**. Therefore the build must put the composition itself in the header, e.g. `static inline void hm_probe_target (float *out, const int32_t *pos, const float *steps, unsigned n, float travel, float floor_mz)`, and `hm_probe_z` must call it and hand **that** array to `mc_probe_cycle()`. | `docs/DESIGN_PROBE_SAFETY.md:95-105`, `:192`; `tests/test_heightmap_frames.c:36-44` | P5, NG1 |
| F2 | **`HEIGHTMAP_PROBE_DEPTH_MM` is nested inside `#ifndef HEIGHTMAP_PROBE_TRAVEL_MM`.** A build that defines the travel (`-DHEIGHTMAP_PROBE_TRAVEL_MM=…`, which the `#ifndef` exists to allow) makes the depth **undeclared**: `heightmap_plugin.c` fails to compile, or the floor silently becomes something else if it is copied. Two numbers, one guard. The depth is the safety number; it must have its own `#ifndef`. | `main/heightmap_plugin.c:51-63` (one `#ifndef`, two `#define`s) | P1, NG9 |
| F3 | **The window's lower bound is asserted nowhere as allowed**, so tightening `-0.5 .. +6` to `0 .. +6` is invisible to the suite. `tests/test_heightmap_probe.c:22` asserts only that `-2.0` is refused; `-0.5` returns `true` today and no test looks. A case that adds "`-0.5` is refused" therefore **fails on the pre-fix tree** - that is the whole evidence for the precondition change. | `main/heightmap_probe.h:21` (`down_max = 0.5f`), `tests/test_heightmap_probe.c:19-22` | P3, P14 |
| F4 | **Two of the four pinned UI properties are still not asserted anywhere** (the previous plan's errata #2, still true): `tests/test_ui_seq.c` has no "nothing moves before the search" line and no "no `G10` anywhere in the plan" line (`grep -c` = 0 for both). P9 adds them. They pass on the **pre-fix** tree for the firmware, so they are regression pins, not this card's evidence - and the plan names the case that fails instead (P8's numbers, P11/P12's mocks). | `tests/test_ui_seq.c:100-124` | P9 |
| F5 | **The wizard mock diverges from `ui_seq_plan.c` in three places, not one.** The design names only the hand-written `Z-20.000` (`scripts/test_wizard_flow.mjs:79`). The mock also emits `G10 L20 P1 Z0` **unconditionally** (`:81`, no `probe_found` gate) and fills its retract placeholder with a **`G53` clearance move** (`:214-219`), where the firmware returns the head with `G91 G0 Z<window> F300` (`ui_seq_plan.c:88-95`). Until all three follow the firmware, no browser case can assert D8's "the wizard's miss case still returns the head and does not alarm". | `scripts/test_wizard_flow.mjs:79,81,214-219` vs `main/ui_seq_plan.c:71-100` | P11, NG11 |
| F6 | **`mock-controller.mjs` cannot see a `G38.3` probe.** Its parser matches `G38.2` only (`:100`); a `G38.3` line falls through to "not a motion line" and **silently moves nothing**. Changing the emitter at `:49` without the regex produces a green sweep that models no probe at all. Both halves are one guard. | `scripts/lib/mock-controller.mjs:49,100-110` | P12, NG12 |
| F7 | **The page names no grid start bound today**, yet D9 says the tightened window "is named in the page's guidance and in the abort message". The abort text (`heightmap_plugin.c:525`) already says "within 6 mm above the surface (Z0)" - under the **old** code that sentence over-promises by 0.5 mm, which is the bug, not the text. So P14 needs the message and the page to state the bound that `hm_z_window_ok()` implements, and the guard must tie both to `down_max`. | `main/index.html` has no grid-start bound (`grep 'above the surface'` -> probe step only); `heightmap_plugin.c:521-527` | P14, NG13, NG14 |
| F8 | **The post-probe write-back is invisible to a host test.** `hm_probe_z` ends with `memcpy(gc_state.position, work, …)` (`:300`) and D3 replaces it with `gc_sync_position()`. No host case can see it (the plugin is not host-compilable), so P5's array covers the target and NG1 also pins the sync: `gc_sync_position(` present, `memcpy(gc_state.position, work` absent inside `hm_probe_z`. | `main/heightmap_plugin.c:294-303` | P5, NG1 |
| F9 | **"1 mm below the latched floor" is a statement about the target, not the start.** With the clamp as the guard (D2/D4) there is no refusal path to observe: the case must assert the **returned number** equals the floor while the unclamped number is 1.000 mm lower, plus NG7's "the clamp is logged" for `hm_move_to`. A build that instead keeps an early-return refusal fails P6 **deliberately**: a refusal aborts the run for a condition the floor already handles, and an abort is what aborts the map. | `docs/DESIGN_PROBE_SAFETY.md:64-66,116-122` | P6, NG7 |
| F10 | **Six existing sites carry the 20 mm literal** and one more carries the 2.0 retract inside the sentence that moves: `tests/test_ui_seq.c:104,110,122` (`Z-20.000`, `Z20.000`), `scripts/test_wizard_flow.mjs:79`, `main/index.html:3273-3274` ("≤ 20 mm", "up to 20 mm"), and the generated `docs/UI_COMMANDS.md:43` + prose `docs/FLOWS.md:55` (both `G38.2 Z-10.000`). Section 4 lists all of them with who moves each. | as cited | P8, P10, P11, P12 |

---

## 2. Summary table

`class`: **H** host, **G** guard (source invariant), **B** browser mock, **bench** (NOT RUN).

| id | class | proves (row / D) | input | expected | how | PASS (literal) |
|---|---|---|---|---|---|---|
| P1 | H+G | D2: two numbers, two jobs; the depth is defined once and used | `hm_probe_floor(-90.958f, 0.2f)`; the two `#define`s | floor `-91.158`; depth not nested under the travel `#ifndef` | host, guard | `PASS  floor: ref -90.958 - depth 0.200 = -91.158` |
| P2 | H | **row 5/6 + DONE-WHEN 1**: no target below the latched floor for any start the window allows, incl. `+6.0` and (refused) `-0.5` | starts 0.0 … +6.0 work, ref `-90.958`, travel 3.0 | 5-row table (P2) and a 25-row sweep: every target `>= -91.158`; at `+6.0` target `-87.958` (3.000 mm **above** the surface) | host | `PASS  start +6.000: target -87.958 is 3.000 mm above the surface (no clamp)` |
| P3 | H | **D1 precondition**: the window is `0 .. +6`, and `-0.5` is refused | `hm_z_window_ok` on `-0.5, -0.01, 0, 6.0, 6.01, -2.0` | `-0.5` **refused**, `0`/`6.0` allowed, `6.01`/`-2.0` refused | host | `PASS  the window refuses a start 0.500 mm below the surface (old bound)` |
| P4 | H | **row 6's number**: a no-contact probe from the standard clearance stops 0.200 mm below the reference, not 1.000 | start work `+2.0` (surface + `PCB_CLEARANCE_MM`) | target `-91.158`; surface − target = **0.200**; the 1.000 is gone | host | `PASS  miss from the clearance: target -91.158 is 0.200 mm below the surface, not 1.000` |
| P5 | H+G | **row 9**: the probe target's X/Y are the current **machine** X/Y with non-zero offsets, asserted on the array product code builds | `hm_probe_target()` with pos = machine `(-215,-120,-90.958)`, offsets `(-215,-120,-90.958)` | target `{-215.000, -120.000, -91.158}`; `hm_probe_z` reads no offset | host, guard | `PASS  probe target: X -215.0000 == machine X (offset added 0 times), Y -120.0000 == machine Y` |
| P6 | H | **row 10 + R3**: the clamp bites 1.000 mm below the floor, leaves a legitimate target alone, and the retract path is clamped too | `hm_probe_target_clamped` at `floor-1`, `floor+0.5`, and a **negative** lift | `-91.158` (clamped), `-90.658` (untouched), `-91.158` for `mm = -5` | host | `PASS  guard: a target 1.000 mm under the floor (-92.158) is clamped to -91.158` |
| P7 | G | **D1**: one measured reference per run, before any traverse, on resume too, fail closed | `hm_start_probe()` body, `hm_ref_mz`, the abort text, the `ref mz=` log line | ref from `sys.probe_position`; ref probe before the first `hm_move_to`; outside `if(hm_resume)`; abort + return before any traverse | guard | `GUARD ok    the reference probe precedes the first traverse and is outside the resume block` |
| P8 | H | **D5**: the UI search window is 6.000, from the constant, for search **and** return | `ui_seq_plan(UI_SEQ_PROBE_Z, 0/3, …)` | `G91 G38.3 Z-6.000 F50`; a miss returns `G91 G0 Z6.000 F300` | host | `PASS  probe.z: the search window is the constant (G91 G38.3 Z-6.000 F50)` |
| P9 | H | **D5's pinned properties**: first motion is the search; a miss sends no `G10` and returns the head; the target is relative, no Z0 | steps 0..4, `probe_found` true and false, three `mz` heights | search is step 0; 0 `G10` lines on a miss; the search line is identical at every `mz` | host | `PASS  probe.z: a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)` |
| P10 | G | **D5 drift**: the page's two probe numbers are the constant and the constant − 1 | `main/ui_seq_plan.h`, `main/index.html` (`wizProbeStep` text), served copy | "≤ 5 mm" and "up to 6 mm", computed from `UI_PROBE_SEARCH_MM`; no `20 mm` in that template | guard | `GUARD ok    page probe text follows the constant (jog <= 5, search 6 of UI_PROBE_SEARCH_MM 6.0)` |
| P11 | B | **D5 + F5**: the wizard mock emits the firmware's plan: same window, no `G10` on a miss, the travel return | one contact probe, then one miss probe through the page | contact: `G91 G38.3 Z-6.000`; miss: no `G10`, `G91 G0 Z6.000 F300`, head back where it started | wizard | `PASS  probe mock: a miss sends no G10 and returns the head by the window (G91 G0 Z6.000 F300)` |
| P12 | B+G | **D5 + F4/F6**: the controller mock follows the firmware (`G38.3`, a miss is not an alarm, no `G10`), and the generated command map says so | `mock-controller.mjs` + the page sweep | emitted line `G91 G38.3 Z-6.000`; miss -> `Idle`, head at the start, 0 `G10`; `UI_COMMANDS.md` Probe Z row carries `G38.3` | sweep, guard | `GUARD ok    controller mock emits G38.3 and models a miss as no alarm (0 hits of G38.2)` |
| P13 | G | **row 10 wiring + R3**: `hm_move_to` clamps a supplied Z and logs it, the dead branch is gone, `hm_move_up` seeds from the machine position | `hm_move_to`, `hm_move_up` bodies | clamp + `clamped to floor` log; 0 hits of `rapid && !isnan`; no `memcpy(target, gc_state.position` in `hm_move_up` | guard | `GUARD ok    no unreachable rapid-descent branch remains (0 hits of "rapid && !isnan")` |
| P14 | G | **D1/F7**: the abort message and the page name the bound the code implements | `hm_z_window_ok` bounds, `heightmap_plugin.c:525`, the heightmap-step guidance | `down_max == 0.0f`; message "6 mm above Z0, not below"; page says the same | guard | `GUARD ok    the abort message states the window the code implements (6 up, 0 below)` |
| P15 | all | nothing above ran against a broken tree | the tree after the build | both entry points green, the new binaries and guards **in** them | all | `ALL TESTS PASSED` |
| P16 | bench | the physical result: a real reference touch, a miss at each extreme, the 6 mm window, the `/api/hmlog` reference line | board on the LAN, probe clip | see P16 | bench (**NOT RUN**) | `NOT RUN - no controller on the LAN` |

---

## 3. Per-case detail

### P1 - the floor is a helper, and the depth is a real number (D2)

- **Proves:** the two jobs are two numbers, and the safety number (depth) has its own definition.
- **Input:** new host section in `tests/test_heightmap_probe.c`:
  `hm_probe_floor(-90.958f, 0.2f)`; `hm_probe_floor(-90.958f, 0.0f)` (a zero depth is not a floor
  bug, it is an operator choice); `hm_probe_floor(-80.958f, 0.2f)` (another setup, to prove it is
  not a constant in disguise). Guard half: `main/heightmap_probe.h` defines both helpers;
  `HEIGHTMAP_PROBE_DEPTH_MM` is **used** at least once outside its own `#define`; the depth is not
  inside the `#ifndef HEIGHTMAP_PROBE_TRAVEL_MM` block (F2).
- **Run:** `host`, `guard`
- **Expected / literal PASS:**

```
PASS  floor: ref -90.958 - depth 0.200 = -91.158
PASS  floor: a zero depth means the reference itself (-90.9580)
PASS  floor: another setup -80.958 - 0.200 = -81.158 (not a constant)
```
```
GUARD ok    probe floor/reach helpers defined in main/heightmap_probe.h (hm_probe_floor, hm_probe_target_clamped)
GUARD ok    HEIGHTMAP_PROBE_DEPTH_MM is used, not just defined (1 use), and has its own #ifndef
```
- **Pre-fix verdict:** **fails twice** - the test does not compile (`hm_probe_floor` undeclared), and
  the guard fails on F2 (depth nested under the travel guard, 0 uses). No part of this case passes
  before the card.
- **Does not prove:** that the depth is *correct* (0.2 is a policy number, section 7).

### P2 - the start-height table: no target below the latched floor (row 5/6, DONE-WHEN 1)

- **Proves:** for every start height the preconditions allow, the target handed to
  `mc_probe_cycle()` is `>= floor_mz`, and the five rows of D2's table come out as designed.
- **Input:** `tests/test_heightmap_probe.c`, ref `-90.958`, travel `3.0f`, floor `-91.158`; starts as
  **work** Z (machine = work − 90.958):

| start (work) | start − travel (machine) | target (machine) | where the miss stops |
|---|---|---|---|
| `+6.000` (window max) | `-87.958` | `-87.958` | **3.000 mm above** the surface |
| `+5.000` | `-88.958` | `-88.958` | 2.000 mm above |
| `+2.000` (standard clearance) | `-91.958` | `-91.158` | **0.200 mm below** |
| `+0.500` | `-93.458` | `-91.158` | 0.200 mm below |
| `0.000` (at the surface) | `-93.958` | `-91.158` | 0.200 mm below |

  plus a sweep: `for(start = 0.0f; start <= 6.0f; start += 0.25f)` assert
  `target >= floor_mz - 1e-4f` and `target <= start_m + 1e-4f` (never above the start: a probe
  never climbs).
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  start +6.000: target -87.958 is 3.000 mm above the surface (no clamp)
PASS  start +5.000: target -88.958 is 2.000 mm above the surface (no clamp)
PASS  start +2.000: target -91.158 is 0.200 mm below the surface (was 1.000)
PASS  start +0.500: target -91.158 is 0.200 mm below the surface, clamped from -93.458
PASS  start +0.000: target -91.158 is 0.200 mm below the surface, clamped from -93.958
PASS  sweep: 25 starts in 0.000..6.000 keep every target at or above the floor (min -0.200 mm below the reference)
```
- **Pre-fix verdict:** the `+6.000` and `+5.000` rows **pass before the card** (no clamp is needed
  there, and `start - travel` is what the tree already computes at `heightmap_plugin.c:290`) -
  they are the **control rows** that must not move. The `+2.000`, `+0.500`, `0.000` rows and the
  sweep **fail**, and the failure is the bug: today every one of them returns `-91.958`/`-93.458`/
  `-93.958`, i.e. 1.000 … 3.000 mm into the board. A case that only asserted `+6` would pass
  pre-fix and would be a bad case; that is why the table is five rows.
- **Does not prove:** that the plugin actually *uses* `hm_probe_target_clamped` - that is NG2 and P5.

### P3 - the window's lower bound is `0`, and `-0.5` is refused (D1, DONE-WHEN 1's `-0.5`)

- **Proves:** the operator-facing precondition change. DONE-WHEN names `-0.5` as an extreme; the
  design's answer is that `-0.5` is **not a legal start**, so the case asserts the refusal *and*,
  defence in depth, that a `-0.5` start would still be clamped to the floor if the window were ever
  widened again.
- **Input:** `hm_z_window_ok` on `-0.5f, -0.01f, 0.0f, 0.001f, 5.0f, 6.0f, 6.01f, -2.0f, 20.0f`;
  then `hm_probe_target_clamped(-91.458f /* start at work -0.5 */, 3.0f, -91.158f)`.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  the window refuses a start 0.500 mm below the surface (old bound, now refused)
PASS  the window refuses a start 0.010 mm below the surface
PASS  the window allows a start at the surface (0.000) and 0.001 above it
PASS  the window allows the top of the range (6.000 mm above)
PASS  the window refuses 6.010 mm above, 2 mm below and 20 mm above (unchanged)
PASS  defence in depth: a -0.5 mm start would still land on the floor (-91.158)
```
- **Pre-fix verdict:** **fails** - `hm_z_window_ok(-0.5f)` returns `true` today (`down_max = 0.5f`,
  `heightmap_probe.h:21`) and `hm_probe_target_clamped` does not exist. The last row is new
  behaviour too. The `6.010`/`20`/`-2` rows pass pre-fix and are regression pins.
- **Existing test that must move with it:** `tests/test_heightmap_probe.c:19-22` keeps its four
  cases and **gains** the `-0.5` and `0.001`/`6.01` rows. Nothing in the suite asserts `-0.5` as
  allowed, so nothing must be *deleted* - which is exactly why the hole existed (F3).
- **Does not prove:** that the plugin refuses the run at `-0.5` - NG5/P7's ordering guard plus the
  message guard (P14) cover the call site.

### P4 - row 6's number: 0.200, not 1.000

- **Proves:** the sentence DONE-WHEN demands, as a number: a no-contact probe from the standard
  clearance ends **0.200 mm below the measured reference** (`ref_mz - HEIGHTMAP_PROBE_DEPTH_MM`),
  and the 1.000 mm of row 6 no longer occurs at any legal start.
- **Input:** ref `-90.958`, start = surface + `PCB_CLEARANCE_MM` (work `+2.000`), travel `3.0`,
  floor `-91.158`. `PCB_CLEARANCE_MM` comes from `main/motion_defaults.h` (2.0f), so the case
  follows the constant if it ever changes; the case asserts `fabsf(target - (ref_mz - 0.2f)) < 1e-4f`
  and prints the depth as `ref_mz - target` (`0.200`), plus the negative: it asserts the depth is
  **not** `1.000` (the pre-fix value) and not more than `HEIGHTMAP_PROBE_DEPTH_MM`.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  miss from the clearance: target -91.158 is 0.200 mm below the surface, not 1.000
PASS  miss from the clearance: the 1.000 mm penetration of row 6 does not occur at any start (max depth 0.200)
```
- **Pre-fix verdict:** **fails on the number** - today the target is `-91.958`, i.e. 1.000 mm below
  the surface (`heightmap_plugin.c:290`). This is the case the card exists for; it is also the one
  that cannot be satisfied by a message or a mock change.
- **Wording, kept honest:** the design does **not** promise "never below the surface" - it promises
  "never more than `HEIGHTMAP_PROBE_DEPTH_MM` below the reference". At the standard clearance a miss
  therefore stops 0.200 mm *in* the board by design (D2's table says "a scratch"). The case asserts
  the number and the bound, not the phrase.
- **Does not prove:** the physical scratch (P16).

### P5 - row 9: the probe is a Z move, asserted on the array product code builds

- **Proves:** `mc_probe_cycle()` receives a target whose X and Y are the **current machine**
  position, with non-zero work offsets, so the core's axis mask (`main/grbl/motion_control.c:1017`)
  carries the Z bit only and the head is not dragged by an offset. Asserted on **the array**, built
  by a helper the plugin calls - not on the mock's machine afterwards (F1).
- **Input:** `hm_probe_target(out, pos, spm, 3, travel, floor_mz)` with
  `pos` = machine `(-215, -120, -90.958)` in steps, offsets `(-215, -120, -90.958)`, travel
  `3.0f`, floor `-91.158`. Then, for the "not a re-implementation" half, a guard: `hm_probe_z`'s
  body calls the helper exactly once and hands `target` to `mc_probe_cycle()`.
- **Run:** `host`, `guard`
- **Expected / literal PASS:**

```
PASS  probe target: X -215.0000 == machine X (offset -215.0 added 0 times, not -430.0000)
PASS  probe target: Y -120.0000 == machine Y (offset -120.0 added 0 times, not -240.0000)
PASS  probe target: Z -91.1580 from start -90.9580 - travel 3.000 clamped to the floor (not -93.9580)
PASS  probe target: the array the plugin passes to mc_probe_cycle has Z as its only changed axis
```
```
GUARD ok    hm_probe_z builds its target with hm_probe_target() and reads no offset (1 call, 0 gc_get_offset)
GUARD ok    hm_probe_z syncs the parser after the probe (gc_sync_position present, no write-back memcpy)
```
- **Pre-fix verdict:** **fails on the numbers**: today `hm_probe_z` does
  `target[i] += gc_get_offset(i)` for every axis (`:278-280`), so X is `-430.0000` and Y
  `-240.0000`, and there is no helper to assert on (compile fails). A case written on "the machine
  did not move in X/Y after a probe" would need a bench and would pass on a mock that does not
  model the mask; this one fails on the arithmetic.
- **Does not prove:** that the core's mask ignores X/Y *given* an equal target - that is core
  behaviour (`motion_control.c:1017`), unchanged by this card.

### P6 - row 10 + R3: the clamp is the guard, and it bites

- **Proves:** "fires on a target one millimetre below the latched floor" and "does not fire on a
  legitimate one", on the helper that *is* the guard (D2/D4), plus the retract side of R3: a
  negative lift is clamped instead of trusted.
- **Input:** floor `-91.158`, travel `3.0f`:
  - **fires:** start `-89.158` -> unclamped `-92.158` (= floor − 1.000) -> expected `-91.158`;
  - **does not fire:** start `-87.658` -> unclamped `-90.658` (= floor + 0.500) -> expected
    `-90.658` unchanged;
  - **boundary:** start `-88.158` -> `-91.158` exactly -> `-91.158`, and the "clamped" flag must be
    **false** (the number was already legal);
  - **retract (R3):** from the touch `-91.158`, a lift of `+2.000` -> `-89.158`
    (= clearance above a touch 0.2 below the surface); a **negative** lift `mm = -5.0`
    (travel `+5.0`) -> unclamped `-96.158` -> expected `-91.158`.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  guard: a target 1.000 mm under the floor (-92.158) is clamped to -91.158
PASS  guard: a legitimate target 0.500 mm above the floor (-90.658) is untouched
PASS  guard: a target exactly on the floor (-91.158) is not reported as clamped
PASS  retract: a lift of +2.000 from the touch lands at -89.158 (clearance above the surface)
PASS  retract: a negative lift (-5.000) is clamped to the floor (-91.158), not -96.158
```
- **Pre-fix verdict:** **fails** (helper absent; and the tree's only guard, `:184-199`, is gated on
  `rapid && !isnan(z)`, which both traverse calls defeat by passing `NAN` - so the pre-fix answer to
  "does the guard fire on 1 mm below the floor" is *no code path even asks*). The `+2.000` retract
  row passes pre-fix and is a regression pin (`hm_move_up` today computes
  `sys.position[Z] / spm + mm`, `:239`, which for `mm = +2` is the same number).
- **Does not prove:** where the retract's X/Y come from - that is NG8 (P13).

### P7 - the reference probe: measured, first, and fail-closed (D1)

- **Proves:** D1's five claims that a host test cannot see (the plugin is not host-compilable), as
  source invariants, plus the host half of the floor arithmetic (P1).
- **Input:** the body of `hm_start_probe()` (`heightmap_plugin.c:498-…`), `hm_ref_mz`, the abort
  message text, and the `ref mz=` log line.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    hm_ref_mz is a measurement (sys.probe_position[Z_AXIS] / steps_per_mm, 1 assignment)
GUARD ok    probe floor is hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM (0 gc_get_offset in the floor expression)
GUARD ok    the reference probe precedes the first traverse (line 5xx < first hm_move_to)
GUARD ok    the reference probe is outside the if(hm_resume) block (re-measured on every run)
GUARD ok    a failed reference aborts before any traverse ("no contact at the reference point ..." + return)
GUARD ok    the run logs ref mz= travel= floor= depth= before anything moves
GUARD ok    hm_surface_machine is gone; hm_zero_mz feeds only the bootstrap floor and the log (0 hits)
```
- **Pre-fix verdict:** **all seven fail**: `hm_ref_mz` does not exist, there is no reference probe at
  all (`hm_start_probe` begins with preconditions then traverses, `:519-596`), the abort text is
  absent, the `ref mz=` line is absent, and `hm_surface_machine` **is** the guard input (`:187`).
  P7 is the case that would fail if the build implemented the floor without the reference - i.e. the
  case that keeps D2 from degenerating into "clamp to Z0", which is row 5 again.
- **Does not prove:** that the reference touch is at the area centre - by design it is at the head's
  current X/Y (the wizard's `move.center` put it there); section 7.

### P8 - the UI search window is 6.000, from the constant (D5)

- **Proves:** the user-visible number moved, and both places that use it (search and the miss
  return) format the **constant**, so editing `UI_PROBE_SEARCH_MM` cannot leave one of them behind.
- **Input:** `tests/test_ui_seq.c` **rewritten** where it hardcodes the number: assert the line
  equals the string built with `snprintf(..., "G91 G38.3 Z-%.3f F50", UI_PROBE_SEARCH_MM)` and that
  the same formatted number appears in the miss return. Also assert `UI_PROBE_SEARCH_MM == 6.0f`
  **once** (the value), so a build that only changes the literals fails.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  probe.z: the search window is the constant (G91 G38.3 Z-6.000 F50)
PASS  probe.z: a miss returns the head by the same window (G91 G0 Z6.000 F300)
PASS  probe.z: the window is 6.0 mm (was 20.0)
```
- **Pre-fix verdict:** **fails** - the plan emits `Z-20.000` (`ui_seq_plan.h:22`,
  `ui_seq_plan.c:77`) and the test's three literal sites (`tests/test_ui_seq.c:104,110,122`) assert
  it, so the suite is **green** today on the wrong number. That is the point: a case that asserts
  "the search line contains `G38.3`" passes pre-fix and proves nothing about the window.
- **Existing tests that must move:** `tests/test_ui_seq.c:104` (`Z-20.000`), `:110`
  (`Z-20.000`), `:122` (`G91 G0 Z20.000`), and the stale comment `:47` (`G38.2`).
- **Does not prove:** that 6 mm reaches the board - that is a machine question (P16).

### P9 - the three pinned properties of the UI probe (D5)

- **Proves:** the properties card `bugfix-heightmap-probe-shipped` pinned, at the numbers this card
  leaves behind. Two of them have **no assertion in the tree today** (F4), so they are added here.
- **Input:** `tests/test_ui_seq.c`, walking **all five steps** of `UI_SEQ_PROBE_Z`:
  (a) with `probe_found = true`, `mz = wco_z` : the first step that produces a line moving Z is
  step 0 and that line is the `G38.3` search; steps 1..4 produce no line before it;
  (b) with `probe_found = false`, `mz = wco_z + 1.5f`: no line **in any step** matches `G10`, and
  step 3 is `G91 G0 Z6.000 F300`;
  (c) the search line matches `^G91 G38\.3 Z-[0-9.]+ F[0-9]+$` and is **identical** for
  `mz = -90.958`, `-88.958`, `-85.058` (no Z0 assumed, no absolute target).
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-6.000 F50)
PASS  probe.z: a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)
PASS  probe.z: a missed probe returns the head by the travelled window (G91 G0 Z6.000 F300)
PASS  probe.z: the search line is relative and does not depend on mz (identical at -90.958, -88.958, -85.058)
```
- **Pre-fix verdict:** **the firmware halves of (a), (b) and (c) already pass** - `G38.3`, the
  `probe_found` gate (`ui_seq_plan.c:85-95`) and `G91` are in the tree, and two of the four lines
  above do not exist as assertions at all. **This case is a regression pin, and the plan says so.**
  The cases that **fail** on the pre-fix tree are its neighbours: P8 (20.000 vs 6.000) and P11/P12
  (the mocks). A plan that counted P9 as evidence for D5 would be claiming a green case as a fix.
- **Does not prove:** that the page's sequence runner (`main/ui_seq.c`) commits steps in the same
  order it plans them - it is one line per tick by construction (`ui_seq_peek`/`ui_seq_commit`) and
  no case in scope changes it.

### P10 - the page's numbers follow the constant (drift guard)

- **Proves:** the design's operator-facing text change cannot drift from the firmware. This is the
  case DONE-WHEN asks for: "make sure a case fails if the page text and the constant drift apart".
- **Input:** `main/ui_seq_plan.h` (`UI_PROBE_SEARCH_MM`), `main/index.html`'s `wizProbeStep()`
  template (`:3273-3274`), and the served copy `main/app_assets.h`.
- **Expected:** the guidance number is `UI_PROBE_SEARCH_MM - 1` (the "jog to ≤ N mm" sentence, i.e.
  **5**) and the search number is `UI_PROBE_SEARCH_MM` (**6**); the template contains no `20 mm`; the
  served page carries the same two numbers. The unrelated `20 mm` at `main/index.html:895`
  (calibration page, a different move) is **out of the grep's scope by construction**: the guard
  reads only the `wizProbeStep` template.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    page probe text follows the constant (jog <= 5, search 6, UI_PROBE_SEARCH_MM 6.0f)
GUARD ok    no 20 mm in the probe-step guidance (0 hits in wizProbeStep)
GUARD ok    the served page carries the same probe numbers (app_assets.h 1 == index.html 1)
```
  Failure lines (`exit 1`):
  `GUARD FAIL  page probe text does not follow the constant (page says jog <= 20 / search 20, UI_PROBE_SEARCH_MM is 6.0f)`
  `GUARD FAIL  the served page is stale (app_assets.h 0 vs index.html 1) - run python3 scripts/gen_assets.py`
- **Pre-fix verdict:** **fails** - the page says `≤ 20 mm` and `up to 20 mm`
  (`main/index.html:3273-3274`) while the message it *should* match is about to become 6. If the
  build edits `ui_seq_plan.h` alone, this guard fails and names the page line; if the build edits
  the page alone, it fails with `UI_PROBE_SEARCH_MM is 20.0f`. Either drift is caught.
- **Deliberately not asserted:** the rest of that sentence ("retracts 2 mm") - a page literal the
  design does not template (the previous plan's F5; here it happens to equal
  `PCB_CLEARANCE_MM`). Section 7.

### P11 - the wizard mock follows the firmware (browser)

- **Proves:** D8's browser half of D5 ("the wizard's miss case still returns the head and does not
  alarm") *and* F5's three divergences, which is what makes the browser half possible at all.
- **Input:** `scripts/test_wizard_flow.mjs` with its own mock on the probe step:
  1. `machine.mz = machine.surface_mz + 2.0` -> press `#wizprobe` -> the sent lines;
  2. `machine.mz = machine.surface_mz + 10` (beyond the 6 mm window) -> press again -> the sent
     lines, `machine.probe_ok = 0`, and the recorded miss reason.
- **Expected:** the search line is `G91 G38.3 Z-6.000 F50` built from **one** JS constant; on a
  miss there is **no** `G10` in the sent lines, the head is returned by `G91 G0 Z6.000 F300`, the
  controller is **not** `Alarm`, and `machine.mz` equals the height it started from.
- **Run:** `wizard`
- **Expected / literal PASS:**

```
PASS  probe mock: the search window is the firmware constant (G91 G38.3 Z-6.000 F50)
PASS  probe mock: a miss sends no G10 and returns the head by the window (G91 G0 Z6.000 F300)
PASS  probe mock: a miss leaves the controller Idle and the head where it started (mz -80.958 -> -80.958)
PASS  probe mock: a contact still zeroes Z and retracts the clearance (G10 L20 P1 Z0, mz -88.958)
```
- **Pre-fix verdict:** **fails** - the mock hand-writes `Z-20.000` (`:79`), pushes
  `G10 L20 P1 Z0` unconditionally (`:81`) and fills the retract with `G90 G53 G0 Z<clearance>`
  (`:214-219`) instead of the travel return. The existing miss check
  (`test_wizard_flow.mjs:1808-1822`) passes today because it asserts only "reports it, does not
  alarm, does not zero" - it never looks at the sent lines, which is why the 20 mm and the `G10`
  survived.
- **Ripple this case forces:** the mock needs the same `probe_found` gate as `ui_seq_plan.c:85`.
  That is a **test-file** change; no product line moves.
- **Does not prove:** anything about the real controller (P16).

### P12 - the controller mock follows the firmware, and the command map says so (F4/F6)

- **Proves:** the mock the page sweep and the live scripts use models a `G38.3` probe: it emits it,
  it parses it, a miss is information (no `ALARM:5`), the head is returned, and no `G10` is sent.
  This is the ripple F4 recorded as still open after the previous card.
- **Input:** `scripts/lib/mock-controller.mjs` (emitter `:49-53`, parser `:100-110`) and the sweep
  that regenerates `docs/UI_COMMANDS.md`.
- **Expected:** the emitted probe line is `G91 G38.3 Z-6.000`; the parser matches `G38.3`; a miss
  sets no alarm, sends no `G10`, and leaves the head at the height it started from; the page sweep
  completes and the Probe Z row of `docs/UI_COMMANDS.md` carries `G38.3` and the 6 mm window.
- **Run:** `sweep`, `guard`
- **Expected / literal PASS:**

```
GUARD ok    controller mock emits G38.3 and models a miss as no alarm (0 hits of G38.2)
GUARD ok    controller mock parses the window it emits (G38.3 regex present, one constant)
GUARD ok    the generated probe command map carries G38.3 and the window (docs/UI_COMMANDS.md:43)
```
  and from the sweep: `18/18 pages walked, <N> actions captured → docs/UI_COMMANDS.md` (unchanged
  18 pages; the sweep must not lose an action).
- **Pre-fix verdict:** **fails** - the mock emits `G91 G38.2 Z-<dist>` and sets
  `state.state = 'Alarm'; state.alarm = 5` on a miss (`:100-110`), and the generated
  `docs/UI_COMMANDS.md:43` shows `G91 G38.2 Z-10.000`. A case that only asserted "the page's Probe
  Z button sends something" passes pre-fix; this one does not.
- **Does not prove:** that the page's own sequence runner matches this mock - P11 covers the other
  mock, `ui_seq.c` is the firmware, and no case here compares the two line for line (section 7).

### P13 - row 10's wiring and R3's retract (source guards)

- **Proves:** the guard is *placed* where the descending happens, and the retract reads the machine
  position: `hm_move_to` clamps a supplied Z to the floor and logs it; the unreachable
  `rapid && !isnan(z)` branch is deleted rather than left as decoration; `hm_move_up` seeds its kept
  axes from `sys.position` and clamps a negative argument.
- **Input:** `hm_move_to()` (`heightmap_plugin.c:153-231`) and `hm_move_up()` (`:232-264`).
- **Expected:** `hm_move_to` compares the built machine Z against `floor_mz` and, when it clamps,
  emits `hm_log("move … clamped to floor …")`; the string `rapid && !isnan` occurs **0** times in
  `main/heightmap_plugin.c`; `hm_move_up` contains no `memcpy(target, gc_state.position` and seeds Z
  from `sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm` (or `hm_machine_now`) plus a
  `hm_probe_target_clamped(...)` with the negated argument.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    hm_move_to clamps a supplied Z to the floor and logs it (1 clamp, 1 "clamped to floor" line)
GUARD ok    no unreachable rapid-descent branch remains (0 hits of "rapid && !isnan")
GUARD ok    hm_move_up seeds the kept axes from the machine position (0 gc_state.position reads)
GUARD ok    hm_move_up clamps its argument (hm_probe_target_clamped present, floor_mz passed)
```
- **Pre-fix verdict:** **fails on all four**: the branch is present (`:184`), there is no clamp, the
  log line does not exist, and `hm_move_up` starts with `memcpy(target, gc_state.position, …)`
  (`:238`) - R3 itself.
- **Does not prove:** the clamp's *value* - P6 does, on the same helper the guard requires.

### P14 - the abort message and the page name the bound the code implements (F7)

- **Proves:** the precondition change is visible to the operator and cannot drift from
  `hm_z_window_ok`.
- **Input:** `main/heightmap_probe.h`'s `up_max`/`down_max`; the abort text at
  `heightmap_plugin.c:525`; the heightmap step's guidance in `main/index.html`.
- **Expected:** `down_max == 0.0f` and `up_max == 6.0f`; the abort message states both bounds
  ("within 6 mm above the surface (Z0), not below it") and contains the same `6`; the page's
  heightmap-step guidance carries the same bound. The guard **computes** the number from the header
  and fails if either string carries a different one.
- **Run:** `guard`
- **Expected / literal PASS:**

```
GUARD ok    the abort message states the window the code implements (6 up, 0 below)
GUARD ok    the page's heightmap guidance states the same bound (not below Z0, 6 mm above)
```
  Failure lines:
  `GUARD FAIL  the abort message says 0.5 mm below but hm_z_window_ok refuses below 0 - edit both`
  `GUARD FAIL  the page's heightmap guidance does not name the start bound (found: none)`
- **Pre-fix verdict:** **fails** - `down_max = 0.5f` while the message promises only "6 mm above",
  and the page has no grid-start guidance at all (F7). The message half fails on the pre-fix tree
  too (it says 6 up but the code allows 0.5 down - the over-promise F7 describes).
- **Note for the build:** the page sentence is *new text* (F7). If review decides the page should
  not gain it, the design must lose D9's sentence in the same commit; a guard must never enforce
  prose nobody approved.

### P15 - the gate

- **Run:** `all`
- **Expected:** `tests/run_host_tests.sh` green **with** the new assertions in
  `tests/test_heightmap_probe.c`, `tests/test_heightmap_frames.c`, `tests/test_ui_seq.c` and the
  extended `tests/test_source_invariants.sh`; then the walkthrough; then the sweep.
- **Literal PASS:**

```
GUARD 24 ok, 0 failed
…
ALL TESTS PASSED
```
- **Pre-fix verdict:** n/a (wrapper). Listed because a plan that does not name the entry point ships
  cases nobody runs (`tests/run_host_tests.sh:26` is the only place the guards are called).

### P16 - bench: the physical half (NOT RUN)

Every row below needs a real controller with a probe; **there is none on the LAN in this
environment, so this case is reported `NOT RUN`, never "passed"**, and must not be counted in the
card's evidence.

| what | how it would be checked | expected |
|---|---|---|
| the reference touch exists and is logged | probe a run on a real PCB, then `curl -s $B/api/hmlog` | the first line is `ref mz=-… travel=3.00 floor=-… depth=0.20` before any `move` line |
| a failed reference aborts before any traverse | lift the head 20 mm above the copper, start a run | `HM: no contact at the reference point - check the clip, jog lower and retry`, **no** X/Y motion in `/api/hmlog` |
| a miss from the clearance scratches 0.200 | deliberately lower the head so one grid point cannot reach | the `pt` line's `touch_mz` is `ref - 0.200`, the bit shows no 1 mm scar |
| the worst legal start, `+6` | start a run 6 mm up | miss targets end ~3 mm above the surface, not in it |
| `-0.5` is refused | start a run 0.5 mm below Z0 | the run refuses with the abort message and moves nothing |
| the UI window on hardware | Probe Z with the clip off | the search stops after ≤ 6 mm (≤ 7 s at 50 mm/min), head returns, no `ALARM` |

Literal report line: `NOT RUN - no controller on the LAN (P16 a..f)`.

---

## 4. The ripples: which existing test / page text / mock must move, and who catches a drift

### 4.1 The user-visible number `20 -> 6` (`UI_PROBE_SEARCH_MM`)

| site | what it says today | must become | caught by |
|---|---|---|---|
| `main/ui_seq_plan.h:22` | `#define UI_PROBE_SEARCH_MM 20.0f` | `6.0f` | P8 (value), NG10 |
| `main/ui_seq_plan.c:77,92` | formats the constant (already) | unchanged | NG10 (both sites use it, 0 literals) |
| `tests/test_ui_seq.c:104` | `strstr(line, "Z-20.000")` | the formatted constant | P8 |
| `tests/test_ui_seq.c:110` | `strstr(line, "Z-20.000")` | the formatted constant | P8 |
| `tests/test_ui_seq.c:122` | `strstr(back, "G91 G0 Z20.000")` | the formatted constant | P8 |
| `main/index.html:3273` | "jog Z down until the tip is ≤ 20 mm above the surface" | "≤ 5 mm" (window − 1) | P10 |
| `main/index.html:3274` | "it searches down (up to 20 mm)" | "(up to 6 mm)" | P10 |
| `main/app_assets.h` (served copy) | stale by construction | regenerate `python3 scripts/gen_assets.py` | P10 |
| `scripts/test_wizard_flow.mjs:79` | hand-written `Z-20.000` | one JS constant = the window | P11, NG11 |
| `scripts/test_wizard_flow.mjs:81,214-219` | unconditional `G10`; clearance retract on a miss | `probe_found` gate; `G91 G0 Z<window>` | P11 |
| `scripts/test_wizard_flow.mjs:1873` | comment "20 mm search window" | comment | no case (comment) |
| `scripts/lib/mock-controller.mjs:49-53,100-110` | `G38.2`, unconditional `G10`, `Alarm 5` on a miss | `G38.3`, gate, no alarm, head returned | P12, NG12 |
| `docs/UI_COMMANDS.md:43` | generated: `G91 G38.2 Z-10.000` | regenerated: `G91 G38.3 Z-6.000` | P12, NG12 |
| `docs/FLOWS.md:55` | prose: `G91 G38.2 Z-<dist>` | `G38.3`, the window | **no case** (prose; section 7) |
| `main/index.html:895` | "vertical axes use a short 20 mm move" | **do not touch** (calibration page, a different move) | P10's grep is scoped to `wizProbeStep` |

### 4.2 The operator-facing precondition `-0.5 -> 0` (`hm_z_window_ok`'s lower bound)

| site | what it says today | must become | caught by |
|---|---|---|---|
| `main/heightmap_probe.h:21` | `up_max = 6.0f, down_max = 0.5f` | `down_max = 0.0f` | P3, P14 |
| `tests/test_heightmap_probe.c:19-22` | four window cases, none at `-0.5` | **gains** `-0.5` refused, `0.001` allowed, `6.01` refused | P3 |
| `main/heightmap_plugin.c:525` | "bring Z within 6 mm above the surface (Z0) before probing" (over-promises 0.5 today) | "within 6 mm above the surface (Z0), not below it" | P14 |
| `main/index.html` heightmap step | no grid-start bound at all (F7) | one sentence naming the bound | P14 |
| `docs/DESIGN_PROBE_SAFETY.md:47-50,204-206`, `docs/FIXBUG.md` rows 5/6 | the design's text | the D10 step-6 state update | review, not a case |

Nothing in the suite asserts `-0.5` as **allowed** (`tests/test_heightmap_probe.c:22` asserts only
`-2.0` refused), so the tightening deletes no existing assertion - which is exactly why F3 calls the
hole out: a case had to be **added** for the change to be visible at all.

---

## 5. What each case does on the CURRENT tree (the pre-fix verdict)

A case that passes on code without the fix is not evidence. One line per case; where a case (or a
row of it) passes today, the plan says so and names the failing case next to it.

- **P1** - pre-fix: no `hm_probe_floor` (compile error) and the depth sits inside the travel
  `#ifndef` with 0 uses -> **fails**.
- **P2** - pre-fix: the `+6`/`+5` rows **pass** (control rows: no clamp needed, and `start - travel`
  is what the tree computes). The `+2`/`+0.5`/`0` rows and the sweep **fail** on the number
  (`-91.958 … -93.958`, i.e. 1…3 mm into the board). **The case that would fail pre-fix if the
  table had only `+6`: P4** - and that is why P4 is separate, with the 0.200/1.000 numbers named.
- **P3** - pre-fix: `hm_z_window_ok(-0.5f)` returns **true** -> **fails**; `6.01`/`20`/`-2` rows
  pass as regression pins.
- **P4** - pre-fix: target `-91.958` = 1.000 mm below the surface -> **fails on the number**. The
  strongest case in the plan.
- **P5** - pre-fix: X `-430.0000`, Y `-240.0000` (`target[i] += gc_get_offset(i)`), and no helper to
  assert on -> **fails on the arithmetic**, not on a missing assertion.
- **P6** - pre-fix: no helper, and the only guard is gated on `rapid && !isnan(z)` which `NAN`
  traverses defeat -> **fails**; the `+2` retract row passes and is labelled a pin.
- **P7** - pre-fix: no `hm_ref_mz`, no reference probe, no abort text, no `ref mz=` line, and
  `hm_surface_machine` **is** the guard input -> **all seven guards fail**.
- **P8** - pre-fix: the plan emits `Z-20.000` and **the suite is green on it** (the three literal
  sites assert the wrong number) -> the new assertion **fails**.
- **P9** - pre-fix: the firmware halves **pass**; two of the four assertions do not exist yet
  (F4). **This case is a regression pin, not this card's evidence**; the neighbouring failing cases
  are P8 (number) and P11/P12 (mocks).
- **P10** - pre-fix: page says 20/20 against a constant about to be 6 -> **fails** both the number
  and the "no 20 mm" check.
- **P11** - pre-fix: mock sends `Z-20.000`, sends `G10` on a miss, and retracts to the clearance
  instead of the travelled return -> **fails**.
- **P12** - pre-fix: `mock-controller.mjs` emits `G38.2` and alarms on a miss; `UI_COMMANDS.md`
  shows `G38.2 Z-10.000` -> **fails**.
- **P13** - pre-fix: the dead branch is present (`:184`), no clamp, no log, `hm_move_up` reads
  `gc_state.position` -> **all four fail**.
- **P14** - pre-fix: `down_max = 0.5f` against a message that only promises "6 mm above", and no
  page guidance -> **fails**.
- **P15** - wrapper, n/a.
- **P16** - **NOT RUN** (no controller). Never counted as passed.

---

## 6. Which cases are host-testable, which need a guard, which need the browser, which are bench

| class | cases | why this class |
|---|---|---|
| **host** (`tests/run_host_tests.sh`) | P1, P2, P3, P4, P5, P6, P8, P9 | pure arithmetic and the pure sequence planner. `heightmap_plugin.c` **cannot** be compiled on the host (grbl, FreeRTOS, the planner - the previous plan's section 4), so everything that lives in the plugin is either a header helper (host) or a source fact (guard). |
| **guard** (`tests/test_source_invariants.sh`) | P1, P5, P7, P10, P12, P13, P14 | call sites, ordering inside a function, one definition, "which variable feeds this number", and the page/mock/C drift. Labelled `GUARD`, not `PASS`: a guard is weak by construction and says so. |
| **browser mock** (`test_wizard_flow.mjs`, `test_all_pages.mjs`) | P11, P12 | the page's own behaviour and the two mocks. P11 is the only place the operator-visible miss path (no `G10`, head returned, no alarm) is exercised end to end. |
| **bench** (**NOT RUN**) | P16 | a real probe, a real clip, a real 0.2 mm scratch, the `/api/hmlog` of a failed run. |

Host cases that **need a guard to be complete** (they assert a helper the plugin might not call):
P2, P4, P6 -> P13's guards and NG2; P5 -> NG1. A host case alone proves the arithmetic exists, not
that the firmware uses it - that is R2's lesson in `docs/FIXBUG.md`.

### 6.1 The fourteen new guards, by name (expected `GUARD 24 ok, 0 failed`)

The existing script prints `GUARD ok    <text>` (four spaces) and 10 lines today; this card adds
NG1..NG14 to `tests/test_source_invariants.sh`, each printed in the same shape.

| id | case | the invariant, in one line |
|---|---|---|
| NG1 | P5 | `hm_probe_z` builds its target with `hm_probe_target()` (1 call), reads no `gc_get_offset`, hands that array to `mc_probe_cycle()`, calls `gc_sync_position()`, and no longer writes back with `memcpy(gc_state.position, work` |
| NG2 | P2, P4 | the probe floor expression is `hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM` with 0 `gc_get_offset` in it; `hm_surface_machine` is gone and `hm_zero_mz` feeds only the bootstrap floor and the log |
| NG3 | P7 | `hm_ref_mz` is assigned from `sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm`, once |
| NG4 | P7 | the reference probe precedes the first `hm_move_to(` in `hm_start_probe()` and is **outside** the `if(hm_resume)` block |
| NG5 | P7 | the abort text is verbatim `no contact at the reference point - check the clip, jog lower and retry` and the block returns before any traverse |
| NG6 | P7 | the `ref mz=%.3f travel=%.2f floor=%.3f depth=%.2f` log line exists and is emitted before the first move |
| NG7 | P13 | `hm_move_to` clamps a supplied Z to `floor_mz` and logs `clamped to floor`; `rapid && !isnan` has 0 hits |
| NG8 | P13 | `hm_move_up` reads no `gc_state.position`, seeds Z from `sys.position/steps` (or `hm_machine_now`), passes `floor_mz` to a clamp |
| NG9 | P1 | `hm_probe_floor` and `hm_probe_target_clamped` are defined in `main/heightmap_probe.h`; `HEIGHTMAP_PROBE_DEPTH_MM` is used at least once and has its own `#ifndef` (F2) |
| NG10 | P8 | `UI_PROBE_SEARCH_MM` is `6.0f`; both `ui_seq_plan.c` probe sites format it; 0 hits of `Z-20`/`Z20` in `main/ui_seq_plan.c` |
| NG11 | P10, P11 | page probe text numbers are `window - 1` and `window`; no `20 mm` in `wizProbeStep`; the served copy matches; the wizard mock's JS constant equals the C window; no `Z-20.000` anywhere in `scripts/` |
| NG12 | P12 | `mock-controller.mjs` has 0 hits of `G38.2`, parses the `G38.3` it emits, formats the window from one constant equal to the C one; the generated `docs/UI_COMMANDS.md` Probe Z row carries `G38.3` and the window |
| NG13 | P14 | `hm_z_window_ok`'s `down_max` is `0.0f` and `up_max` is `6.0f`, and the plugin's abort message states the same two bounds |
| NG14 | P14 | the page's heightmap-step guidance names the start bound, with the same number NG13 computes (F7: new text; if review drops the sentence, drop NG14 in the same commit) |

Every one of the fourteen **fails on the current tree** (`grep`/`python` over the files as they
stand), which is the test that a guard is worth writing at all.

---

## 7. Deliberately not asserted, and what that costs

| not asserted | why | who will assert it |
|---|---|---|
| whether `HEIGHTMAP_PROBE_DEPTH_MM = 0.2` is the *right* floor | a policy number (a PCB deviates ~0.1 mm); the design picks it and D9 contains the false-miss risk | nobody in the suite; bench experience (P16) |
| whether `HEIGHTMAP_PROBE_TRAVEL_MM = 3.0` reaches a real board | a machine/geometry question | bench (P16) |
| that the reference touch is at the **area centre** | by design it is at the head's current X/Y; the wizard's `move.center` puts it there and no line changes | the wizard's existing `move.center` checks; not this card |
| the compensation arithmetic, `hm_mc_line`, the map format, `heightmap.c`'s `ref_z` | D6: unchanged, and pinned by the previous card's `tests/test_heightmap_frames.c` / `test_heightmap_live.c` | unchanged suite |
| `heightmap_plugin_load_text`'s single offset addition, `hm_report_status`'s display conversion | D7 accepts both by name; changing either changes a map value or a display | review of D7's table |
| the absolute stored origin after a probe (`WIZ.wosZ = mz + clearance`, R4) | recorded, not adjudicated; out of scope | the R4 card |
| the page's "retracts 2 mm" literal inside the probe guidance (F5 of the previous plan) | the design does not template that sentence; it happens to equal `PCB_CLEARANCE_MM` **today** | nothing - a future card that templates the paragraph |
| two-stage fast/slow descent | rejected in D5 as a future option | a future design |
| that `main/ui_seq.c` (the runner) commits steps in the order it plans them | one line per tick by construction; not touched | nothing |
| that the two mocks and `ui_seq_plan.c` produce **identical** line sequences | P11/P12 assert the properties, not a diff of two implementations; a line-for-line comparison would fail on cosmetic formatting and would couple the tests to the mock's prose | a future "one planner for the mocks" card |
| the prose in `docs/FLOWS.md:55` / `docs/UI_COMMANDS.md` beyond the guard's two facts | documentation; `UI_COMMANDS.md` is **generated** by the sweep (NG12 checks its Probe Z row, which is the part that cannot be hand-edited) | review |
| the unrelated `20 mm` at `main/index.html:895` | a different feature (per-axis calibration move) | nothing; P10 scopes its grep to the probe template |
| rows R1, R2, R4, R5, R6 of `docs/FIXBUG.md` | recorded-not-fixed, out of this card | their own cards |

### And the one thing this plan cannot fix

`docs/DESIGN_PROBE_SAFETY.md` D8's row-9 mechanism (F1) cannot satisfy the card as written. If the
build follows D8 literally and composes the probe target **inside the test**, P5 compiles and
passes while the plugin could still drag X/Y - a green case certifying a policy the firmware does
not run, which is the exact failure `docs/FIXBUG.md` R2 records. P5 and NG1 are written so that
outcome **fails**: the array must come from product code, and the guard must see `hm_probe_z` call
it.
