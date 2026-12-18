# Test run: probe descent safety (card `probe-safety-test-run`)

Executes `docs/TESTPLAN_PROBE_SAFETY.md` (v1, P1..P16) against the built tree, for card
`probe-safety-design`. Design under test: `docs/DESIGN_PROBE_SAFETY.md` (D1..D10). Bugs in scope:
`docs/FIXBUG.md` rows 5, 6, 9, 10, 13, R3.

Run date / tree: the working tree as it stands, deliberately dirty on arrival
(`git status --short` shows modified `main/heightmap_plugin.c`, `main/heightmap_probe.h`,
`main/heightmap.c`, `main/index.html`, `main/ui.c`, `scripts/test_wizard_flow.mjs`,
`tests/run_host_tests.sh`, `tests/test_heightmap_probe.c`, `tests/test_ui_seq.c`, …). **Nothing
under `main/`, `tests/` or `scripts/` was modified by this run.** The only file this run wrote in
the repo is `docs/UI_COMMANDS.md`, which `scripts/test_all_pages.mjs` regenerates by design (it is
not tracked, so `git status` still shows it as `??`); the firmware build wrote only under the
git-ignored `.pio/`. Every reverted-defect experiment ran on copies under `/tmp` (§4).

## 0. Verdict in one line

**15 of 16 cases executed, 15 met their expected result; P16 (bench) is NOT RUN — there is no
controller on the LAN.** One case (P11) could not be executed as written and was verified with an
instrumented copy of the walkthrough in `/tmp`. One guard clause (`P7`'s "a failed reference aborts
before any traverse") is **false of the code** and is not tested by the guard that claims it. Two
plan rows (`P6`'s "clamped flag", `P16`'s "no X/Y motion") are not assertable as written. Section 6
lists everything the execution shows the plan or the design gets wrong.

## 1. Entry points, exactly as run

| what | literal command | result |
|---|---|---|
| host suite | `tests/run_host_tests.sh` | 8 binaries, every one `OK (0 failures)` |
| guards | `tests/test_source_invariants.sh` | `GUARD 24 ok, 0 failed`, exit 0 |
| walkthrough | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers node scripts/test_wizard_flow.mjs` | `171/171 page checks passed`, exit 0 |
| page sweep | `node scripts/test_all_pages.mjs` | `18/18 pages walked, 69 actions captured → docs/UI_COMMANDS.md`, `OK` |
| full gate | `PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers scripts/test_all.sh` | `ALL TESTS PASSED`, exit 0 |
| firmware | `.venv/bin/pio run -e dlc32-max` | `SUCCESS … Flash: 77.5% (1422433/1835008)` in 15.24 s |

The firmware build is recorded here because the plugin C (`main/heightmap_plugin.c`,
`main/heightmap_probe.h`) is the code under test and it must compile: it does.

```
$ .venv/bin/pio run -e dlc32-max
Linking .pio/build/dlc32-max/dlc32-max.elf
RAM:   [==        ]  24.0% (used 78732 bytes from 327680 bytes)
Flash: [========  ]  77.5% (used 1422433 bytes from 1835008 bytes)
Successfully created esp32s3 image.
========================= [SUCCESS] Took 15.24 seconds =========================
dlc32-max      SUCCESS   00:00:15.236
```

## 2. Per-case table

`PASS` = ran and met the plan's expected result. `PASS*` = ran and met the expected result, but
not by the assertion the plan names (see section 6). `NOT RUN` = never executed and never passed.

| id | class | what was actually run | verdict |
|---|---|---|---|
| P1 | host+guard | `tests/test_heightmap_probe.c` (3 floor lines) + `NG9` guard line | **PASS** |
| P2 | host | `tests/test_heightmap_probe.c` 5-row table + 25-start sweep | **PASS** |
| P3 | host | `tests/test_heightmap_probe.c` window rows + defence-in-depth row | **PASS** (call site not covered — §6.4) |
| P4 | host | `tests/test_heightmap_probe.c` clearance rows + max-depth sweep | **PASS** |
| P5 | host+guard | `tests/test_heightmap_frames.c` `hm_probe_target()` rows + `NG1` | **PASS** |
| P6 | host | `tests/test_heightmap_probe.c` clamp/retract rows | **PASS\*** (row 3 asserts no flag — §6.2) |
| P7 | guard | `NG2`…`NG6` guard lines + the source they read | **PASS\*** (the "aborts before any traverse" clause is false — §6.1) |
| P8 | host | `tests/test_ui_seq.c` search/miss/window rows | **PASS** |
| P9 | host | `tests/test_ui_seq.c` 4 pinned-property rows | **PASS** (regression pin, as the plan says) |
| P10 | guard | `NG11` guard line | **PASS** |
| P11 | browser | repo walkthrough (3 related checks) + instrumented `/tmp` copy for the miss path | **PASS\*** (its 4 literal checks do not exist in the tree — §6.3) |
| P12 | guard+browser | `NG12`, page sweep, `docs/UI_COMMANDS.md`, `/tmp` mock harness | **PASS** |
| P13 | guard | `NG7`, `NG8` guard lines | **PASS** |
| P14 | guard | `NG13`, `NG14` guard lines | **PASS** |
| P15 | all | `scripts/test_all.sh` | **PASS** |
| P16 | bench | nothing — no controller | **NOT RUN** |

## 3. Per-case evidence

### P1 — the floor is a helper, the depth has its own `#ifndef`

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe && /tmp/hmprobe
PASS  floor: ref -90.958 - depth 0.200 = -91.158
PASS  floor: a zero depth means the reference itself (-90.9580)
PASS  floor: another setup -80.958 - 0.200 = -81.158 (not a constant)
```
```
$ tests/test_source_invariants.sh | grep 'not just defined'
GUARD ok    probe floor/reach helpers defined in main/heightmap_probe.h (hm_probe_floor, hm_probe_target_clamped); HEIGHTMAP_PROBE_DEPTH_MM is used, not just defined (4 uses), and has its own #ifndef
```
F2 is fixed at the source: `main/heightmap_plugin.c:53` `#ifndef HEIGHTMAP_PROBE_TRAVEL_MM` … `:58`
travel … `#endif`, then `:60` `#ifndef HEIGHTMAP_PROBE_DEPTH_MM` … `:66` `#define
HEIGHTMAP_PROBE_DEPTH_MM 0.2f` in its own block. The plan expected **two** guard lines here; the
script prints one merged line (the facts are the same; the literal text differs).

### P2 — the start-height table and the sweep (row 5/6, DONE-WHEN 1)

```
$ /tmp/hmprobe | grep -E 'start \+|sweep|clamp is what'
PASS  start +6.000: target -87.958 is 3.000 mm above the surface (no clamp)
PASS  start +5.000: target -88.958 is 2.000 mm above the surface (no clamp)
PASS  start +2.000: target -91.158 is 0.200 mm below the surface (was 1.000)
PASS  start +0.500: target -91.158 is 0.200 mm below the surface, clamped from -93.458
PASS  start +0.000: target -91.158 is 0.200 mm below the surface, clamped from -93.958
PASS  the clamp is what stops the misses: start - travel would be -91.958 / -93.458 / -93.958 into the board
PASS  sweep: 25 starts in 0.000..6.000 keep every target at or above the floor (min -0.200 mm below the reference)
```
The sweep also counts "target above the start" (`above == 0`): a probe never climbs.

### P3 — the window refuses a start below Z0

```
PASS  5 mm above the surface is allowed
PASS  the window refuses a start 0.500 mm below the surface (old bound, now refused)
PASS  the window refuses a start 0.010 mm below the surface
PASS  the window allows a start at the surface (0.000) and 0.001 above it
PASS  the window allows the top of the range (6.000 mm above)
PASS  the window refuses 6.010 mm above, 2 mm below and 20 mm above (unchanged)
PASS  defence in depth: a -0.5 mm start would still land on the floor (-91.158)
```
`main/heightmap_probe.h:29-35`: `up_max = 6.0f`, `down_max = 0.0f`,
`return z_work <= up_max && z_work >= down_max;`.

### P4 — row 6's number: 0.200, not 1.000

```
PASS  miss from the clearance: target -91.158 is 0.200 mm below the surface, not 1.000
PASS  miss from the clearance: the 1.000 mm penetration of row 6 does not occur at any start (max depth 0.200)
```

### P5 — the probe target is machine-only, asserted on the array product code builds

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_frames.c -lm -o /tmp/hmframes && /tmp/hmframes | grep 'probe target'
PASS  probe target: X -215.0002 == machine X (offset -215.0 added 0 times, not -430.0000)
PASS  probe target: Y -120.0000 == machine Y (offset -120.0 added 0 times, not -240.0000)
PASS  probe target: Z -91.1580 from start -90.9580 - travel 3.000 clamped to the floor (not -93.9580)
PASS  probe target: the array the plugin passes to mc_probe_cycle has Z as its only changed axis
PASS  probe target: from work +6 the target is -87.9586 = start - travel (the reach, no clamp)
```
```
GUARD ok    hm_probe_z builds its target with hm_probe_target() and reads no offset (1 call, 0 gc_get_offset), hands it to mc_probe_cycle and syncs (gc_sync_position, no write-back)
```
`X -215.0002`, not the plan's `-215.0000`: the fixture round-trips the position through steps
(`lroundf(-215.0 * 796.79) / 796.79`). 0.0002 mm, cosmetic only; it is the same 0.0002 seen in the
`keep:` rows the previous card left behind.

### P6 — the clamp bites, leaves a legal target alone, clamps the retract

```
PASS  guard: a target 1.000 mm under the floor (-92.158) is clamped to -91.158
PASS  guard: a legitimate target 0.500 mm above the floor (-90.658) is untouched
PASS  guard: a target exactly on the floor (-91.158) is left alone - no clamp to report
PASS  retract: a lift of +2.000 from the touch lands at -89.158 (clearance above the surface)
PASS  retract: a negative lift (-5.000) is clamped to the floor (-91.158), not -96.158
```
Row 3 does **not** test a flag: `hm_probe_target_clamped()` returns a `float`, so there is no
"clamped" flag to observe and the assertion is `NEAR(exact, floor_mz) && !NEAR(exact, floor_mz -
0.001f)`, whose second half follows from the first. See §6.2.

### P7 — the reference: measured, first, fail-closed (guards)

```
GUARD ok    probe floor is hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM (0 gc_get_offset in it); hm_surface_machine gone, hm_zero_mz feeds only the bootstrap floor and the log
GUARD ok    hm_ref_mz is a measurement (sys.probe_position[Z_AXIS] / steps_per_mm, 1 assignment)
GUARD ok    the reference probe precedes the first traverse, sits outside the resume block, and its clearance retract follows every attempt - touch AND miss
GUARD ok    a failed reference aborts before any traverse ("no contact at the reference point ..." + goto failed)
GUARD ok    the run logs ref mz= travel= floor= depth= before anything moves (1 line, before the first move)
```
Verified by reading the code the guards read: `hm_start_probe()` probes at
`main/heightmap_plugin.c:658` and retracts at `:682`, both **before** the first `hm_move_to(` at
`:696` and both outside the `if(hm_resume)` block (which starts at `:615`), so the reference is
re-measured on every run including a resume; `hm_latch_reference()` (`:352-360`, called at `:661`
and, on a reference miss, at `:740`) is the single assignment of `hm_ref_mz`. **The last guard's sentence is not true of the code** — see §6.1.

### P8 — the UI search window is 6.000 from the constant

```
PASS  probe.z: the search window is the constant (G91 G38.3 Z-6.000 F50)
PASS  probe.z: the window is 6.0 mm (was 20.0)
PASS  probe.z: a missed probe returns the head by the travelled window (G91 G0 Z6.000 F300)   [P9 row, same binary]
```
The plan's second literal line ("a miss returns the head by the same window") is printed by the
P9(b) assertion (`probe.z: a missed probe returns the head by the travelled window (G91 G0 Z6.000
F300)`); the value assertion is the separate `the window is 6.0 mm`.

### P9 — the four pinned properties (regression pin, as the plan says)

```
PASS  probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-6.000 F50)
PASS  probe.z: a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)
PASS  probe.z: a missed probe returns the head by the travelled window (G91 G0 Z6.000 F300)
PASS  probe.z: the search line is relative and does not depend on mz (identical at -90.958, -88.958, -85.058)
```
All four also pass with `UI_PROBE_SEARCH_MM` forced back to `20.0f` (§4.3): they are pins, not this
card's evidence, exactly as the plan states.

### P10 — the page's numbers follow the constant

```
GUARD ok    page probe text follows the constant (jog <= 5, search 6, UI_PROBE_SEARCH_MM 6.0f), the served copy matches and no script hand-writes the window
```
The page: `main/index.html:3273` "jog Z down until the tip is `&le; 5 mm above the surface`",
`:3274` "it searches down (up to 6 mm)". The unrelated `main/index.html:895` "short 20 mm move"
(calibration) is still there and correctly not asserted. The plan expected three separate guard
lines; the script prints one merged line.

### P11 — the wizard mock's miss path (browser)

The repo walkthrough's related checks pass (`171/171 page checks passed`):

```
PASS  probe: uses G38.3, so a miss is information and not ALARM:5  (["G91 G38.3 Z-6.000 F50"])
PASS  probe: nothing moves before it probes (no clearance lift, no XY jog)  (probeAt 0 before: [])
PASS  probe: ends at the clearance (2 mm) above the touched surface, one retract at most  (["G90 G53 G0 Z-88.958 F300"] mz -88.958)
PASS  controller model: a probe that cannot reach the surface reports it, does not alarm, and does not zero  (Idle |  | probe started 28.0 mm above the surface, travel 6.0 mm could not reach it (no contact))
```
But the four checks the plan names do not exist, and the miss check does not look at the sent
lines at all (§6.3). So the miss properties were verified with an instrumented copy of the same
walkthrough in `/tmp/wf/scripts/test_wizard_flow.mjs` (`ROOT` → `/tmp/wf`, with `/tmp/wf/main` a
symlink to `/workspace/main` so the copy reads the real page and the real
`UI_PROBE_SEARCH_MM`), adding one block that drives the *same* mock's miss path and prints it:

```
$ node /tmp/wf/scripts/test_wizard_flow.mjs | grep 'P11 MISS'      # one line, wrapped here
P11 MISS {"start_mz":-80.958,"r":false,"sent":["G91 G38.3 Z-6.000 F50","G90","G91 G0 Z6.000 F300","G90"],
          "mz_end":-80.958,"probe_ok":0,"ctl_state":"Idle","alarm":0,"g10":0,
          "search":["G91 G38.3 Z-6.000 F50"],"retract":["G91 G0 Z6.000 F300"]}
171/171 page checks passed
```
i.e. on a miss at surface + 10 mm (beyond the 6 mm window): the search line is the constant, **no
`G10`**, the head is returned by `G91 G0 Z6.000 F300` and ends where it started (-80.958), the
controller is `Idle`, `alarm` 0. The copy is a *test artifact in /tmp*, not a repo change; the repo
test does not assert these four facts.

### P12 — the controller mock speaks G38.3, the command map says so

```
GUARD ok    controller mock emits G38.3 and models a miss as no alarm (0 hits of G38.2), parses the window it emits, and docs/UI_COMMANDS.md carries it
```
Sweep (regenerates the map):
```
$ node scripts/test_all_pages.mjs | tail -2
18/18 pages walked, 69 actions captured → docs/UI_COMMANDS.md
OK
```
```
$ sed -n 43p docs/UI_COMMANDS.md
| Probe Z | `POST /api/seq?name=probe.z&feed=50` | `G91 G38.3 Z-6.000 F50`<br>`G90`<br>`G91 G0 Z6.000 F300`<br>`G90` | — |
```
Behaviour, executed against the real module (`/tmp/probe_mock_check.mjs` imports
`scripts/lib/mock-controller.mjs`, starts its server, POSTs the probe sequence twice):

```
CONTACT start mz -88.958 {lines:["G91 G38.3 Z-6.000 F50","G90","G10 L20 P1 Z0","G90 G53 G0 Z-88.958 F300","G90"], mz:-88.958, state:"Idle", alarm:0, probe_ok:1, g10:1}
MISS    start mz -80.958 {lines:["G91 G38.3 Z-6.000 F50","G90","G91 G0 Z6.000 F300","G90"], mz:-80.958, state:"Idle", alarm:0, probe_ok:0, g10:0}
PASS  search line is G91 G38.3 Z-6.000 F50
PASS  contact: G10 L20 P1 Z0 emitted once
PASS  miss: 0 G10 lines
PASS  miss: head returned by the window (G91 G0 Z6.000 F300)
PASS  miss: mz back where it started
PASS  miss: still Idle, no alarm
PASS  contact: retract to the clearance
OK (0 failures)
```

### P13 — the clamp is where the descent happens, and the retract reads the machine position

```
GUARD ok    hm_move_to clamps a supplied Z to the floor and logs it (1 clamp, 1 "clamped to floor"); no unreachable rapid-descent branch (0 hits of "rapid && !isnan")
GUARD ok    hm_move_up seeds the kept axes from the machine position (0 gc_state.position) and clamps its argument (hm_probe_target_clamped + floor)
```
(plan expected four lines; the script prints two merged ones). Source: `hm_move_to` clamps at
`main/heightmap_plugin.c:207-210` with `hm_log("move z=%.3f clamped to floor mz=%.3f", …)`;
`hm_move_up` seeds with `hm_machine_now(target, sys.position, …)` and routes a negative argument
through `hm_probe_target_clamped(target[Z_AXIS], -mm, hm_floor_mz)` (`:267`).

### P14 — the abort message and the page name the bound the code implements

```
GUARD ok    the abort message states the window the code implements (6 up, 0 below)
GUARD ok    the page's heightmap guidance states the same bound (not below Z0, 6 mm above)
```
Actual strings: `main/heightmap_plugin.c:587` `"HM: bring Z to 0..6 mm above the surface (Z0)
before probing - not below it"` (the plan predicted "within 6 mm above the surface (Z0), not below
it" — different words, same two bounds, and the guard computes the numbers from the header);
`main/index.html:3490` "The grid only starts with the tip 0..6 mm above that reference (Z0) - not
below it".

### P15 — the gate

```
$ scripts/test_all.sh
== host tests (C) == … OK (0 failures)   ×8 binaries
GUARD 24 ok, 0 failed
== CAM helper tests == … Ran 33 tests … OK
== wizard walkthrough == 171/171 page checks passed
== page sweep == 18/18 pages walked, 69 actions captured → docs/UI_COMMANDS.md
ALL TESTS PASSED
```
Entry-point check (the plan's own requirement, `tests/run_host_tests.sh:26` calls the guard script):
`tests/run_host_tests.sh` runs 8 binaries (`test_heightmap_math`, `test_heightmap_probe`,
`test_heightmap_frames`, `test_hm_ring`, `test_heightmap_live`, `test_heightmap_replay`,
`test_ui_seq`, `test_job`) and then `tests/test_source_invariants.sh`. The new cases are inside
those binaries; the new guards are inside that script. Nothing new is loose.

### P16 — bench: NOT RUN

```
NOT RUN - no controller on the LAN (P16 a..f)
```
No board was contacted, no mock was dressed up as one. Every row of P16 (a…f) is unexecuted and
counted as no evidence. Two of its stated expectations are also contradicted by the design and the
code (§6.1 for row b: the run does traverse before it aborts; and the "head returned by ≤6 mm in
≤7 s" row needs the real controller's feed behaviour).

## 4. Pre-fix demonstrations (what the plan claims fails before the card, re-run in `/tmp`)

All copies live under `/tmp`; the repo was not touched.

### 4.1 P1: the host case does not compile against the pre-fix header

Deleted `hm_probe_floor` / `hm_probe_target_clamped` / `hm_probe_target` from a copy of
`main/heightmap_probe.h`:

```
$ cc -std=c99 -Wall -Wextra -Werror -I /tmp/prefixA /tmp/prefixA/test_heightmap_probe.c -lm -o /tmp/hmprobe_prefix
error: implicit declaration of function 'hm_probe_floor' [-Werror=implicit-function-declaration]
error: implicit declaration of function 'hm_probe_target_clamped' [-Werror=implicit-function-declaration]
[cc exit 2]
```
`/tmp/prefixA` = current test + pre-fix header.

### 4.2 P2/P3/P4/P6: the arithmetic, reverted to the pre-fix `HEAD` header

`/tmp/prefixB` = current test + `HEAD`'s window (`const float down_max = 0.5f; … z_work >=
-down_max`) + `hm_probe_target_clamped()` replaced by the pre-fix `start_mz - travel`
(`heightmap_plugin.c:290` as it stood). Result — **12 failures**, exactly the rows the plan says
fail, and the two control rows still green:

```
PASS  5 mm above the surface is allowed
FAIL  the window refuses a start 0.500 mm below the surface (old bound, now refused)
FAIL  the window refuses a start 0.010 mm below the surface
PASS  the window allows a start at the surface (0.000) and 0.001 above it
PASS  the window allows the top of the range (6.000 mm above)
PASS  the window refuses 6.010 mm above, 2 mm below and 20 mm above (unchanged)
FAIL  defence in depth: a -0.5 mm start would still land on the floor (-91.158)
PASS  start +6.000: target -87.958 is 3.000 mm above the surface (no clamp)
PASS  start +5.000: target -88.958 is 2.000 mm above the surface (no clamp)
FAIL  start +2.000: target -91.958 is 1.000 mm below the surface (was 1.000)
FAIL  start +0.500: target -93.458 is 2.500 mm below the surface, clamped from -93.458
FAIL  start +0.000: target -93.958 is 3.000 mm below the surface, clamped from -93.958
FAIL  the clamp is what stops the misses: start - travel would be -91.958 / -93.458 / -93.958 into the board
FAIL  sweep: 25 starts in 0.000..6.000 keep every target at or above the floor (min -3.000 mm below the reference)
FAIL  miss from the clearance: the 1.000 mm penetration of row 6 does not occur at any start (max depth 3.000)
FAIL  miss from the clearance: target -91.958 is 1.000 mm below the surface, not 1.000
FAIL  guard: a target 1.000 mm under the floor (-92.158) is clamped to -92.158
PASS  guard: a legitimate target 0.500 mm above the floor (-90.658) is untouched
PASS  retract: a lift of +2.000 from the touch lands at -89.158 (clearance above the surface)
FAIL  retract: a negative lift (-5.000) is clamped to the floor (-96.158), not -96.158
FAILED (12 failures)
```
This is the bug in numbers: the pre-fix target for the standard clearance is `-91.958`, 1.000 mm
into the board, and the pre-fix window accepts a `-0.5` start.

### 4.3 P8: the 20 mm window

`/tmp/prefixD` = current test + `ui_seq_plan.h` with `UI_PROBE_SEARCH_MM 20.0f`:

```
PASS  probe.z: the search window is the constant (G91 G38.3 Z-20.000 F50)
FAIL  probe.z: the window is 20.0 mm (was 20.0)
PASS  probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-20.000 F50)
PASS  probe.z: a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)
PASS  probe.z: a missed probe returns the head by the travelled window (G91 G0 Z20.000 F300)
PASS  probe.z: the search line is relative and does not depend on mz (identical at -90.958, -88.958, -85.058)
FAILED (1 failure)
```
Confirms both halves of the plan's claim: the number assertion fails at 20 mm, **and** P9's four
properties pass at 20 mm (so P9 is a pin, not evidence).

### 4.4 P1/P10/P12/P13/P14: the guards bite on a re-broken copy

`/tmp/prefixC` = a full copy of `main/`, `scripts/`, `docs/UI_COMMANDS.md` and the test sources,
with five defects re-inserted: the mock back to `G38.2` (emitter **and** parser), the page back to
"up to 20 mm", the `rapid && !isnan(z)` branch re-added, the depth `#define` nested back inside the
travel `#ifndef`, and `down_max` back to `0.5f`:

```
GUARD FAIL  hm_move_to clamps a supplied Z … no unreachable rapid-descent branch (1 hits of "rapid && !isnan") - clamps=1 log=1 dead_branch=1
GUARD FAIL  probe floor/reach helpers defined in main/heightmap_probe.h (hm_probe_floor, hm_probe_target_clamped); HEIGHTMAP_PROBE_DEPTH_MM is used, not just defined (3 uses), and has its own #ifndef - helpers=True depth_uses=3 own_ifndef=False nested_in_travel=True
GUARD FAIL  page probe text follows the constant … - page=False served=False scripts=True mock_reads_header=True
GUARD FAIL  controller mock emits G38.3 … (1 hits of G38.2) - g38.2=1 parses=False constant=True cmd_map=True
GUARD FAIL  the abort message states the window the code implements (6 up, 0 below) - up_max=6.0 down_max=0.5 message="HM: bring Z to 0..6 mm above the surface (Z0) before probing - not below it"
GUARD 19 ok, 5 failed
[exit 1]
```

`/tmp/prefixE` = same idea for the plugin guards, with four defects re-inserted in `hm_probe_z` /
`hm_latch_reference` / the abort text / `hm_move_up` (offset added to every axis; `hm_ref_mz` taken
from `gc_get_offset`; the abort string replaced; `memcpy(target, gc_state.position, …)` back in
`hm_move_up`):

```
GUARD FAIL  hm_probe_z builds its target with hm_probe_target() and reads no offset (1 call, 1 gc_get_offset) …
GUARD FAIL  hm_ref_mz is a measurement … - assignments=['hm_ref_mz = gc_get_offset(Z_AXIS, false);']
GUARD FAIL  a failed reference aborts before any traverse ("no contact at the reference point ..." + goto failed) - message_count=0 guarded_by_ref_ok=False
GUARD FAIL  hm_move_up seeds the kept axes from the machine position (0 gc_state.position) … - machine_now=False gc_state=1 clamp=True
GUARD 20 ok, 4 failed
[exit 1]
```

### 4.5 What I could **not** demonstrate

- **P11 pre-fix**: I did not restore the wizard mock's pre-fix hand-written `Z-20.000`, its
  unconditional `G10` and its `G53` retract, so "the walkthrough fails before the card" is
  **unverified directly**. Only the `NG11`/`NG12` guard demos (§4.4) show the numbers are pinned.
- **P7 pre-fix**: I reversed 3 of the 5 facts (NG3, NG5, NG8); I did not re-create "no reference
  probe at all" and did not watch all of NG2…NG6 fail together.
- **P2's** claim that `+6`/`+5` pass pre-fix **is** demonstrated (§4.2, the two PASS control rows).

## 5. Summary

- **Executed: 15 of 16** (P1…P15). Every one produced the result the plan expects; **no case found
  a defect in the built code.**
- **PASS: 12 clean** (P1, P2, P3, P4, P5, P8, P9, P10, P12, P13, P14, P15) + **3 PASS\*** where the
  expected result holds but not for the reason the plan states (P6 tautological row, P7 false
  clause, P11 not written in the tree — §6.1–§6.3). **FAIL: 0.**
- **NOT RUN: 1** — P16 (bench), no controller on the LAN; recorded as NOT RUN, never as passed, and
  not simulated against a mock.
- **Could not be executed as written:**
  - **P11** — none of its four literal `PASS probe mock: …` checks exist in
    `scripts/test_wizard_flow.mjs`; its miss scenario (surface + 10, "head back where it started",
    "no `G10`") is not asserted there. Verified with an instrumented `/tmp` copy instead (§3/P11);
    the repo test is unchanged and still 171/171.
  - **P6 row 3** — "the *clamped* flag must be false" / "is not reported as clamped": no flag
    exists (`hm_probe_target_clamped` returns a `float`); the assertion is tautological.
  - **Literal-line mismatches** (facts hold, wording differs): P1/P10/P12/P13/P5 expected 2–4
    guard lines each and the script prints one merged line; P3/P4/P6/P7/P9/P14 differ only in
    whitespace/wording; P5 prints `-215.0002` where the plan wrote `-215.0000`; P14's message says
    "bring Z to 0..6 mm above the surface (Z0) before probing - not below it" where the plan wrote
    "within 6 mm above the surface (Z0), not below it".
- **Environment**: firmware build (`dlc32-max`) succeeded, so the plugin C compiles; the browser
  suite needs `PLAYWRIGHT_MODULE=/tmp/pw.mjs` and `PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers`,
  both present.
- **Cases that could not prove what they claimed:** P7's clause "a failed reference aborts before
  any traverse" (the code traverses first — §6.1); P6's "clamped flag" row (no flag exists —
  §6.2); P11 as written (its four checks are not in the tree — §6.3); P3's note that the call site
  is covered by other guards (it is covered by none — §6.4); and all of P16 (not run).

## 6. What execution shows the plan or the design gets wrong

1. **P7's "a failed reference aborts before any traverse" is false of the code, and the guard that
   says it does not test it.** `main/heightmap_plugin.c` probes the reference at `:658`, retracts
   at `:682`, **traverses to the first grid point at `:696`**, probes it at `:719`, and only then,
   when that point also missed, prints `"HM: no contact at the reference point - check the clip,
   jog lower and retry"` at `:725` inside `if(!ref_ok)`. That is design D1 v4's fallback and it is
   the right behaviour — but the guard's check is only `message_count == 1` and "the message sits
   in an `if(!ref_ok)` block", so the guard certifies a policy the firmware does not run, which is
   exactly the `docs/FIXBUG.md` R2 failure mode the plan warns about elsewhere. Either the guard
   text or the case must change (the design, not the code, is what the sentence should describe).
   The same sentence in **P16 row b** ("lift the head 20 mm, start a run → `no X/Y motion`") is
   also wrong for the same reason: the run traverses to the first point before it gives up.
2. **P6's "clamped flag" row is unassertable as written** (no flag exists) and the assertion that
   stands in for it (`NEAR(exact, floor) && !NEAR(exact, floor - 0.001f)`) is a tautology. The
   *number* is right; the sentence is not testing anything.
3. **P11's four literal checks do not exist.** The tree's miss check asserts only "reports it,
   does not alarm, does not zero" and never looks at the sent lines — the very hole the plan
   described for the *pre-fix* tree. The behaviour is now right (verified in §3/P11), but the case
   as written cannot be run.
4. **P3's escape hatch is empty**: it says "does not prove that the plugin refuses the run at
   `-0.5` — NG5/P7's ordering guard plus the message guard (P14) cover the call site". They do
   not: `hm_z_window_ok` appears in exactly one place in `main/heightmap_plugin.c` (`:582`) and in
   **no** guard at all. Nothing in the suite asserts that a `-0.5` start is refused — the only
   check that the call site exists is that the firmware compiles. The host case proves the helper;
   the refusal path itself is unproven.
5. **P14's predicted message text is not the shipped text** ("within 6 mm above the surface (Z0),
   not below it" vs "HM: bring Z to 0..6 mm above the surface (Z0) before probing - not below
   it"). The guard's assertion (`'0..6' in msg`, `'not below' in msg`) passes, so the guard is
   satisfiable by prose that only names the two numbers — it does not pin the sentence.
6. **P5's expected `-215.0000` is `-215.0002`** in output, because the fixture converts the
   position through steps/mm. Cosmetic, but a literal-`PASS`-line plan should say so.
7. **Nothing verifies the reference *touch* itself on the host or in the guards beyond "the
   assignment comes from `sys.probe_position`"** — the physical reference is P16, which did not
   run. That is consistent with the plan's section 7, and it is the largest unproven area of D1.

## 7. What this run does not prove

- P16 (a…f): the physical reference touch, a real 0.2 mm scratch, the 6 mm window on hardware, the
  `/api/hmlog` lines of a failed run, the refusal of a `-0.5` start on the machine.
- That the refusal path at `-0.5` runs (see §6.4): only the helper's arithmetic is tested.
- That the wizard mock and `ui_seq_plan.c` produce identical line sequences (the plan's section 7:
  properties, not a diff) — I confirmed the properties on both, not equality.
- The compensation arithmetic, the map format, `ref_z`, resume-by-count: untouched by this card and
  covered (unchanged) by the rest of the green suite, not re-derived here.
