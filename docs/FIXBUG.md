# Bug-fix TODO (heightmap & probe frames)

Owner: lead. Opened 2026-12-06. Scope: the WORK/MACHINE coordinate mess in
`main/heightmap_plugin.c` and the probe paths in `main/ui_seq_plan.c` + `main/index.html`.

Every entry below is a real failure seen on the machine, with the reason it happened.

Everything below came out of one sequence of failures while fixing "the probe lifts the
wrong amount" and "the grid crashes into the board". The common cause is that the plugin
converts between WORK and MACHINE coordinates by hand in five places, and the comments
disagree about what `gc_state.position` holds.

**The rule (from the G-code spec and the core):** `G53` = machine, `G90` = work; `mc_line()`
and `mc_probe_cycle()` take **machine** only.

```c
machine(axis)      = sys.position[axis] / settings.axis[axis].steps_per_mm
work(axis)         = machine(axis) - gc_get_offset(axis)
to_machine(axis,w) = w + gc_get_offset(axis)        // the ONLY place an offset is added
```

## Bugs found

| # | bug | why it happened | state |
|---|---|---|---|
| 1 | probe retract was 1 mm but the page said 5 mm | text and code drifted; nobody read the firmware's number | fixed (ONE number, `PCB_CLEARANCE_MM` in `main/motion_defaults.h`; the page reads `clearance_mm` from `/api/poll`, `tests/test_source_invariants.sh`) |
| 2 | Probe Z0 lifted 5 mm before probing | an "approach clearance" I added; the old code never did it | fixed (nothing moves before the search line) |
| 3 | Probe Z0 used `G38.2`, so a miss was `ALARM:5` and locked the machine mid-probe | `G38.2` errors on no contact; a probe is a measurement | fixed for the PAGE (`G38.3`, head returns, page reports). **The grid path did not get it** - see row 13 |
| 4 | probe target derived from `wco_z` while establishing Z0 | circular: the probe defines the surface it was aimed at | fixed (relative: `current - travel`, 20 mm window) |
| 5 | grid probe buried the bit on a miss | `hm_probe_target_machine(offset, 0.1)` = an absolute height 0.1 mm below Z0 | fixed: the target is `max(start_mz - HEIGHTMAP_PROBE_TRAVEL_MM, hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM)` - a measured floor, and the clamp IS the guard (`hm_probe_target()`/`hm_probe_target_clamped()`, `tests/test_heightmap_probe.c` D2 table, guards NG1/NG9) |
| 6 | grid probe then missed on every low point | the same number was used as *reach* and as *penetration* | fixed: two numbers, two jobs - `HEIGHTMAP_PROBE_TRAVEL_MM` (3.0, a reach below the start) and `HEIGHTMAP_PROBE_DEPTH_MM` (0.2, a floor below the run's measured reference, each in its own `#ifndef`). A miss from the standard clearance now stops 0.200 mm under the touch instead of 1.000 mm, at every start the window allows (25-start sweep in `tests/test_heightmap_probe.c`) |
| 7 | traverse to the first point computed `work 0 + 2 mm` | `surface_z = 0.0f` hard-coded work zero, converted with an offset read right after `G10` (stale) | fixed (traverse sends X/Y only; both call sites pass `NAN` for z, `tests/test_source_invariants.sh`) |
| 8 | traverse with "keep Z" plunged ~96 mm | `hm_move_to` copied `gc_state.position` (machine) **and added the offset**, so the kept axes were one work offset away | fixed (`sys.position/steps` for the kept axes, each argument converted once - `hm_machine_now()`/`hm_work_to_machine()`, `tests/test_heightmap_frames.c`) |
| 9 | probe X/Y target = `machine + offset` | same double conversion in `hm_probe_z` | fixed: the target comes from `hm_probe_target()` - every axis from `sys.position`, only Z replaced - so X/Y equal the current machine X/Y and the core's axis mask carries the Z bit alone. No `gc_get_offset()` remains in `hm_probe_z` (`tests/test_heightmap_frames.c` asserts the array, guard NG1 pins the call) |
| 10 | the descent guard could never fire | `floor_mz` built from the same `gc_get_offset()` as the target | fixed: the floor is `hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM` from a MEASURED touch, latched per run; `hm_move_to` clamps a supplied Z to it and logs, and the unreachable `rapid && !isnan(z)` branch is gone (guards NG2/NG7/NG8) |
| 11 | a failed grid run threw the measured points away | `heightmap_reset()` in the failure path | fixed (keep points, `Invalid`, resume at `count` - `tests/test_heightmap_live.c`, and the plugin's failure path is pinned by `tests/test_source_invariants.sh`) |
| 12 | no way to see what a failed run did | console ring is drained by the page and boot lines precede it | fixed (`/api/hmlog`, 24 lines, machine Z in every field except `dev=`, which is a deviation by name; ring + JSON host-tested in `tests/test_hm_ring.c`) |
| 13 | a miss on a GRID point put the machine in `ALARM:5` mid-run, which made row 11's "keep the points and resume" unreachable | `hm_probe_z` passed `flags = {0}` to `mc_probe_cycle()`, i.e. `G38.2` semantics: `motion_control.c` raises `Alarm_ProbeFailContact` whenever `probe_is_no_error` is clear. Row 3 fixed the UI probe's G-code word and never looked at the plugin's own cycles. You cannot resume from an Alarm | fixed: every plugin probe sets `probe_is_no_error` (the reference probe and every grid point - no call site in the run wants `G38.2` semantics), so a miss stops at the target and the plugin reports it; the map keeps its points and `resume` works (row 11, `tests/test_source_invariants.sh` guard 7) |

## Fixed by the probe-safety card (rows 5, 6, 9, 10 + R3)

- **R3 - `hm_move_up()` seeded the kept X/Y axes from `gc_state.position`.** That is the
  PARSER's machine position: fresh only once something has synced it, and nothing synced it
  after a probe, so a retract could carry a stale X/Y. **Fixed here**, because the guard work
  touched the function anyway: the kept axes come from `sys.position` through
  `hm_machine_now()`, only Z is changed, the parser cache is synced from the machine
  (`gc_sync_position()`), and a negative argument (a descent) goes through the same floor
  clamp the probe targets use instead of being trusted. `hm_move_to` got the same treatment.
  Guards NG7/NG8; the frames arithmetic it uses is `tests/test_heightmap_frames.c`.
- **The reference probe (D1)** is new: one probe at the head's current X/Y before any
  traverse, `hm_ref_mz = sys.probe_position[Z]/steps`, re-measured on every run including a
  resume; a gap under the head falls back to the first grid point, and only if that also
  misses does the run abort - `HM: no contact at the reference point - check the clip, jog
  lower and retry` - with nothing measured. EVERY reference attempt, touch or miss, is followed
  by the same clearance retract every grid point gets: after a touch `mc_probe_cycle()` refuses
  to start while the probe input is still triggered (`Alarm_ProbeFailInitial`), and after a miss
  it is what lifts the tip off the run's floor before the traverse.
- **`dev=` now measures against the run's measured reference (`hm_ref_mz`)**, not the operator's
  Z0 - the same number the floor is derived from, so a per-point `dev=` and the `ref mz=` line
  above it are directly comparable. Display only; no motion reads it.
- **The reference retract follows a MISS too** (found in review as B1). The retract used to sit
  inside the success branch, so a failed reference left the head at the run's floor -
  `HEIGHTMAP_PROBE_DEPTH_MM` *below* the touch, i.e. under the surface. The traverse then ran at
  that depth, and the first grid point's target `max(start - travel, floor)` came out equal to its
  own start: no motion, an immediate no-contact, and the run aborted over exactly the bare patch
  D1 promises will never fail one. The retract is now unconditional -
  `hm_move_up(PCB_CLEARANCE_MM, 300.0f)` after every reference attempt - which is a retract AFTER a
  probe, not the "pre-lift before a search" row 2 removed, and it leaves the first point 2 mm of
  clearance to search through. Guard NG4 pins it (a retract gated on the outcome fails it).
- **The grid-start window** tightened from `-0.5 .. +6` to `0 .. +6` mm above Z0
  (`hm_z_window_ok()`): a run may not start below the surface. The abort message and the
  page's heightmap step state the same numbers (guards NG13/NG14).

## Recorded, not fixed (card `bugfix-heightmap-probe-shipped`)

Six things the tree makes visible that this card deliberately did **not** change. Recorded
here so the next reader does not have to rediscover them; most change a target value or a number
the machine acts on, which is out of scope for a "no motion change" card (R6 is the exception: it
records one instance fixed here and one still open).

- **R1 - the clearance number used to exist three times.** `UI_CLEARANCE_MM`
  (`ui_seq_plan.h`), a `PCB_RETRACT_MM` in this plugin's own `#ifndef` block, and a page
  literal in `main/index.html` - each with a comment telling the next reader to keep it equal
  by hand; the tests baked it in twice more. It is one number now (`PCB_CLEARANCE_MM`,
  `main/motion_defaults.h`), reported as `clearance_mm` on `/api/poll` so the page can no
  longer hold a second copy. What made it dangerous was not the drift itself but that the
  page's number becomes the **stored origin Z** (`WIZ.wosZ` -> `wcsSave()`), which
  Return-to-WCS restores.
- **R2 - the dead probe helpers, with a green test.** `hm_probe_target_machine()` and
  `hm_clearance_machine()` (`heightmap_probe.h`) were called only by
  `tests/test_heightmap_probe.c`, which therefore certified the policy "the start position
  does not move the floor" while the firmware probed `start_m - HEIGHTMAP_PROBE_TRAVEL_MM`.
  Both helpers and those test sections are deleted; the suite no longer asserts anything
  about the probe floor (rows 5 and 6 are open, and their card adds its own helper and test).
- **R4 - what `wcsSave()` stores after a probe is surface + 2 x clearance.**
  `main/index.html:3350` sets `WIZ.wosZ = after.mz + PCB_CLEARANCE_MM`, and `:1881`/`:1953`
  store that as the origin Z. After `probe.z` the machine Z **is** already surface +
  clearance (the sequence retracts it), so the stored origin comes out one clearance too high
  - `surface + 2 x clearance`. Whether that is intended is not adjudicated here (it would
  change a stored origin that Return-to-WCS acts on); the row is recorded so the decision is
  made on purpose rather than by inheriting it.
- **R5 - `scripts/test_wizard_flow.mjs` carries two copies of the walkthrough.** Lines ~452-964
  are inside `if (LIVE)`, so they never run offline (`process.exit(0)` closes the run there),
  and the offline path from ~966 re-walks the same pages with newer assertions. About 500 lines
  of duplicated suite: an edit to one half does not reach the other, which is exactly how the
  live half kept asserting `retracted 1 mm` while the page rendered 2. The offline half is the
  CI path; the live half is only reachable with `--live <url>`. Deduplicating it is a card of
  its own - it changes no product code, but it decides which assertions are the real ones.
- **R6 - a step message written before the step repaints itself is destroyed.** `wizProbeZ()`
  wrote "Z zeroed at the surface, retracted N mm." and then called `wizRender()`, and the render
  re-creates the probe card including `#wizprobemsg` (`main/index.html`) - the text lived for
  one line, so row 1's "the page states the same retract" half was arithmetic-only. **Fixed
  here** in the one place this card owns: render first, write after, and the walkthrough case
  now reads `#wizprobemsg` after `wizProbeZ()` returns instead of capturing the string on the
  way through. **Not audited page-wide:** `wizZero()` has the identical pattern - it sets
  `#wizzeromsg` ("X0 Y0 set at this corner." / "Z0 set at the surface.") and then calls
  `wizRender()`, which rebuilds `#wizzeromsg` the same way, so the X/Y and Z zero
  confirmations are unreadable too. It is the same one-line fix, but it needs its own assertion
  to be worth anything (nothing in the suite reads that element), and it is not row 1.

## To do - status after the probe-safety card (rows 5, 6, 9, 10 + R3)

- [ ] **One helper**: `hm_move(x, y, z, rapid, feed)` with `NAN` = keep; delete `hm_move_up`
      and the inline copies. Convert each argument once, in the helper. **Still open** - this
      card moved both helpers onto `sys.position` but kept two functions.
- [x] **`hm_probe_z`**: no offset, no X/Y, target `max(current - travel, floor)`. DONE, both
      halves: the target comes from `hm_probe_target()` (machine for every axis, Z clamped) and
      `gc_get_offset` has no call site left in the function (guard NG1).
- [x] **Guard**: floor = `hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM`, latched from a MEASURED touch
      at the start of every run and never re-read from `gc_get_offset()`; it is the clamp on the
      target, and `hm_move_to`/`hm_move_up` clamp a supplied Z to it as well (NG2/NG7/NG8).
- [x] **Log** each helper call as `move x=… y=… z=keep → machine mz=…` (the log is the target
      that was sent). The ring is `main/hm_ring.c`; `tests/test_source_invariants.sh` pins which
      fields are machine Z, and the run now logs its reference line
      `ref mz= travel= floor= depth=` before anything moves (NG6).
- [x] **Host tests**: `tests/test_heightmap_frames.c` asserts the probe target array (X/Y ==
      machine X/Y with non-zero offsets, Z clamped) and `tests/test_heightmap_probe.c` asserts
      the floor arithmetic, the `-0.5` refusal and the 25-start sweep. The call sites are pinned
      by NG1-NG14, so a helper nobody calls can no longer look proven (R2's lesson).
- [ ] **Stop reading `gc_state.position`** anywhere in the plugin. Both motion helpers and
      `hm_probe_z` are done (`gc_sync_position()` after the machine moves); ONE read is left,
      recorded below.
- [ ] **Review rule**: no position arithmetic outside `to_machine()`; every new motion helper
      ships with a host test that uses an offset ≠ 0.

## Open items recorded by the probe-safety card (not fixed here)

- **The grid origin is still read from the parser cache.** With no area from the UI,
  `hm_start_probe()` derives the grid's work origin as
  `gc_state.position[X/Y] - gc_get_offset(X/Y)` - the same "parser cache as a position source"
  class as R3/row 8, and it decides the map's `x0`/`y0`. It is not in the design's D7 table and
  changing it changes the map's frame, so it stays. It is only correct because the plugin now
  syncs the parser after every move it makes; a `-DHEIGHTMAP...` caller that queues moves
  outside the plugin would see the old value.
- **A FRESH run is one probe longer; a resume now pays nothing.** The reference touch and its
  retract still happen before any traverse when a map is started from scratch (one probe,
  seconds, plus a 2 mm retract). A resume reuses the first point the failed attempt already
  measured (`hm_set_reference(live->machine_z[0][0])`): a work-zero change discards the map, so a
  surviving map describes this same surface and a second probe would be the same measurement
  twice. The only cost left is on a fresh run, and it buys a measured floor before the first
  traverse - keep it. (Bench question regardless: test plan P16 is NOT RUN.)
- **A bare board under the head costs one extra point.** When the reference probe (head X/Y) and
  the first grid point both miss, the run aborts with `HM: no contact at the reference point -
  check the clip, jog lower and retry`: nothing is measured, and the head is 2 mm clear of the
  first point because the retract now follows a miss too. Whether the first grid point is the
  right fallback (rather than, say, the grid centre) is a bench judgement - recorded, not
  changed.
- **The page still writes the retract as `retracts 2 mm`** in the probe guidance instead of
  templating `PCB_CLEARANCE_MM` (test plan section 7). It happens to equal the constant today;
  the guard pins the two numbers that matter (the window and `window - 1`), not this one.
- **Two-stage fast/slow descent** for the UI probe: still rejected by D5 as a future option, not
  implemented.
