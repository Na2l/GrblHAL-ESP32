# Test run: heightmap / probe fixes (card `hm-probe-test-run`)

Card: `hm-probe-test-run` (tester). Runs the approved plan `docs/TESTPLAN_HM_PROBE.md` **v3**
against the built tree for card `bugfix-heightmap-probe-shipped`.
Design under test: `docs/DESIGN_HM_PROBE.md` v3. Open rows: `docs/FIXBUG.md` 5, 6, 9, 10.

Repo `/workspace`, working tree as delivered (deliberately dirty; nothing committed, checked
out, stashed or reverted). No file under `main/`, `tests/` or `scripts/` was modified. The only
file written by this run is this report (plus `docs/UI_COMMANDS.md`, rewritten by the page sweep
that `scripts/test_all.sh` runs - its own generated output, as expected).

Environment actually used, exactly as the card says:

```
host     tests/run_host_tests.sh            (8 binaries, then tests/test_source_invariants.sh)
guard    tests/test_source_invariants.sh
browser  PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
           node scripts/test_wizard_flow.mjs
all      scripts/test_all.sh
```
`bench curl` (C11b) has no controller here: **NOT RUN**.

---

## 0. Summary

| id | verdict | literal proof (trimmed) |
|---|---|---|
| C1 | **PASS** | `GUARD ok  clearance constant defined once (main/motion_defaults.h:20:#define PCB_CLEARANCE_MM 2.0f)` |
| C2 | **PASS** | `PASS  clearance: the page prints the firmware clearance (2.5), not its own literal  (Z zeroed at the surface, retracted 2.5 mm.)` |
| C3 | **PASS** | `GUARD ok  page fallback equals the C constant (2 == 2.0f)` + `the served page carries the seed (app_assets.h 1 == index.html 1)` |
| C4 | **PASS** (host half mis-written, see D2) | `PASS  probe: nothing moves before it probes (no clearance lift, no XY jog)  (probeAt 0 before: [])` |
| C5 | **PASS** on evidence, **half un-implemented** (see D3) | `PASS  a missed probe skips the zero and retracts the travel (G91 G0 Z20.000 F300)`; "no `G10` anywhere in the plan" asserted by nothing in the suite - verified out-of-tree, `5 steps, 4 lines, 0 matching 'G10'` |
| C6 | **PASS** | `GUARD ok  traverse calls pass NAN for z (2/2: 586,598)` |
| C7 | **PASS** (number in the plan is wrong, see D4) | `PASS  keep: machine Z -90.9580 stays -90.9583 with offset -90.9580 (not -181.9160)` |
| C8 | **PASS** | 6 `PASS` lines + `OK (0 failures)`; `GUARD ok  no dead probe helper referenced ... 0 hits` |
| C9 | **PASS** on the built tree, **premise false** (see D6) | `PASS  partial: the 4 measured points are kept (count 4)` |
| C10 | **PASS** | `PASS  ring: 30 lines -> the last 24, oldest-first (first L07, last L30, 24 lines)` |
| C11(a) | **PASS** | `GUARD ok  log machine fields fed from sys.position/probe_position/target[Z_AXIS] (4/4)` |
| C11(b) | **NOT RUN** | no real controller on the LAN (bench curl). Not passed, not faked. |
| C12 | **PASS** | `ALL TESTS PASSED` (`171/171 page checks passed`, `18/18 pages walked`, `GUARD 10 ok, 0 failed`) |
| C13 | **PASS** (with C9) | `GUARD ok  no heightmap_reset() in hm_start_probe's failure path (failed: -> end, 0 hits)` |

**12 of 13 cases executed and passed. 1 NOT RUN (C11b). 0 failed.**

No failure was produced, so nothing is returned to the build on test evidence. Seven defects in
the *plan text* were found (wrong literal numbers, moved line numbers, two assertions the plan
claims exist but that are not in the suite) and one **build deviation from the design** (D6:
product code added to `main/heightmap.c`/`.h` while design D5 says "zero product lines change").
They are listed in section 4; none of them makes a green case red.

---

## 1. C1, C3, C6, C8, C11(a), C13 - the source guards (one run, six cases)

```
$ tests/test_source_invariants.sh
GUARD ok    clearance constant defined once (main/motion_defaults.h:20:#define PCB_CLEARANCE_MM 2.0f)
GUARD ok    retired clearance names gone (UI_CLEARANCE_MM, PCB_RETRACT_MM, HEIGHTMAP_RETRACT_MM: 0 hits)
GUARD ok    traverse calls pass NAN for z (2/2: 586,598)
GUARD ok    log machine fields fed from sys.position/probe_position/target[Z_AXIS] (4/4)
GUARD ok    page fallback equals the C constant (2 == 2.0f)
GUARD ok    the served page carries the seed (app_assets.h 1 == index.html 1)
GUARD ok    no heightmap_reset() in hm_start_probe's failure path (failed: -> end, 0 hits)
GUARD ok    the resume path starts at live->count (heightmap_plugin.c, not 0)
GUARD ok    no dead probe helper referenced (hm_probe_target_machine, hm_clearance_machine: 0 hits)
GUARD ok    the probe test no longer claims a floor (0 lines matching "does not move the floor|clearance machine Z|floor = centre")

GUARD 10 ok, 0 failed
EXIT=0
```

The guard prints **10** lines, not the 8 the plan's C1/C13 blocks show: guards 9-10 are C8's
absence checks and were added by the build (they are correct - see the pre-fix run in section 3,
where both fail). The plan text was not updated. `retired clearance names ... 0 hits` covers
`main/*.c main/*.h tests/*.c scripts/*.mjs scripts/lib/*.mjs`, so the mock/comment hits F1 warned
about are gone too.

Extra receipts read from the tree (not from the guard):

- `main/motion_defaults.h:20` is the one define; the header is 20 lines (a 10-line comment block
  explaining the number), which is why the plan's `(main/motion_defaults.h:1)` is stale.
- Traverse call sites today: `main/heightmap_plugin.c:586` and `:598`, both `NAN`
  (the plan says `:596,608`).
- `main/index.html:1821` `const PCB_CLEARANCE_MM_FALLBACK = 2;` / `:1822` the seed line;
  `main/app_assets.h:9251-9252` carries the same two lines (served copy not stale).
- `failed:` is at `main/heightmap_plugin.c:652`, `hm_report_status` at `:671`,
  `start = live->count;` at `:556` (the plan says `:662`, `:681`, `:566`).
- C11(a) call sites, machine fields fed from machine sources:
  `:198` `move ... mz=%.3f` <- `target[Z_AXIS]`;
  `:576` `parse: mz=%.3f offset=%.3f (=Z0)` <- `sys.position[Z_AXIS]/steps` (`offset=` from
  `hm_surface_machine` is labelled, as R4 requires);
  `:606` `pt ... ABORT start_mz=%.3f touched=%.3f` <- `before` / `sys.position[Z_AXIS]/steps`;
  `:613` `pt ... start_mz=%.3f touch_mz=%.3f dev=%.3f` <- `before` / `machine_z` / `dev` by name.

### Guard sensitivity (mutation checks, run on a scratch copy in `/tmp`, repo untouched)

```
M1  start = live->count  ->  start = 0
    GUARD FAIL  the resume path does not take start from live->count
M2  hm_move_to(x0, y0, NAN, ...)  ->  hm_move_to(x0, y0, PCB_CLEARANCE_MM, ...)
    GUARD FAIL  traverse calls pass NAN for z (1/2): 586: ... 598: ... NAN ...
M3  a second '#define PCB_CLEARANCE_MM 2.0f' appended
    GUARD FAIL  clearance constant defined 2 times: main/heightmap_plugin.c:770... main/motion_defaults.h:20...
restore
    GUARD 10 ok, 0 failed
```
So guards 1, 3 and 8 are not vacuous: they fail on exactly the mutation that reintroduces the bug
they describe (C1, C6, C13b).

One weakness worth recording (not a failure): guard 4 is **call-granular** - it accepts a call if
*any* argument matches a machine source and no `gc_get_offset`/`gc_state.position` appears. A
per-argument swap inside the multi-field call at `:613` would not be caught. C11(a) pins the call,
not each field.

---

## 2. C2 - the page follows the firmware number (browser)

```
$ PLAYWRIGHT_MODULE=/tmp/pw.mjs PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
    node scripts/test_wizard_flow.mjs
...
PASS  probe: zeroes Z and retracts  (true)
PASS  probe: uses G38.3, so a miss is information and not ALARM:5  (["G91 G38.3 Z-20.000 F50"])
PASS  probe: nothing moves before it probes (no clearance lift, no XY jog)  (probeAt 0 before: [])
PASS  probe: ends at the clearance (2 mm) above the touched surface, one retract at most  (["G90 G53 G0 Z-88.958 F300"] mz -88.958)
PASS  clearance: the page prints the firmware clearance (2.5), not its own literal  (Z zeroed at the surface, retracted 2.5 mm.)
PASS  clearance: the stored origin Z is mz + the firmware clearance (2.5)  (wosZ -85.958 = mz -88.458 + 2.5, wcs.z -85.958)
PASS  clearance: the saved /wcs.json carries that Z  ({"x":-215,"y":-120,"z":-85.958,"project":"relay4","saved":"..."})
PASS  clearance: with no reference at all it leaves Z alone instead of guessing a height  (added 0 move(s), wcs was true)
...
171/171 page checks passed
EXIT=0
```

- The message reads `retracted 2.5 mm.` **after** `wizProbeZ()` returned, i.e. read from the live
  `#wizprobemsg` node, not captured on the way through (design T5). Row 1's user-visible half is
  delivered.
- `wosZ - mz == 2.5` exactly, and the POSTed `/wcs.json` carries that Z. A page-side literal
  would leave 2 and fail.
- The mock's `machine.clearance_mm` is restored to 2 after the block.

The plan's own numbers are wrong (D1 in section 4): it predicts `mz -88.958` and
`wosZ -86.458`. The mock retracts **the reported clearance** (`clearanceTarget()` =
`wco.z + clearance_mm`), so starting from surface `-90.958` the head ends at `-88.458` and the
origin at `-85.958`. The invariant the case asserts (`wosZ - mz == 2.5`) holds; only the plan's
expected arithmetic is stale.

---

## 3. C4, C5 - Probe Z0 moves nowhere before the search, and a miss sends no `G10`

### C4 (row 2) - host + browser

Browser half, from section 2's run:

```
PASS  probe: uses G38.3, so a miss is information and not ALARM:5  (["G91 G38.3 Z-20.000 F50"])
PASS  probe: nothing moves before it probes (no clearance lift, no XY jog)  (probeAt 0 before: [])
```
`probeAt 0` = the `G38.3` is the first line sent; `before: []` = nothing Z-moving (and no jog)
ahead of it. This is the plan's literal, matched exactly. Same checks exist twice
(`scripts/test_wizard_flow.mjs:704-707` in the `LIVE` half, `:1762-1765` in the offline/CI half).

Host half: the plan's literal `PASS probe.z: nothing moves before the search - the first step is
the G38.3 line itself (G91 G38.3 Z-20.000 F10)` **does not exist**; it is not in
`tests/test_ui_seq.c` and never prints. What exists (`tests/test_ui_seq.c:103-111`) is:

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_ui_seq.c main/ui_seq_plan.c -lm -o /tmp/uiseq && /tmp/uiseq
  probe.z (head on the surface)
    G91 G38.3 Z-20.000 F10       mz  -92.829  workZ    0.000
    ...
PASS  probe searches the machine window (20 mm) and does not alarm on a miss
PASS  the page no longer contributes a travel number
```
That assertion checks step 0 *is* the `G38.3`/`Z-20.000` line; since step 0 is the first step
emitted, "nothing moves before it" is implied but not walked over steps 0..4 as the plan describes.
Verdict for C4: the property is proven (browser half, plus this host half with a different
message); the plan's literal is mis-written (D2).

### C5 (row 3) - host

Present and matching:

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_ui_seq.c main/ui_seq_plan.c -lm -o /tmp/uiseq && /tmp/uiseq
PASS  a missed probe skips the zero and retracts the travel (G91 G0 Z20.000 F300)
```
Absent: the plan's second line `PASS  a missed probe sends no G10 anywhere in the plan (5 steps,
0 matching lines)`. `tests/test_ui_seq.c:114-124` checks only step 2 (empty) and step 3
(`G91 G0 Z20.000`); it never walks all five steps looking for `G10`. I verified the property
out-of-tree with a throwaway harness (`/tmp/scan_g10.c`, same `ui_seq_plan()`, `probe_found=false`,
`mz = wco_z + 1.5`):

```
$ cc -std=c99 -Wall -Wextra -Werror -I main /tmp/scan_g10.c main/ui_seq_plan.c -lm -o /tmp/scan_g10 && /tmp/scan_g10
step 0 -> 1 'G91 G38.3 Z-20.000 F10'
step 1 -> 1 'G90'
step 2 -> 0 ''
step 3 -> 1 'G91 G0 Z20.000 F300'
step 4 -> 1 'G90'
5 steps, 4 lines, 0 matching 'G10'
EXIT=0
```
The property holds, but **the case as written is not implemented** (D3): half of C5 rests on a
harness I wrote in `/tmp`, not on the suite. Row 3's "miss = information" is still only host-proven;
F4's mock limitation (neither browser mock gates its `G10`) is unchanged, so no browser case claims
row 3.

---

## 4. C7 - keep-Z does not add the offset twice (host)

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_frames.c -lm -o /tmp/hmframes && /tmp/hmframes
PASS  keep: machine Z -90.9580 stays -90.9583 with offset -90.9580 (not -181.9160)
PASS  keep: X and Y unchanged at -215.0002, -120.0000
PASS  X only: work 10.0000 -> machine -205.0000 (offset -215.0 applied once, not -420.0000)
PASS  X only: Y and Z unchanged at -120.0000, -90.9583
PASS  Y only: work 40.0000 -> machine -80.0000 (offset -120.0 applied once, not -200.0000)
PASS  Z only: work -2.5000 -> machine -93.4580 (offset -90.958 applied once, not -184.4160)
PASS  X+Y: work (10.0000, 40.0000) -> machine (-205.0000, -80.0000), Z kept -90.9583
PASS  work 0.0000 with offset 100.0000 -> machine 100.0000, not 200.0000

OK (0 failures)
```
8 of 8 lines, the bug's signature (`-181.9160`) named in the message. The printed values are
`-90.9583` / `-215.0002`, not the plan's `-90.9580` / `-215.0000`: the fixture goes through
`round(mm * steps_per_mm)` at 641.03 steps/mm and back, which costs 0.0003 mm - inside the test's
`1e-3` tolerance, so the assertion passes and the plan's literal is simply wrong (D4).

---

## 5. C8 - the dead-helper test no longer certifies the opposite policy (host + guard)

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
Exactly the six lines the plan lists (F2's trim is right: `depth`/`retract` gone, `off` kept -
the file compiles under `-Werror`). Guard side: section 1's lines 9-10, `0 hits` / `0 lines`.

---

## 6. C9 + C13 - row 11 as a pair (data + wiring)

Ordered together, as the plan intends: C9 proves `heightmap.c` keeps the points; C13 proves the
plugin does not throw them away.

### C9 (host, `tests/test_heightmap_live.c`)

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_live.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmlive && /tmp/hmlive
...
PASS  partial: a grid with 4 of 9 points does not complete
PASS  partial: the map is invalid, not ready
PASS  partial: the 4 measured points are kept (count 4)
PASS  partial: heightmap_get() still refuses it, so nothing applies compensation
PASS  partial: no compensation is derived from a partial map
PASS  resume: re-enters probing with the same 4 points (count 4)
PASS  resume: finishing the grid makes the map ready (count 9)
PASS  resume: compensation at the centre is 0.0000 after the resume
...
OK (0 failures)
```
All seven of the plan's lines are present (plus `partial: no compensation is derived from a
partial map` and the trailing `reset: no map reported`). The fixture is the plan's: `(0,0),(0,1),
(0,2),(1,0)` with Z `-2.500, -2.400, -2.300, -2.450`, then the five remaining points.

### C13 (guard)

```
GUARD ok    no heightmap_reset() in hm_start_probe's failure path (failed: -> end, 0 hits)
GUARD ok    the resume path starts at live->count (heightmap_plugin.c, not 0)
```
Plugin receipts: `failed:` at `:652`, `hm_report_status` at `:671`, no `heightmap_reset(` in
between (the four remaining calls are at `:420`, `:470`, `:478`, `:739`, all outside
`hm_start_probe`); the resume arm `if(hm_resume) {` at `:552` takes `start = live->count;` at
`:556`, with `start = 0;` only in the "nothing to resume" `else`.

### Why the pair matters - verified by mutation, not by assertion

Re-adding the row-11 bug to a copy of today's tree (`/tmp/mut`, repo untouched) leaves C9 green
and only C13 red - exactly what the plan says:

```
$ # heightmap_reset(); inserted right after 'failed:' in the copy
$ sh tests/test_source_invariants.sh
GUARD FAIL  heightmap_reset() inside hm_start_probe's failure path (1 hits)
GUARD 9 ok, 1 failed          (exit 1)
$ cc ... tests/test_heightmap_live.c ... && /tmp/mut_live
PASS  partial: the 4 measured points are kept (count 4)
OK (0 failures)               (exit 0)
```
So row 11 is gated by C13, and C9 is not a gate for it - the plan's own conclusion, confirmed.

---

## 7. C10 - the log ring (host)

```
$ cc -std=c99 -Wall -Wextra -Werror -I main tests/test_hm_ring.c main/hm_ring.c -o /tmp/hmring && /tmp/hmring
PASS  ring: 5 lines come out oldest-first (L01 L02 L03 L04 L05)
PASS  ring: 30 lines -> the last 24, oldest-first (first L07, last L30, 24 lines)
PASS  ring: the 25th-oldest line is gone (L06 is not in the output)
PASS  truncate: a 200-byte line is stored as 95 bytes, not an overrun (strlen 95)
PASS  json: 5 lines -> ["L01","L02","L03","L04","L05"]
PASS  json: 24 maximal lines fit the 3072-byte handler buffer (2353 bytes, ends with ']')
PASS  json: an empty ring is [] (got [])

OK (0 failures)
```
The six plan lines plus an empty-ring case. `main/hm_ring.c`/`hm_ring.h` exist and are in
`tests/run_host_tests.sh`; `main/CMakeLists.txt` carries the source (tracked, modified).

---

## 8. C11(b) - NOT RUN

`/api/hmlog` against a real controller needs a board on the LAN. There is none in this
environment (no `B=http://192.168.x.x` reachable, no serial/OTA device). The four bench `curl`
assertions - HTTP 200, `application/json`, `length == 24`, order oldest-first->newest, machine Z
in the `move`/`pt`/`failed` elements - were **not executed**. Reported as NOT RUN, not as passed,
and not simulated against the browser mock (the plan rejects that for the right reason: the mock
would be testing the mock). C11(a)'s guard plus C10's ring are the CI-side evidence for row 12.

---

## 9. C12 - the gate

```
$ scripts/test_all.sh
== host tests (C) ==          (8 binaries; 8 x 'OK (0 failures)' / 'OK (1 replayed, 0 failures)')
GUARD 10 ok, 0 failed
== CAM helper tests ==        Ran 33 tests in 0.145s   OK
== wizard walkthrough (real browser, mocked controller) ==
171/171 page checks passed
== page sweep: every page, every control, UI command -> G-code map ==
18/18 pages walked, 69 actions captured → docs/UI_COMMANDS.md
OK
ALL TESTS PASSED
EXIT=0
```
Host entry point, per binary: `OK (0 failures)` x7 plus the replay's `OK (1 replayed, 0 failures)`,
then the guard. Both new binaries and the guard are in `tests/run_host_tests.sh`, so `host-all`
cannot be green while they are skipped. `docs/UI_COMMANDS.md` was rewritten by the sweep - its own
output, left as is.

---

## 10. Pre-fix checks (plan section 5): what I proved cheaply, what stays unverified

The pre-fix tree is `git archive HEAD` (`dd76826`) extracted to `/tmp/pfhead` - a read-only git
export, no checkout, no stash, no change to the working tree. The current guard script was copied
in and run there.

**Verified by execution**

- **C1, C3, C6, C11(a), C13** - one run of today's guards against the pre-fix tree:
  ```
  GUARD FAIL  clearance constant defined 0 times:
  GUARD FAIL  retired clearance names still present (9 hits): main/heightmap_plugin.c ...
  GUARD FAIL  traverse calls pass NAN for z (1/3): 479: hm_move_to(x0, y0, surface_z + HEIGHTMAP_RETRACT_MM, ...)  488: ... NAN ...  517: hm_move_to(gc_state.position[X_AXIS] - gc_get_offset(X_AXIS, false), ...)
  GUARD FAIL  log machine fields fed from other sources (0 of 0)
  GUARD FAIL  page fallback does not match the C constant (page 'none', C 'none', seed lines 0)
  GUARD skip  the served page carries the seed (main/app_assets.h not generated yet)
  GUARD FAIL  heightmap_reset() inside hm_start_probe's failure path (1 hits)
  GUARD FAIL  the resume path does not take start from live->count
  GUARD FAIL  dead probe helper still referenced (6 hits): main/heightmap_plugin.c main/heightmap_probe.h tests/test_heightmap_probe.c
  GUARD FAIL  the probe test still claims a policy the firmware does not use (1 lines)
  GUARD 0 ok, 9 failed, 1 skipped     (exit 1)
  ```
  (The plan guessed "2 defines and 3 retired names" for C1; the guard counts defines *of
  `PCB_CLEARANCE_MM`*, which does not exist pre-fix, so it reports 0. The verdict is the same:
  fails. Note `main/ui_seq_plan.h` is not in `HEAD` at all, so the three-literals state the design
  describes predates this commit series and is not reproducible from git.)
- **C8** - the pre-fix probe binary is **exit 0** and prints the policy the firmware does not use:
  ```
  PASS  clearance machine Z = -96.866
  PASS  probe target machine Z = -99.866
  PASS  descent = 3.00 mm (bounded, not 25)
  OK (0 failures)
  ```
  i.e. a "suite is green" case would pass pre-fix, and the guard's absence check is what fails
  there (last line above).
- **C10** - the ring test cannot exist pre-fix:
  ```
  $ cc -I /tmp/pfhead/main tests/test_hm_ring.c
  tests/test_hm_ring.c:17:10: fatal error: hm_ring.h: No such file or directory
  ```
- **C13(b)** / C1 / C6 - mutation checks in section 1 (M1, M2, M3).
- **C13(a) vs C9** - the "re-add the reset today and C9 stays green" claim in section 6.

**Verified by reading the pre-fix source, not by running the case**

- **C7** - the frames test cannot be built against pre-fix headers
  (`error: implicit declaration of function 'hm_machine_now'` /
  `'hm_work_to_machine'`), so the plan's "-181.916 fails on the number" was not executed. The
  arithmetic it describes *is* in the pre-fix plugin: HEAD's `hm_move_to` does
  `memcpy(target, gc_state.position)` and then `target[idx] += gc_get_offset(idx, false)` for every
  axis, so the kept Z `-90.958` with offset `-90.958` becomes `-181.916`. Read, not run.
- **C2** - the pre-fix page has `const PCB_RETRACT_MM = 1` (`HEAD:main/index.html:1696`) and the
  probe message `'Z zeroed at the surface, lifted 5 mm.'` (`:3143`), so neither `/retracted 2.5 mm/`
  nor a `wcsSave` delta of 2.5 can pass there. Read, not run (the case did not exist pre-fix).

**Unverified**

- **C4, C5** - `main/ui_seq_plan.c`/`.h` and `tests/test_ui_seq.c` do not exist at `HEAD`, so the
  "pre-fix firmware lifted via the page / sent `G38.2` with an ungated `G10`" state is not in git
  and cannot be rebuilt here. The plan itself calls C4's host half a regression guard and says it
  cannot see that history; C5's pre-fix claim stays **unverified**.
- **C9** - the plan's claim is "pre-fix `count` is 0 after the failure". The test does not compile
  against `HEAD` (`implicit declaration of heightmap_resume_begin`), and `heightmap_complete()`
  itself was not exercised there, so this is **unverified**. See D6 - the pre-fix module does not
  even have the resume entry point the case needs.

---

## 11. Cases that cannot be executed as written (plan defects, not build failures)

All are in the **plan text**. None changes a verdict; each is a place where a reader following the
plan literally would not reproduce the run.

| # | case | what the plan says | what the tree has |
|---|---|---|---|
| D1 | C2 | expected `(wosZ -86.458 = mz -88.958 + 2.5)` and `/wcs.json` `{"z":-86.458,...}`; check names `the stored origin Z uses the firmware clearance` / `the page prints the firmware clearance (2.5)` | the mock retracts the reported clearance, so `mz = -88.458`, `wosZ = -85.958`, POSTed `z = -85.958`; the real check strings are `... prints the firmware clearance (2.5), not its own literal` and `... the stored origin Z is mz + the firmware clearance (2.5)`. The asserted invariant is `wosZ - mz == 2.5` and it holds. |
| D2 | C4 | host half is a "new assertion" printing `PASS probe.z: nothing moves before the search - the first step is the G38.3 line itself (G91 G38.3 Z-20.000 F10)` | that assertion is not in `tests/test_ui_seq.c`; the equivalent one is `:103-111` and prints `PASS probe searches the machine window (20 mm) and does not alarm on a miss`. The browser half matches the plan exactly. |
| D3 | C5 | `PASS a missed probe sends no G10 anywhere in the plan (5 steps, 0 matching lines)` | not in the suite at all; `:114-124` checks only steps 2 and 3. The property is true - I proved it out-of-tree (`/tmp/scan_g10.c`, 5 steps, 0 `G10`) - but the case as written is half unwritten. |
| D4 | C7 | `PASS keep: machine Z -90.9580 stays -90.9580 ...` / `-215.0000` | prints `-90.9583` / `-215.0002` (step quantization at 641.03 steps/mm); passes inside the test's `1e-3` tolerance. |
| D5 | C1, C3, C6, C13 | `main/motion_defaults.h:1`; `page fallback ... (2.0 == 2.0f)`; traverse `(2/2: heightmap_plugin.c:596,608)`; `heightmap_reset() ... (failed: -> end)`; `resume path ... (heightmap_plugin.c:566, not 0)`; `GUARD 8 ok, 0 failed` | `main/motion_defaults.h:20`; `(2 == 2.0f)` (the page literal is `2`, numerically equal); `(2/2: 586,598)` with no file name; `(failed: -> end, 0 hits)`; `(heightmap_plugin.c, not 0)`; 10 guard lines, `GUARD 10 ok, 0 failed`. Line numbers in the plan predate the build. |
| D6 | C9 (and design D5) | "Zero product lines change for this row, so this case must be green on the unmodified `heightmap.c`" | the build **added product code**: `heightmap_resume_begin()` in `main/heightmap.c` (`@@ +10`) and its declaration plus `heightmap_plugin_set_resume()` / `heightmap_plugin_log_json()` in `main/heightmap.h` (`@@ +12`). Against HEAD's `heightmap.c` the case does not compile (`implicit declaration of function 'heightmap_resume_begin'`). No motion behaviour changed, but D5's "no product change" premise is false and C9 cannot be run against the module state the plan describes. |
| D7 | C13 | `main/heightmap_plugin.c:662-678` (failure path), `:562-575`/`:566` (resume), `:681` (`hm_report_status`) | `failed:` `:652`, function ends `:671`, `if(hm_resume)` `:552`, `start = live->count;` `:556`. Same guards, moved lines. |

Not a defect, recorded so nobody re-reports it: `main/index.html` still carries a bare `2 mm` in
help text (F5) and `WIZ.wosZ = mz + clearance` still stores `surface + 2 x clearance` (F7/R4). No
case in this run asserts against either, by design, and nothing here wants them changed.

---

## 12. Bottom line

- **12 / 13 cases executed and passed** (C1-C10, C12, C13; C11 counted as half).
- **1 NOT RUN:** C11(b), the `/api/hmlog` bench check - no controller on the LAN. Not passed, not
  mocked.
- **0 failures.** No case asks for a FIXBUG row 5/6/9/10 change; the open-row scope rule held.
- **Plan text needs a v4** for D1-D5 and D7 (stale numbers and line numbers, two assertions C4/C5
  claim that are not in the suite). C9's premise (D6) needs a decision: `heightmap_resume_begin()`
  is new product code, so the plan's "no product change" premise and the design's row-11 evidence
  cell are both out of date.
- Row 11's gate is C13, not C9 - confirmed by re-adding the bug (C9 stays green, C13 goes red).
