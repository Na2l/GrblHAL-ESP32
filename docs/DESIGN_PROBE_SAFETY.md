# Design: probe descent safety (FIXBUG rows 5, 6, 9, 10 + R3 + the UI probe window)

Card: `probe-safety-design`. Reviewers: `probe-safety-design-review`, `probe-safety-test-plan`.
Builder: `probe-safety-build`.

Scope is the six requirements on the card. Nothing here touches compensation, the map format,
the resume-by-count semantics, or the frame helpers that card `bugfix-heightmap-probe-shipped`
settled (`hm_machine_now`/`hm_work_to_machine`, `tests/test_heightmap_frames.c`, the 10 guards).

The failure this fixes is one line of arithmetic with two jobs:

```
retract after a point : machine = surface + PCB_CLEARANCE_MM          (2.0)
search from there     : target  = start  - HEIGHTMAP_PROBE_TRAVEL_MM  (3.0)
                      :         = surface - 1.0      → 1 mm into the board, on every miss
```

---

## D1. One measured reference per run: `hm_ref_mz`

Today the only "surface" the plugin knows is `hm_surface_machine = gc_get_offset(Z_AXIS)`
(`heightmap_plugin.c:573`) - an offset, latched at run start, that a stale `G10` poisons.

**Decision: every run starts with one probe at the head's current X/Y, before any traverse, and
that touch is the run's reference.**

- It is a real touch: `hm_ref_mz = sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm`
  - the same quantity every grid point returns.
- It moves nothing in X/Y (the head is where the operator put it, and the wizard's step 4 moves it
  to the probe area centre), and it descends at most `HEIGHTMAP_PROBE_TRAVEL_MM` from a height the
  preconditions already bound.
- **No contact at the reference point is not fatal to the run** - the head may simply be over a gap
  between traces, which is normal on a real PCB. The reference is then taken from the FIRST GRID
  POINT: traverse there (as today), probe it with the bootstrap floor below, and latch `hm_ref_mz`
  from that touch. Only if that first point also misses does the run abort, with the operator text
  `HM: no contact at the reference point - check the clip, jog lower and retry` (the test plan pins
  this string; the machine-side `why` may keep the shorter phrase "no contact at the reference
  point", which lands in the run log and the failure summary). A run never proceeds without a
  measured reference, and a bare patch under the head never fails one.
- **The reference touch must be followed by a retract** (v4, found by the build). `mc_probe_cycle()`
  refuses to start while the probe input is still triggered - `Alarm_ProbeFailInitial`
  (`main/grbl/motion_control.c:1047`) - and a tip resting on the copper IS a triggered probe, so
  without a retract the very next probe (the fallback point, or grid point 1) cannot begin. Use the
  same `hm_move_up(PCB_CLEARANCE_MM, 300.0f)` every grid point gets after its touch. The retract
  happens after a TOUCH, never before a search, so D5's pinned property is untouched.
- Resume: the reference comes from the **first point the failed attempt already measured**
  (`hm_set_reference(live->machine_z[0][0])`), not from a second probe (v5). A work-zero change
  discards the map (`hm_on_wco_changed`), so a surviving map describes this same surface and
  re-probing it would be the same measurement twice; the resume therefore costs no motion at all.
  A fresh run still probes once - that is the only run that pays the extra probe + retract.
- It makes the floor a measurement within one touch of every point, with no dependence on the work
  offset at all.

**`hm_ref_mz` is not `heightmap.ref_z`**, and the design keeps them apart on purpose: `ref_z`
(`main/heightmap.c:128`) is the map's zero - the machine Z of the CENTRE grid point, set only when
the map completes, and what `heightmap_offset()` measures compensation against. `hm_ref_mz` is the
run's SAFETY reference for clamping descents. They agree within a PCB's deviation, but the code must
not conflate them: a safety limit that waits for `complete()` does not exist while the run is
dangerous.

The log gets one line, before anything moves: `ref mz=%.3f travel=%.2f floor=%.3f depth=%.2f`.

**Bootstrap floor for the reference probe itself** (it exists before the first touch): the
operator's Z0, `gc_get_offset(Z_AXIS) - HEIGHTMAP_PROBE_DEPTH_MM`. That is a measurement too - Z0
is where they probed - and its slop is the precondition window, which this design tightens from
`-0.5 .. +6` to `0 .. +6` mm: **a run may not start below Z0** (`hm_z_window_ok()`,
`main/heightmap_probe.h`, called from `heightmap_plugin.c:524`). Starting below the surface means probing from inside the material, which
is not a legitimate starting point.

The bootstrap floor's real bound, stated because the obvious claim is too strong: it is
`min(travel, depth + |Z0 error|)`, and the `max()` in D2 is what makes a Z0 error harmless in both
directions. Z0 too HIGH puts the floor above the true surface and the probe false-misses (safe). Z0
too LOW does not deepen the descent either, because the start-relative reach still bounds it at
`HEIGHTMAP_PROBE_TRAVEL_MM` (3 mm). So the reference probe's worst case is 3 mm under the truth -
today's number, not a new one - and after one touch the floor is exactly `depth` below a measured
surface. That asymmetry is why the clamp is `max()` and not "Z0 + depth".

## D2. Two numbers with two jobs: reach and floor

| name | value | job | defined in |
|---|---|---|---|
| `HEIGHTMAP_PROBE_TRAVEL_MM` | 3.0 | how far below the START a search may run (a reach) | `heightmap_plugin.c` |
| `HEIGHTMAP_PROBE_DEPTH_MM` | 0.2 | how far below the REFERENCE a target may ever be (a floor) - currently defined and unused | `heightmap_plugin.c:62` |

```
floor_mz  = hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM
target_mz = max(start_mz - HEIGHTMAP_PROBE_TRAVEL_MM, floor_mz)
```

**Each constant gets its own `#ifndef`** (v3, after the plan's F2). Today both live inside one
`#ifndef HEIGHTMAP_PROBE_TRAVEL_MM` block (`heightmap_plugin.c:53-63`), so a build that sets the
travel with `-D` - the entire reason that guard exists - leaves the depth undeclared. The safety
number must not be disabled by the reach's guard.

The clamp is on the target handed to `mc_probe_cycle()` - not a check after the fact. Because the
two numbers no longer multiply, editing the travel cannot change penetration, and editing the depth
cannot shorten the search. What a no-contact probe does at every start height the conditions allow
(reference at surface = 0, so `start_mz` is a work height):

| start (work Z) | start − travel | floor | target | a miss stops |
|---|---|---|---|---|
| +6.0 (window max) | +3.0 | −0.2 | +3.0 | 3 mm ABOVE the surface (in the air) |
| +2.0 (standard clearance) | −1.0 | −0.2 | −0.2 | 0.2 mm below - a scratch |
| +0.5 | −2.5 | −0.2 | −0.2 | 0.2 mm below |
| 0.0 (at the surface) | −3.0 | −0.2 | −0.2 | 0.2 mm below |
| −0.5 | — | — | — | **refused** by `hm_z_window_ok()` (D1) |

Row 6's second half is covered by the same table: a low point still gets 0.2 mm of travel below the
reference, and a point that finds nothing stops there and reports instead of diving.

Pure helpers, in `main/heightmap_probe.h`, so the arithmetic is host-testable and there is one
spelling of it:

```c
static inline float hm_probe_floor (float ref_mz, float depth);                       /* ref - depth */
static inline float hm_probe_target_clamped (float start_mz, float travel, float floor_mz); /* max(...) */
```

## D3. Row 9 - the probe is a Z move

`hm_probe_z` today copies `gc_state.position` (machine) and adds the work offset to **every** axis
(`heightmap_plugin.c:279`), so `mc_probe_cycle()`'s axis mask (`main/grbl/motion_control.c:1017`)
includes X and Y and the head is dragged by the offset while probing.

**The composition lives in the header, not in the test** (v3, after the test plan's F1). D8's
original wording - "the probe composition with offsets != 0" in `tests/test_heightmap_frames.c` -
would have had the test recompose `hm_machine_now()` + `hm_probe_target_clamped()` itself, which
certifies the test's arithmetic and nothing the firmware runs; that is exactly the failure
`docs/FIXBUG.md` R2 records. So the header gains a third helper and the plugin calls it:

```c
/* machine position for every axis, only Z clamped: max(start - travel, floor) */
static inline void hm_probe_target (float *out, const int32_t *pos, const float *steps,
                                    unsigned n, float travel, float floor_mz);
```

New body of `hm_probe_z`, in order:

1. `hm_probe_target(target, sys.position, spm, N_AXIS, HEIGHTMAP_PROBE_TRAVEL_MM, floor_mz)` - the
   machine position, no offsets, only Z moved (and clamped).
2. `mc_probe_cycle(target, ...)`.
3. On success `gc_sync_position()` and read `sys.probe_position[Z]/steps`.

The host test asserts the array this helper returns, with non-zero offsets; a guard pins that
`hm_probe_z` calls it once, passes no offset to it, and hands that same array to `mc_probe_cycle()`.

**Every probe the plugin issues is G38.3 semantics - a miss is information, not `ALARM:5`** (v4,
found by the build). The old code passed `flags = {0}` to `mc_probe_cycle()`, i.e. G38.2, and
`main/grbl/motion_control.c:1082` sets `Alarm_ProbeFailContact` on no contact when
`probe_is_no_error` is clear. A miss between traces therefore LOCKED the machine mid-grid, which is
row 3's bug on the path row 3 never covered, and it makes row 11's "keep the points and resume"
unreachable - you cannot resume from an Alarm. So `probe_is_no_error` is set for the reference
probe AND for every grid point; there is no call site in this run that wants G38.2 semantics.
Record it in FIXBUG.md (row 3 gains the grid path, or a new row if the reviewer prefers).

X and Y in the target array are then identical to the current machine position, so the core's axis
mask contains the Z bit only. **No `gc_get_offset()` call remains anywhere in `hm_probe_z`** - the
source guard counts `gc_get_offset(` in the CODE of `hm_probe_z` (from `static bool hm_probe_z`
to its closing brace) and requires 0. It must ignore comments: the function carries a comment that
names `gc_get_offset` at `heightmap_plugin.c:284`, so a naive grep would either never pass or force
rewriting the history out of the file.

`gc_sync_position()` after the probe replaces the old `memcpy(gc_state.position, work, ...)`: the
parser cache is a machine position, and after a probe the machine has moved.

## D4. Row 10 + R3 - the guard goes where the descending happens

The existing guard (`heightmap_plugin.c:184`) is gated on `rapid && !isnan(z)`; both grid traverses
pass `NAN` (`:586`, `:598`), the descent goes straight to `mc_probe_cycle()`, and the retract uses
`hm_move_up()` (`:232`) which has no guard at all. It cannot fire.

- The probe descent is now guarded by construction: the clamp in D2 *is* the guard, applied to the
  only array the probe uses. `hm_surface_machine` stops being a guard input; it is renamed
  `hm_zero_mz` and kept for the bootstrap floor and the log only.
- `hm_move_to` keeps a Z rule for future callers: if a non-`NAN` Z is supplied it is clamped to
  `>= floor_mz`, and a clamp is logged (`hm_log("move ... clamped to floor")`). The unreachable
  `rapid && !isnan(z)` branch is deleted, not left as decoration - the clamp replaces it and is
  reachable by any future Z-carrying caller.
- **R3**: `hm_move_up` seeds its target from `gc_state.position` (`:238`) - the parser's position,
  which nothing syncs after a probe. It gets the same treatment as `hm_move_to`: kept axes from
  `hm_machine_now(...)/sys.position`, only Z changed, and since its argument is a positive lift it
  cannot descend; the design nonetheless states the invariant `mm >= 0` and clamps a negative
  argument to the floor rather than trusting the caller.

## D5. The UI probe: bound the no-contact travel

`ui_seq_plan.c:77` emits one `G91 G38.3 Z-<UI_PROBE_SEARCH_MM>` with 20 mm
(`ui_seq_plan.h:22`). With the clip off, a probe that finds nothing cuts the full 20 mm at
50 mm/min - 24 s into the work. The same defect class as row 6, one shot instead of 25.

**Decision: `UI_PROBE_SEARCH_MM` 20.0 -> 6.0**, one line, one number, still used for both the
search and the return, so the head still goes back exactly where it started.

Why 6, arithmetic written out because the first draft's "plus one clearance" did not add up: the
page will tell the operator to jog to <= 5 mm above the surface, the window has to cover that gap,
and Z0 can be ~0.2 mm off on a warped board, so 5 + 0.2 = 5.2 mm is the requirement; 6 leaves 0.8 mm
of margin and a full miss is 7 s of slow travel instead of 24. **The guidance and the window are a
pair**: if the guidance moves past 5 mm the window must move with it, and the test plan pins the
pair so they cannot drift apart the way the retract number once did.

The four properties card `bugfix-heightmap-probe-shipped` pinned are preserved, and each is named
in the test plan: (1) nothing moves before the search - the search is still the sequence's first
motion; (2) a miss is not `ALARM:5` - `G38.3` unchanged; (3) the target is relative and assumes no
Z0 - `G91` unchanged; (4) the head returns by the same window - step 3 unchanged.

Ripples the build must carry (all named here so none is discovered late):

- `main/index.html:3273-3274`: "jog to <= 20 mm" -> "<= 5 mm", "searches down (up to 20 mm)" ->
  "(up to 6 mm)".
- `main/heightmap_plugin.c:525`: the abort text says "bring Z within 6 mm above the surface (Z0)" and
  never mentions the lower bound, which today is 0.5 mm below, so it under-promises; after this card
  it states both bounds. The heightmap step's page guidance carries no start bound at all (v3
  correction: D9 claimed it did), so it gains one sentence with the same numbers, and a guard
  computes both from `hm_z_window_ok()`'s bounds so text and code cannot drift.
- `tests/test_ui_seq.c:122` (`G91 G0 Z20.000`, the miss return) is the third literal site.
- `scripts/lib/mock-controller.mjs`'s PARSER (`:100-110`) matches `G38.2` only: changing the emitter
  to `G38.3` without the regex makes a probe line fall through and the sweep goes green having
  modelled no probe at all. Both halves move together.
- `scripts/test_wizard_flow.mjs:81` pushes `G10 L20 P1 Z0` unconditionally (it needs the
  `probe_found` gate of `ui_seq_plan.c:85`), and `:214-219` fills the retract placeholder with a
  `G53` clearance move where the firmware returns the head with `G91 G0 Z<window> F300`.
- `docs/UI_COMMANDS.md` is generated by the page sweep (its Probe Z row must end up `G38.3` with the
  6 mm window); `docs/FLOWS.md:55` carries the old line as prose.
- `tests/test_ui_seq.c:104,110` assert the literal `Z-20.000`; they must assert the formatted
  `UI_PROBE_SEARCH_MM` instead of a number, so the test follows the constant.
- `tests/test_heightmap_probe.c:19-22` is the other precondition ripple: with the lower bound moving
  from -0.5 to 0.0, "0 mm is allowed" and "-2 mm is refused" still hold, but nothing yet asserts
  that -0.5 is now REFUSED. That case is added, or the bound change ships untested.
- `scripts/test_wizard_flow.mjs:79` (the mock) emits `G91 G38.3 Z-20.000` by hand; it must emit the
  same window from one constant, and (F4 from the previous round) stop emitting `G38.2` in
  `scripts/lib/mock-controller.mjs:49`.
- `scripts/test_wizard_flow.mjs:1873` ("copper deeper than the 20 mm search window") still works:
  no contact either way.

Rejected for now: a two-stage fast/slow descent. It doubles the sequence steps, the failure modes
and the operator-facing text for a benefit the bound already delivers; recorded as a future option.

## D6. What does not change

Compensation (`hm_mc_line`), the map format and `/api/heightmap` JSON, `heightmap.c`'s
`ref_z` (= the centre grid point, set on `heightmap_complete()`), the resume-by-count semantics, the
preconditions other than the window's lower bound, and every frame helper and guard from the
previous card. No pre-lift, no absolute clearance move, no `G90` before the search.

## D7. The offset-target hunt (required by the card)

Every place in the tree that builds a target from `gc_get_offset()`, and the verdict:

| place | what it does | verdict |
|---|---|---|
| `heightmap_plugin.c` `hm_move_to` | adds the offset once per supplied argument | **the one legitimate place**; covered by `tests/test_heightmap_frames.c` |
| `hm_move_up` | adds none (relative), but reads `gc_state.position` | fixed here (R3) |
| `hm_probe_z` | adds the offset to every axis | **fixed here** (D3) |
| `heightmap_plugin_load_text` | file deviations + `gc_get_offset(Z)` -> machine Z stored in the map | accepted: single addition, at load, in the same frame the map stores; noted in FIXBUG |
| `hm_report_status` | `machine_z - wco_z` for display | accepted: display only |
| `hm_mc_line` | `target - offset` to look up the map's work x/y | accepted: machine -> work, the correct direction |
| `ui_seq_plan.c:41` `clearance_machine` | `wco_z + PCB_CLEARANCE_MM` for a `G53` move | accepted: one addition, host-tested (`tests/test_ui_seq.c:143`), cannot double-convert |

Nothing else in `main/` builds a motion target. The class is now: one conversion in `hm_move_to`,
one in `clearance_machine`, and neither can be reached twice.

## D8. How each requirement is proven

| req | proof |
|---|---|
| D1 reference | guard: `hm_ref_mz` is assigned from `sys.probe_position` and the floor expression names `hm_ref_mz`, not `gc_get_offset`; host: `hm_probe_floor()`; the abort message on a failed reference is a source guard on the early-return path |
| D2 floor/reach | host (`tests/test_heightmap_probe.c`): the five-row table, including `+6` (no clamp, target above the surface) and `-0.5` (refused by the window); a case that fails if the clamp is removed (`start +2` -> `-1.0`) |
| D3 X/Y | host (`tests/test_heightmap_frames.c`): `hm_probe_target()` with offsets ≠ 0 - X/Y equal the machine position, Z clamped; guard: `hm_probe_z` calls it once, hands it no offset, passes that array to `mc_probe_cycle`, `gc_get_offset` count 0 in its code |
| D4/R3 guard | host: `hm_probe_target_clamped` fires at the floor; guard: no `rapid && !isnan` branch, `hm_move_up` uses `sys.position`; a case that puts the target 1 mm under the floor and requires the clamp to bite |
| D5 UI window | host (`tests/test_ui_seq.c`): the search line carries the formatted `UI_PROBE_SEARCH_MM`; browser: the wizard's miss case still returns the head and does not alarm; bench: NOT RUN |
| D6 no drift | the 10 existing guards, `scripts/test_all.sh`, and `tests/test_heightmap_frames.c` unchanged |

## D9. Risks and how the design contains them

- **A too-tight floor causes false misses** (row 6's other half: "missed on every low point"). The
  floor is 0.2 mm below a measured touch, and a PCB deviates ~0.1 mm; a false miss aborts with the
  point named and the points kept, so the operator resumes rather than re-probing from scratch.
- **A reference probe adds a failure point** before any work is done - which is the cheap place to
  fail, and it fails with a message rather than a buried bit.
- **Tightening the window to `0 .. +6`** refuses a run that starts below Z0. That is a behaviour
  change for the operator: it is named in the page's guidance and in the abort message.
- **Resume re-probes the reference**: one probe per attempt, and the only correct option if the
  surface was re-zeroed in between.

## D10. Work order for the build

1. `hm_probe_floor()` / `hm_probe_target_clamped()` in `heightmap_probe.h` + host cases (D2).
2. `hm_probe_z`: machine-only target, clamp, `gc_sync_position()` (D3).
3. Reference probe + `hm_ref_mz` + the abort path + the window's lower bound (D1).
4. `hm_move_to`'s Z clamp, delete the dead branch, `hm_move_up` from `sys.position` (D4, R3).
5. `UI_PROBE_SEARCH_MM` 20 -> 6, the page text, the three test/mocks sites (D5).
6. Guards in `tests/test_source_invariants.sh` (D8), then `docs/FIXBUG.md` states for rows 5, 6, 9,
   10 and R3.
