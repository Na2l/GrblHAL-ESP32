# Test plan: heightmap / probe fixes (card `bugfix-heightmap-probe-shipped`)

Card: `hm-probe-test-plan`. Written in parallel with `hm-probe-build`, from
`docs/DESIGN_HM_PROBE.md` **v3** (decisions D1-D7, evidence matrix section 10) and
`docs/FIXBUG.md`.

Plan version: **v3**. Section 0's findings F1, F2 and F6 are now design v3 (T1, T2, T3); F3 and
F7 are recorded there as open rows (T4, 8.2). C9 and the new C13 are the row-11 pair this plan
owes the card: C9 asserts the data, C13 asserts the wiring.

Scope rule, stated once and applied to every case below: **FIXBUG.md rows 5, 6, 9 and 10 are
open**. No case in this plan asserts a probe floor, a probe clamp, a `hm_probe_z` target, or the
descent guard. A case that needs one of those to pass is a bug in the case, not in the build
(design section 8, `heightmap_plugin.c:300,288,194`).

Everything here is read from the tree, not guessed: line numbers are the ones in the files at the
time of writing.


> **Errata (added after execution - see `docs/TESTRUN_HM_PROBE.md` for the literal evidence).**
> The cases below are kept as approved; these six points are what running them exposed.
>
> 1. **C2's expected numbers were wrong.** The mock retracts by the number it reports, so with
>    `clearance_mm = 2.5` the probe ends at `mz = -88.458` and `wosZ = -85.958` (the plan said
>    `-88.958`/`-86.458`, i.e. the 2.0 retract). The case passed on the values actually produced.
> 2. **C4 and C5 each promise an assertion that is not in the suite.** `tests/test_ui_seq.c` has
>    no "nothing moves before the search" assertion and no "no `G10` in any step" assertion
>    (`grep -c` = 0 for both). C4 is still proven end-to-end by the browser check
>    (`probeAt 0 before: []`); C5 by the existing step-3 assertion plus an out-of-tree run
>    (5 steps, 4 lines, 0 matching `G10`). The two in-tree assertions are a **follow-up**, not
>    delivered by this card: re-adding a `G10` to the miss path would still leave the suite green.
> 3. **C7 prints `-90.9583`**, not `-90.9580` (steps rounding from `-90.958 x 641.03`), inside the
>    planned tolerance.
> 4. **Line numbers drifted** (the guards print the true ones): `motion_defaults.h:20`, traverse
>    calls `586,598`, `failed:` `652`, resume `556`, and the guard tally is `GUARD 10 ok`.
> 5. **C9's "zero product lines change" holds for this card**, but `heightmap_resume_begin()` is
>    newer than HEAD - it is earlier uncommitted work in this tree, not something the build added.
>    Comparing against `HEAD` alone makes it look like a deviation; it is not.
> 6. **C11(b) was NOT RUN** (no controller on the LAN) and must never be counted as passed.

---

## 0. The seven things this plan cannot fix, and does

Read this before the cases. Each one is a place where the v2 design, the mocks or an existing
assertion does not agree with the tree. The cases are written against the tree, and each finding
says which case it lands in.

| # | finding | evidence | lands in |
|---|---|---|---|
| F1 | **The page does not poll `/api/status`.** *(now design v3, T1)* D1 (v2, section 1) puts `clearance_mm` on `/api/status`. The page polls `/api/poll`: `main/index.html:1333`, `:1804`, `:4602`; route `main/ui.c:1793`. `/api/status` (`main/ui.c:660-724`, route `:1763`) appears **zero** times in `index.html`. Both mocks implement `/api/poll` and neither implements `/api/status`. If `clearance_mm` is added to `/api/status` only, the page keeps its fallback and C2 fails - correctly. The field must ride on **`/api/poll`** (putting it on both is harmless). | `grep -c "api/status" main/index.html` = 0 | C2, C3 |
| F2 | **D2's local list is wrong for `off`.** *(now design v3, T2)* Section 2 says delete the locals `off`, `depth`, `retract`. `depth` and `retract` become unused (`tests/test_heightmap_probe.c:26,31,32,34,39,40`), but `off` is still used by the **kept** section 5: `float bad_dz = 5.0f - (-off);` (`:44`). Deleting `off` breaks the compile; the trim is green with `depth` and `retract` removed and `off` kept (or `:44` rewritten with the literal `-98.866f`). | `tests/test_heightmap_probe.c:44` | C8 |
| F3 | **A live assertion contradicts the constant.** *(recorded as design T4)* `scripts/test_wizard_flow.mjs:736` requires the message text `retracted 1 mm`; `main/index.html:3342` renders `${PCB_RETRACT_MM} mm` with `2` (`:1818`). The check cannot pass as written and must be replaced, not kept alongside C2. | `:736` vs `:3342` | C2 |
| F4 | **The mocks model the pre-fix probe.** `scripts/lib/mock-controller.mjs:49` emits `G91 G38.2` and alarms on a miss; `ui_seq_plan.c:77` emits `G91 G38.3 Z-20.000`. Both mocks emit `G10 L20 P1 Z0` unconditionally (`mock-controller.mjs:51`, `test_wizard_flow.mjs:79`), so **no browser case can assert "a miss sends no G10"** until the mock gates that line on contact. C5 is host-only for that reason. | the two mock files | C5, section 4 |
| F5 | **The page still carries a bare retract number in help text**: `main/index.html:3265` "stops on contact, zeroes Z there and retracts 2 mm". D1 seeds the constant in `WIZ.wosZ` and the message; it does not template that paragraph. So "the page contains no retract literal" is false, and C3's guard deliberately excludes it. | `main/index.html:3265` | C3, section 4 |
| F6 | **The R4 log guard's field list in D6 is one short.** *(now design v3, T3)* Section 6 names `mz=`, `start_mz=`, `touch_mz=`. The abort line formats **`touched=%.3f`** from `sys.position[Z_AXIS]` (`heightmap_plugin.c:616`). A guard that only knows the three names silently skips that call. | `heightmap_plugin.c:616` | C11 |
| F7 | *(recorded as design 8.2)* `WIZ.wosZ = after.mz + clearance` (`index.html:3341`) makes the stored origin `surface + 2 x clearance` (with the mock's numbers: `-88.958 + 2.5 = -86.458`, surface `-90.958`). Whether that sign is right is **a separate question this card does not adjudicate** (no motion change). C2 therefore asserts that the number the page *uses* is the firmware's, not that the absolute stored origin is correct. Do not "fix" the case to assert `surface`. | `index.html:3341`, `wcsSave()` sites `:1872`,`:1944` | C2 |

---

## 1. How every case is run

| token | command |
|---|---|
| `host` | one host binary, built and run the way `tests/run_host_tests.sh` does it: `cc -std=c99 -Wall -Wextra -Werror -I main tests/<t>.c <srcs> -lm -o /tmp/<b> && /tmp/<b>` |
| `host-all` | `tests/run_host_tests.sh` (every host binary; exit 0, and each binary must print `OK (0 failures)`) |
| `guard` | `tests/test_source_invariants.sh` (new, design D4; exit 0). Every line is labelled `GUARD` - these are source guards, not tests, and the label says so. |
| `browser` | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_wizard_flow.mjs` (`scripts/test_all.sh:16-19` sets the same env) |
| `bench curl` | `curl` against the board on the LAN, e.g. `B=http://192.168.1.66`. Needs a real controller; **not in CI** and named as such in every case that uses it. |
| `all` | `scripts/test_all.sh` (host + CAM helper + walkthrough + page sweep) |

The new host binaries (`tests/test_heightmap_frames.c`, `tests/test_hm_ring.c`) and the guard
script must be **added to `tests/run_host_tests.sh`**, otherwise `host-all` is green while the new
cases never ran. A case that is not in the entry point is not covered.

---

## 2. Summary table

| id | proves (FIXBUG row / design) | input | expected result | how | PASS (literal) |
|---|---|---|---|---|---|
| C1 | row 1 / D1: the clearance number has one C definition | `main/*.h main/*.c`, `main/index.html` | exactly one `#define PCB_CLEARANCE_MM`; retired names gone | guard | `GUARD ok  clearance constant defined once (main/motion_defaults.h:1)` |
| C2 | row 1 / D1 + R2: the number the page **uses** is the firmware's | walkthrough with the mock reporting `clearance_mm: 2.5` | message shows `2.5`; `WIZ.wosZ - mz == 2.5`; the `/wcs.json` POST carries that Z | browser | `PASS  clearance: the page prints the firmware clearance (2.5)  (Z zeroed at the surface, retracted 2.5 mm.)` |
| C3 | row 1 / D1: a page-side second number cannot come back | the page's fallback and the constant; the served copy in `app_assets.h` | fallback numerically equal to the C define; seeded line present in the served page | guard | `GUARD ok  page fallback equals the C constant (2.0 == 2.0f)` |
| C4 | **row 2**: the first motion of `probe.z` is the G38.3 itself | `ui_seq_plan()` steps 0..4; then a real probe press | no Z-moving line before the search; first motion is `G91 G38.3 Z-20.000` | host + browser | `PASS  probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-20.000 F10)` |
| C5 | **row 3**: a miss leaves `probe_found` false, sends no `G10`, returns the head | `probe_found = false`, full 5-step plan | no `G10` in any step; step 3 is `G91 G0 Z20.000 F300` | host | `PASS  a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)` |
| C6 | **row 7**: the grid traverse to the first point carries X/Y only | `heightmap_plugin.c:596,608`; then the frames helper with `z = NAN` | 2 of 2 traverse calls pass `NAN`; kept Z equals machine Z | guard + host | `GUARD ok  traverse calls pass NAN for z (2/2: heightmap_plugin.c:596,608)` |
| C7 | **row 8**: keep-Z does not add the offset twice | fake `sys.position`, offsets X-215 / Y-120 / Z-90.958 | keep: Z stays `-90.958`, not `-181.916`; each offset applied exactly once | host | `PASS  keep: machine Z -90.9580 stays -90.9580 with offset -90.9580 (not -181.9160)` |
| C8 | D2: the dead-helper test no longer certifies a policy the firmware does not use | the trimmed `tests/test_heightmap_probe.c` | 6 PASS lines, no "floor"/"clearance machine" line anywhere; helpers absent | host + guard | `PASS  the old -offset guard value (-93.9) is refused` … `OK (0 failures)` |
| C9 | **row 11**: a failure after N points keeps them and resumes at N | 3x3 grid, 4 points, then `complete()` and `resume_begin()` | `Invalid`, `count` still 4, `heightmap_get()` NULL, resume re-enters Probing at 4 | host | `PASS  partial: the 4 measured points are kept (count 4)` |
| C10 | row 12 / D6: the ring is 24 deep, oldest-first, wrappable, truncating, JSON-shaped | 5 lines, then 30 lines, then 24 maximal lines | `L07..L30` oldest-first; 200-byte line stored as 95; array fits 3072 bytes | host | `PASS  ring: 30 lines -> the last 24, oldest-first (first L07, last L30, 24 lines)` |
| C11 | **row 12**: `/api/hmlog` returns the last 24 lines in order **and includes machine Z** | the four log call sites; then one live run on the board | the machine-Z fields are fed from machine sources; the live array's fields are `mz=`/`start_mz=`/`touch_mz=`/`touched=` | guard + bench curl | `GUARD ok  log machine fields fed from sys.position/probe_position/target[Z_AXIS] (4/4)` |
| C12 | nothing above ran against a broken tree | the tree after the build | both entry points green | all | `ALL TESTS PASSED` |
| C13 | **row 11**: the plugin's failure path keeps the points and the resume starts at the live count | `hm_start_probe()` in `heightmap_plugin.c` | no `heightmap_reset()` after `failed:`; `start` comes from `live->count` | guard | `GUARD ok  no heightmap_reset() in hm_start_probe's failure path (failed: -> end)` |

---

## 3. Per-case detail

### C1 - one C definition of the clearance (row 1, D1)

- **Input:** the source. `main/motion_defaults.h` must hold
  `#define PCB_CLEARANCE_MM 2.0f`; `main/ui_seq_plan.h:15` (`UI_CLEARANCE_MM`),
  `main/heightmap_plugin.c:62-70` (`PCB_RETRACT_MM`, `HEIGHTMAP_RETRACT_MM`) and every use
  (`ui_seq_plan.c:43,121`, `heightmap_plugin.c:197,641`, `tests/test_ui_seq.c:97,131,143`) must
  name `PCB_CLEARANCE_MM`.
- **Run:** `guard`
- **Expected / literal PASS:**

```
$ tests/test_source_invariants.sh
GUARD ok  clearance constant defined once (main/motion_defaults.h:1)
GUARD ok  retired clearance names gone (UI_CLEARANCE_MM, PCB_RETRACT_MM, HEIGHTMAP_RETRACT_MM: 0 hits)
GUARD ok  traverse calls pass NAN for z (2/2: heightmap_plugin.c:596,608)
GUARD ok  log machine fields fed from sys.position/probe_position/target[Z_AXIS] (4/4)
GUARD ok  page fallback equals the C constant (2.0 == 2.0f)
GUARD ok  the served page carries the seed (app_assets.h 1 == index.html 1)
GUARD ok  no heightmap_reset() in hm_start_probe's failure path (C13)
GUARD ok  the resume path starts at live->count, not 0 (C13)
GUARD 8 ok, 0 failed
```

  Failure line example (`exit 1`):
  `GUARD FAIL  clearance constant defined 2 times: main/motion_defaults.h:1 main/heightmap_plugin.c:67`
- **Negative:** a case that greps *one* value and prints "2.0" passes on the pre-fix tree, because
  today the number is `2.0f` three times and the grep finds it. C1 is built as a **count** and as
  **absence of the retired names**, so it fails on the pre-fix tree with 2 and 3 hits respectively.
- **Does not prove:** that the values are *equal* where a second literal survives in a language the
  greps do not parse (the page). C2 and C3 cover that side.
- **Note (F1):** the retired-name grep must cover `main/` **and** `scripts/` - `test_wizard_flow.mjs`
  and `mock-controller.mjs` spell the old names in comments. Scope the grep to code
  (`main/*.c main/*.h tests/*.c scripts/*.mjs`) and expect comment hits to be cleaned up with the
  rename; if the build leaves a stale comment, the guard is noisy but not wrong.

### C2 - the page follows the firmware number, and the stored origin follows the page (row 1, D1, R2)

- **Input:** `scripts/test_wizard_flow.mjs`, on the probe step, with the mock's polled status
  reporting `clearance_mm: 2.5` (a mutable `machine.clearance_mm` returned by `pollState()`,
  default `2`). Sequence: `machine.clearance_mm = 2.5`; one poll (>= 900 ms); `#wizprobe` press;
  then Continue (wizard case `probez`, `index.html:1869-1874`) so `wcsSave({z: WIZ.wosZ})` runs and
  the mock records the `/wcs.json` body (`test_wizard_flow.mjs:255-260`).
- **Run:** `browser`
- **Expected:** the message is rendered from the polled value, and the Z handed to `wcsSave()` is
  `machine.mz + 2.5`. With the mock's numbers (`surface -90.958`, retract to `-88.958`) that is
  `-86.458`. Then `machine.clearance_mm = 2` again for the cases that follow.
- **Literal PASS:**

```
PASS  clearance: the page prints the firmware clearance (2.5)  (Z zeroed at the surface, retracted 2.5 mm.)
PASS  clearance: the stored origin Z uses the firmware clearance  (wosZ -86.458 = mz -88.958 + 2.5)
PASS  clearance: the saved /wcs.json carries that Z  ({"z":-86.458,...})
```
  Failure detail (wrong endpoint, F1, or a re-introduced page literal):
  `... (Z zeroed at the surface, retracted 2 mm.)` -> `wos.z -86.958 = mz -88.958 + 2`.
- **Negative:** a case that presses Probe Z and checks `/retracted \d+ mm/` **passes on the pre-fix
  tree** - that is exactly what `:736` does today (and it hardcodes `1`, F3). C2 passes only if the
  page used 2.5, which is a number it cannot have unless it read it from the controller. This is the
  case design section 1 calls "the real proof".
- **Replaces** `scripts/test_wizard_flow.mjs:736` (F3), and must sit where the probe message element
  exists (`#wizprobemsg`, rendered on the probe step, `index.html:3273`) - the old block runs on
  whatever page was open and would throw on a missing element.
- **Does not prove:** that the absolute stored origin is the surface (F7), nor that the firmware's
  number is 2.0 (that is C1).
- **Blocked-by note:** if the build follows v2 literally and adds the field to `/api/status`, this
  case fails. That is the intended signal (F1), not a case defect.

### C3 - no second, silent page-side number (row 1, D1)

- **Input:** `main/index.html` (the `..._FALLBACK` literal and its one seeding line) and
  `main/app_assets.h` (the page the device serves, `app_assets.h:9248` area).
- **Run:** `guard`
- **Expected:** the fallback is numerically equal to `PCB_CLEARANCE_MM`; the seeding line occurs in
  the served copy exactly as often as in the source page.
- **Literal PASS:** the last two lines of C1's output (`page fallback equals the C constant`,
  `the served page carries the seed`).
- **Negative:** the pre-fix page has `const PCB_RETRACT_MM = 2` and no fallback token at all, so
  both greps return nothing - the guard fails. A case that merely greps `PCB_` + a digit anywhere
  would pass on the pre-fix tree; this one looks for the *fallback name* and the *seed line*.
- **Does not prove:** that the served page is freshly generated. The complete check is
  `python3 scripts/gen_assets.py && git diff --exit-code -- main/app_assets.h`. It writes a tracked
  file, so it stays a **manual gate before commit**, not a suite case; the grep above is the
  degraded, in-suite version and is labelled as such.
- **Deliberately not asserted (F5):** `main/index.html:3265` ("retracts 2 mm") is a page-side
  literal this design does not seed. No case may claim "no retract number on the page".

### C4 - the first motion of `probe.z` is the G38.3 itself (row 2)

- **Input:** `ui_seq_plan(UI_SEQ_PROBE_Z, s, ...)` for `s = 0..4` with `probe_found = true` and
  `p = {10, 50, 0, 0, 0, 0}` (`tests/test_ui_seq.c:85`).
- **Run:** `host` (new assertion in `tests/test_ui_seq.c`, next to the existing `:100-112`), plus
  the existing walkthrough check (`test_wizard_flow.mjs:705`, duplicated at `:1758`).
- **Expected:** the first step that produces a line moving Z is **step 0**, and that line is
  `G91 G38.3 Z-20.000 F10` - nothing lifts, no absolute clearance move, no X/Y jog before it.
  (Row 4 rides along in the same assertion: the line is relative and carries no `G90`/`G53` -
  existing coverage `tests/test_ui_seq.c:103-105`.)
- **Literal PASS:**

```
PASS  probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-20.000 F10)
```
  and in the walkthrough:
```
PASS  probe: uses G38.3, so a miss is information and not ALARM:5  (["G91 G38.3 Z-20.000 F50"])
PASS  probe: nothing moves before it probes (no clearance lift, no XY jog)  (probeAt 0 before: [])
```
- **Negative:** on the pre-fix firmware the lift was composed by the **page** (`wizProbeZ` drove to
  work Z10 before probing), so the walkthrough's `moved.length === 0` fails there; the host
  assertion cannot see that history (the sequence did not exist) and is a **regression guard**: it
  fails the moment a step is inserted before the search (first Z line = step 1, or a step 0 that
  does not contain `G38.3`). Both are stated here so nobody counts the host half as proof of row 2.
- **Does not prove:** that the search window (20 mm) is right; that is a machine limit
  (`ui_seq_plan.h:16-20`), not this row.

### C5 - a miss is information: no zero, no `G10`, head returned (row 3)

- **Input:** `ui_seq_plan(UI_SEQ_PROBE_Z, s, ...)` for all five steps with
  `probe_found = false`, `mz = wco_z + 1.5` (`tests/test_ui_seq.c:114-124`).
- **Run:** `host` (existing check at `:114-124`, extended to walk every step).
- **Expected:** step 2 emits nothing (`probe_found` false -> no `G10 L20 P1 Z0`); step 3 emits
  `G91 G0 Z20.000 F300` (the head returns by the travel it searched); no line in the plan - in any
  step - contains `G10`.
- **Literal PASS:**

```
PASS  a missed probe skips the zero and retracts the travel (G91 G0 Z20.000 F300)
PASS  a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)
```
- **Negative:** pre-fix the probe used `G38.2` and step 2 had no `probe_found` gate: the plan
  emitted `G10` and the controller answered `ALARM:5`. `:103-105` (`G38.3`) and the two lines above
  both fail on that tree. A weaker version of this case - "the sequence ran and the machine did not
  alarm" - passes the moment the mock swallows the alarm, which is why the miss is asserted on the
  **plan**, not on a mock's mood.
- **Only host-provable today (F4):** neither browser mock gates its `G10` on contact
  (`mock-controller.mjs:51`, `test_wizard_flow.mjs:79`), and `mock-controller.mjs:49` still sends
  `G38.2`. No browser case may assert row 3 until those two mocks mirror `ui_seq_plan.c:71-105`.
  The existing walkthrough check `test_wizard_flow.mjs:1808-1822` proves something narrower (the
  page reports a miss and does not alarm) - it does not prove "no G10".

### C6 - the traverse to the first point carries X/Y only (row 7)

- **Input:** the two call sites `heightmap_plugin.c:596`
  (`hm_move_to(x0, y0, NAN, true, 0.0f)`) and `:608`
  (`hm_move_to(x0 + step*ix, y0 + step*iy, NAN, true, 0.0f)`); then the pure helper with the
  traverse argument set (`x`,`y` set, `z = NAN`).
- **Run:** `guard` for the call sites (no host test can see them - the plugin is not host-compilable),
  `host` for the helper half.
- **Expected:** 2 `hm_move_to(` calls in the plugin and 2 of them pass `NAN` for z; the helper
  leaves Z at the current machine Z (asserted numerically in C7's keep-case, shared evidence).
- **Literal PASS:**
  `GUARD ok  traverse calls pass NAN for z (2/2: heightmap_plugin.c:596,608)`
- **Negative:** the row-7 bug was `work 0 + 2 mm` - a **Z argument that was not `NAN`**. The count
  form fails on that code (0 of 2 calls pass `NAN`, or 2 calls out of 3 because a clearance move was
  added), which a bare `grep -q 'hm_move_to'` would not. Do **not** replace this with
  `tests/test_ui_seq.c:149-160` (`trace has 0 Z lines`): that is `UI_SEQ_TRACE`, a different code
  path, and citing it for the grid traverse is exactly the kind of wrong-row evidence this card
  exists to remove.
- **Does not prove:** that the argument is used correctly downstream - that is C7.

### C7 - keep-Z does not add the offset twice (row 8, D4)

- **Input:** `tests/test_heightmap_frames.c` (new). Fixture: board numbers from
  `scripts/lib/mock-controller.mjs:155-157`, `wco = {x: -215, y: -120, z: -90.958}`, machine
  position `(-215, -120, -90.958)` (so work is `(0,0,0)`), positions in steps
  `pos[] = round(mm * steps_per_mm)` with `steps_per_mm = {796.79, 798.45, 641.03}`.
  Assertions use `hm_machine_now()` and `hm_work_to_machine()`.
- **Run:** `host`
- **Expected / literal PASS** (tolerance `1e-3`, printed `%.4f`):

```
PASS  keep: machine Z -90.9580 stays -90.9580 with offset -90.9580 (not -181.9160)
PASS  keep: X and Y unchanged at -215.0000, -120.0000
PASS  X only: work 10.0000 -> machine -205.0000 (offset -215.0 applied once, not -420.0000)
PASS  X only: Y and Z unchanged at -120.0000, -90.9580
PASS  Y only: work 40.0000 -> machine -80.0000 (offset -120.0 applied once, not -200.0000)
PASS  Z only: work -2.5000 -> machine -93.4580 (offset -90.958 applied once, not -184.4160)
PASS  X+Y: work (10.0000, 40.0000) -> machine (-205.0000, -80.0000), Z kept -90.9580
PASS  work 0.0000 with offset 100.0000 -> machine 100.0000, not 200.0000
```
- **Negative:** row 8's bug was exactly `target = gc_state.position (machine) + offset`, i.e.
  `-90.958 + -90.958 = -181.916`. If the D4 extraction reintroduces `+ gc_get_offset()` for the
  kept axes, the first line fails with `-181.9160`. The pre-fix helper literal
  `hm_clearance_machine(offset, retract) = retract + offset` returns `-88.958` for work +2, which no
  line above accepts. This is the one case in the plan that fails on the pre-fix **arithmetic**
  itself, not just on a missing assertion.
- **Note:** the ~96 mm figure in FIXBUG row 8 came from the offset in force when it was reported
  (`-98.866`, `tests/test_heightmap_probe.c:15`); with the fixture above the same bug is a 90.958 mm
  plunge. State the fixture's number, not the historical one, or the failure message will not match.
- **Does not prove:** that `hm_move_to` calls the helpers in the right order with the right flags -
  that is C6's guard plus review of `heightmap_plugin.c:176-238`.

### C8 - the dead-helper test no longer certifies the opposite policy (D2)

- **Input:** `tests/test_heightmap_probe.c` after the trim: section 1 (the four `hm_z_window_ok`
  cases, `:19-22`) and section 5 (the two `bad_dz` cases, `:45-46`) survive; sections 2, 3, 4 are
  deleted; `main/heightmap_probe.h` keeps only the window helper. See F2 for the locals.
- **Run:** `host` + `guard`
- **Expected:** the binary prints exactly the six real lines and `OK (0 failures)`; the helpers and
  their claims appear nowhere.
- **Literal PASS:**

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe && /tmp/hmprobe
PASS  5 mm above the surface is allowed
PASS  at the surface is allowed
PASS  20 mm above is refused
PASS  2 mm below is refused
PASS  the old -offset guard value (-93.9) is refused
PASS  the correct value (5.0) is allowed

OK (0 failures)
```
  plus, from the guard script, the absence checks:
```
GUARD ok  no dead probe helper referenced (hm_probe_target_machine, hm_clearance_machine: 0 hits)
GUARD ok  the probe test no longer claims a floor (0 lines matching "does not move the floor|clearance machine Z|floor = centre")
```
- **Negative:** the pre-fix binary is **exit 0** and prints eight more PASS lines, including
  `PASS  the start position does not move the floor` - a policy the firmware does not implement
  (it does `start_m - HEIGHTMAP_PROBE_TRAVEL_MM`, `heightmap_plugin.c:300`). So a case that only
  checks the suite is green **passes before the fix**. C8 asserts the *absence of those strings in
  the output*, which fails on the pre-fix tree: that is the whole point of the case.
- **Which test now asserts the live policy** (the question the card asks, answered by name):
  1. **Z window** (6 mm up / 0.5 mm down - the one helper the firmware calls,
     `heightmap_plugin.c:534`): `tests/test_heightmap_probe.c:18-22` and `:45-46`, kept.
  2. **work -> machine applied once** (the live conversion in `hm_move_to`): the **new**
     `tests/test_heightmap_frames.c`, C7.
  3. **grid probe target = `start_m - travel`** (`heightmap_plugin.c:300`): asserted by **nothing,
     deliberately** - it is FIXBUG rows 5/6/9 and changes a target if touched (design section 8).
     `tests/test_ui_seq.c:103-105` is **not** evidence for it: that is the Probe Z0 search window
     (`UI_PROBE_SEARCH_MM`, `ui_seq_plan.c:77`), a different sequence.
- **F2 risk:** if the build deletes `off` (keeping `:44`), the file does not compile and C8 fails
  with `error: 'off' undeclared`; if it deletes `depth`/`retract` only, it is green. Either way the
  expected output above is unchanged.

### C9 - a failure after N points keeps the points and resumes at N (row 11, D5)

- **Input:** new section in `tests/test_heightmap_live.c`: `heightmap_reset()`,
  `heightmap_begin(3, -10, -10, 10, 10)`, add four points (ix-major: `(0,0),(0,1),(0,2),(1,0)`
  with machine Z `-2.500, -2.400, -2.300, -2.450`), then `heightmap_complete()`,
  `heightmap_get()`, `heightmap_get_live()->count`, `heightmap_resume_begin()`, then the remaining
  five points and `heightmap_complete()` again.
- **Run:** `host`
- **Expected / literal PASS:**

```
PASS  partial: a grid with 4 of 9 points does not complete
PASS  partial: the map is invalid, not ready
PASS  partial: the 4 measured points are kept (count 4)
PASS  partial: heightmap_get() still refuses it, so nothing applies compensation
PASS  resume: re-enters probing with the same 4 points (count 4)
PASS  resume: finishing the grid makes the map ready (count 9)
PASS  resume: compensation at the centre is 0.0000 after the resume
```
- **Negative:** the row-11 bug was `heightmap_reset()` in the failure path, which zeroes `count` and
  the state. A case written as "after a failure the operator can probe again" passes both before and
  after (a reset map also probes). C9 asserts `count == 4` **and** `state == invalid` **and**
  `get() == NULL` **and** resume re-enters with the same count; the pre-fix behaviour fails the
  count assertion. Zero product lines change for this row, so this case must be green on the
  unmodified `heightmap.c`.
- **The plugin glue is covered by C13, not here.** C9 proves the semantics of `heightmap.c` - a
  module that never had this bug in this tree. The row-11 fix is in `hm_start_probe`: the
  `failed:` path must not call `heightmap_reset()` (`:662-678`) and the resume must start at
  `live->count` (`:562-575`). Re-adding `heightmap_reset()` there today leaves **C9 and every other
  case in this plan green**, so C9 alone cannot gate row 11. C13 is that gate and it is a
  requirement of this card, not an option: the card says each of the eight rows resolves to a line
  **and** a test.

### C10 - the log ring: 24 lines, oldest-first, wrap, truncation, JSON (row 12, D6)

- **Input:** `tests/test_hm_ring.c` (new) against `main/hm_ring.c`.
- **Run:** `host`
- **Expected:** write `L01..L05` -> all five oldest-first; write `L06..L30` -> exactly 24 lines,
  `L07..L30`, oldest-first (the 24th slot must hold `L30`); one 200-byte line -> stored as 95 bytes;
  the JSON is a quoted, comma-separated array; 24 maximal lines still fit the 3072-byte
  `/api/hmlog` buffer (`main/ui.c:1331-1341`) as a complete array.
- **Literal PASS:**

```
PASS  ring: 5 lines come out oldest-first (L01 L02 L03 L04 L05)
PASS  ring: 30 lines -> the last 24, oldest-first (first L07, last L30, 24 lines)
PASS  ring: the 25th-oldest line is gone (L06 is not in the output)
PASS  truncate: a 200-byte line is stored as 95 bytes, not an overrun (strlen 95)
PASS  json: 5 lines -> ["L01","L02","L03","L04","L05"]
PASS  json: 24 maximal lines fit the 3072-byte handler buffer (2353 bytes, ends with ']')
```
- **Negative:** before D6 the ring and the writer are `static` in `heightmap_plugin.c` (`:90-119`),
  so this binary cannot exist and the row has no test at all; the bug the row describes
  (`first = (head + HM_LOG_LINES - count) % HM_LOG_LINES`, `:111`) reorders the log silently, and a
  case that asserts "24 lines came back" passes with them in the wrong order. C10 asserts the
  **first and last element**, which is what a wrong wrap arithmetic breaks.
- **Does not prove:** JSON safety for a line containing `"` or `\` - the writer does not escape
  (`heightmap_plugin.c:113-118`). Lines come from the plugin's own format strings, so this is a
  limitation to state, not a case to write. Do not "fix" the ring test with a quoted line: it would
  fail on correct code.

### C11 - `/api/hmlog`: last 24 lines in order, with machine Z (row 12, R4)

Two halves, because the numbers are a fact about the **callers**, not about the ring.

**(a) CI: the fields are fed from machine sources** - `guard`.
- **Input:** every `hm_log(` call that formats `mz=`, `start_mz=`, `touch_mz=` **or `touched=`**
  (F6) in `heightmap_plugin.c:208,586-588,616,623,655,672`.
- **Expected:** the matching argument is `target[Z_AXIS]` (`:208`), a
  `sys.position[...]`/`sys.probe_position[...]` divided by steps (`:587,616,618`), or one of the two
  locals assigned from exactly those expressions (`before` `:614`, `machine_z` `:311`). `dev=`
  (`:623`) is a work-frame deviation **by design** (design section 6, R4) and is exempt by name.
- **Literal PASS:**
  `GUARD ok  log machine fields fed from sys.position/probe_position/target[Z_AXIS] (4/4)`
- **Negative:** the row-12 regression is a log line fed from `gc_get_offset()` - which is what the
  plugin did before (`:586-588` still logs `offset=`, and it is labelled). A case that greps
  "the log mentions mz" passes on any rewrite; this one fails as soon as `mz=` is formatted from a
  work coordinate or an offset.

**(b) Bench: the endpoint answers, in order, with those fields** - `bench curl`, **not in CI**.
- **Input:** a real run: home, probe Z0, then a 5x5 grid probe (`M102` or
  `POST /api/heightmap?action=probe`) that fails on purpose (jog so the search cannot reach).
- **Expected:** HTTP 200, `application/json`, an array of at most 24 strings; the last element is
  the newest line; the `move`/`pt`/`failed` lines carry machine Z.
- **Literal PASS:**

```
$ curl -s $B/api/hmlog | jq -r 'length, .[0], .[-1]'
24
"start n=5 area x0=-30.000 y0=-30.000 step=15.000"
"failed: no contact within probe travel after 7/25"
$ curl -s $B/api/hmlog | grep -c 'mz=-'
12
$ curl -s $B/api/hmlog | grep -E '"(move|pt)'
"move rapid x=-30.000 y=-30.000 z=keep mz=-90.958"
"pt 7/25 start_mz=-90.958 touch_mz=-91.020 dev=-0.062 (7/25)"
```
- **Negative:** a log that is "24 lines of something" satisfies `length == 24`. This case requires
  the **order** (first element oldest, last newest - the wrap bug violates it) and the **machine Z**
  in the elements, and it is run after a *failed* run, which is the only state the row was written
  for. C10 proves the ring offline; this proves the wiring (`heightmap_plugin_log_json()` wrapper ->
  `ui_hm_log_handler`, `ui.c:1331`).
- **Note:** the handler buffer is 3072 bytes and 24 maximal lines need 2353 (C10), so a full ring is
  never truncated by the handler. If a future line grows, C10's last case catches it before the
  endpoint does.

### C12 - the gate

- **Run:** `all`, after the build's last step.
- **Expected:** `tests/run_host_tests.sh` green with the two new binaries and the guard script
  present in it, then the walkthrough, then the page sweep.
- **Literal PASS:** `ALL TESTS PASSED` (`scripts/test_all.sh:27`), preceded by the per-binary
  `OK (0 failures)` lines and `GUARD 8 ok, 0 failed`.
- **Negative:** none - this is a wrapper. It is listed because a plan that never names the entry
  point tends to ship cases nobody runs.

### C13 - row 11's fix is in the plugin: the failure path keeps the points (row 11)

C9 asserts the data; C13 asserts the wiring. The plugin cannot be host-compiled (grbl, FreeRTOS,
planner - design section 4), so the mechanism is a source guard, the same one C1/C6/C11 use.

- **Proves:** FIXBUG **row 11** - "keep points, `Invalid`, resume at `count`" - at the place the
  fix actually lives: `hm_start_probe()`'s `failed:` path (`main/heightmap_plugin.c:662-678`) does
  not clear the grid, and the resume starts from the live count (`:562-575`).
- **Input:** the function body from `static void hm_start_probe (void)` (`:508`) to the line before
  `static void hm_report_status` (`:681`), specifically:
  - **(a)** the region from the `failed:` label (`:662`) to the end of the function must contain no
    `heightmap_reset` token;
  - **(b)** inside the `if(hm_resume) { ... }` block (`:562-575`) the assignment must be
    `start = live->count;` (`:566`); `start = 0` is allowed only in the `else` arm that says
    "nothing to resume" (`:571-574`) and in the declaration (`:560`).
- **Run:** `guard`
- **Expected / literal PASS:**

```
$ tests/test_source_invariants.sh
GUARD ok  no heightmap_reset() in hm_start_probe's failure path (failed: -> end, 0 hits)
GUARD ok  the resume path starts at live->count (heightmap_plugin.c:566, not 0)
GUARD 8 ok, 0 failed
```

  Failure lines (`exit 1`):
  `GUARD FAIL  heightmap_reset() inside hm_start_probe's failure path (main/heightmap_plugin.c:669)`
  `GUARD FAIL  the resume path does not take start from live->count (found start = 0)`
- **Negative:** on the pre-fix tree (a) **fails** - `heightmap_reset()` in the failure path *was*
  the row-11 bug. This is the case's whole value: re-add that one call to today's tree and every
  other case here still passes, including C9, because C9 never loads the plugin. A case written as
  "`heightmap.c` keeps the points" (i.e. C9 alone) passes on a plugin that throws them away, so C9
  cannot be the row-11 gate. (b) fails on a resume that re-enters at 0, which would silently
  re-probe measured points and report a correct-looking map.
- **Does not prove:** that the retained points hold the measured values (C9), that the values are
  finite (C9's `complete()` path), or that the operator sees the "resume available" message
  (`:673-676`) on the page - the last is a bench observation, not a suite case.
- **Why not a different mechanism:** a shaped host test would need `hm_start_probe` extracted behind
  a fake `mc_probe_cycle`/`sys.position`, which is a product refactor this card forbids ("no motion
  behaviour changes", design section 8); a board-level test is bench-only and cannot be the gate.
  The guard is weak by construction and is labelled `GUARD`, not `PASS`.
- **Design bookkeeping:** design section 10's row-11 evidence cell names only
  `tests/test_heightmap_live.c`. It must also name `tests/test_source_invariants.sh` (C13), or the
  matrix keeps claiming that a host test covers the plugin.

---

## 4. Cases deliberately absent, and what that costs

| not asserted | why | who will assert it |
|---|---|---|
| a probe floor / clamp, `HEIGHTMAP_PROBE_DEPTH_MM` being used | FIXBUG **row 5** (regressed) and **row 6**: a floor changes a probe target | the rows 5/6 card, with its own helper and test (design section 2, FIXBUG review rule) |
| the `hm_probe_z` target (`target[i] += gc_get_offset(i)`, `heightmap_plugin.c:288`) | FIXBUG **row 9** open | the row 9 card |
| the descent guard refusing a plunge (`:194`, `:583`) | FIXBUG **row 10** open | the row 10 card |
| `hm_move_up` seeding kept X/Y from `gc_state.position` (`:248`) | design 8.1: recorded in FIXBUG, not fixed; changing it changes a target | the new FIXBUG row 8.1 adds |
| "the log is in machine coordinates" as a blanket claim | one field (`dev=`) is a work-frame deviation by design | C11(a) pins the named fields instead of banning offsets |

Every row of FIXBUG.md not listed above has a case here, and the mapping is section 2's
"proves" column.

---

## 5. What each case would have done on the pre-fix tree (the negative summary)

A case that passes on code without the fix is not evidence. One line per case:

- **C1** - pre-fix: 2 defines and 3 retired names -> `GUARD FAIL`. **Fails.** (A "find the value"
  grep would pass; that is why it is a count.)
- **C2** - pre-fix: the page prints `retracted 2 mm` and stores `mz + 2` -> both assertions fail.
  **Fails.** (The old `:736` check, `retracted 1 mm`, would pass - it is replaced, not kept.)
- **C3** - pre-fix: no fallback token and no seed line -> **fails**.
- **C4** - pre-fix firmware: the lift is composed by the page, so the walkthrough's
  `moved.length === 0` **fails**; the host assertion is a regression guard and is labelled one.
- **C5** - pre-fix: `G38.2`, no `probe_found` gate, `G10` present -> **fails**.
- **C6** - pre-fix: the Z argument was a clearance, not `NAN`, so 2 of 3 (or 0 of 2) -> **fails**.
- **C7** - pre-fix arithmetic: keep-Z yields `-181.916` -> **fails on the number**, not on a missing
  assertion. The strongest case in the plan.
- **C8** - pre-fix: exit 0 **and** prints `the start position does not move the floor` -> the
  absence checks **fail**. (A "suite is green" case would pass; this one does not.)
- **C9** - pre-fix: `count` is 0 after the failure -> **fails**. (No product change, so it must be
  green on today's `heightmap.c`.)
- **C10** - pre-fix: the binary cannot be linked at all -> **fails**; the wrap order assertion is
  what fails if the extraction is wrong.
- **C11** - pre-fix: no guard, no ring JSON shape -> **fails**; the bench half cannot run at all.
- **C13** - pre-fix: the `failed:` path calls `heightmap_reset()` -> (a) **fails**. And the
  converse, which is why the case exists: putting that call back **today** leaves C9 and every other
  case green.
