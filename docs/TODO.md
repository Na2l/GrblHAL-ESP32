# TODO — PCB job runner and the missing machine side

Status snapshot (2026-11-28). The wizard's *preparation* half is real (home, zero XY,
probe Z, heightmap probe + live map). The *job* half is not: nothing streams a file,
there is no tool-change/park, and the heightmap is not applied to motion.

Written to be reviewed, not started. Nothing here is implemented.

---

## 0. Decisions to confirm before writing code

| question | proposal | why |
|---|---|---|
| One route or several? | `POST /api/job?path=/<project>/<file>` (start), `DELETE /api/job` (stop), `POST /api/job?action=pause\|resume`, and job fields inside `/api/poll` | one streamer, one state, no second mechanism to keep in sync |
| Tool change: plugin or core? | **core**: M6 + `settings.tool_change.mode = Manual` + parking; the UI shows the dialog on `state == "Tool change"` and resumes with `0x7E` | grblHAL already has `STATE_TOOL_CHANGE`, `gc_tool_changed()` and parking. A plugin would duplicate it and lose the planner/state integration |
| What is a "phase"? | a file + its own Z zero + its own tool prompt: `top.nc`, `bottom.nc`, `align.nc`, `drills.nc`, `profile.nc`, `flatten.nc` | each changes the tool, so each needs its own surface |
| Heightmap compensation | **not** a flag flip — see §3 | enabling it as-is panicked the board |

---

## 1. Job runner (blocks everything else)

- [ ] Add to `ui.c`: open the file through `fs_stream`/`stream_file`, feed with flow
      control, and keep `job.state` (`idle|running|paused|error|done`), `job.line`,
      `job.total`, `job.file`.
- [ ] `POST /api/job?path=...` — start; refuse unless `state_get() == IDLE`, homed,
      and the file exists; answer `409` with the reason otherwise.
- [ ] `POST /api/job?action=pause` → feed hold (0x21); `...resume` → cycle start (0x7E);
      `DELETE /api/job` → soft reset (0x18) and report the last line.
- [ ] `/api/poll` gains `job` (name, line, total, state, last error).
- [ ] UI Run/Drills/Profile/Flatten steps: progress bar, pause/resume/stop, and the
      file name on screen.
- [ ] On completion or abort: retract Z, `G90 G53 G0 X.. Y..` to the park position.
- [ ] Errors: report the failing line number and the controller's `error:N`, not "failed".

**Acceptance:** a 200-line test file runs to the end unattended; pause holds within a
block; stop ends in Idle without an alarm; the line counter matches the file.

---

## 2. Park position and tool change

- [ ] A park position (X, Y, Z) stored in NVS, defaults e.g. `X0 Y0 Z+20`, with a
      "park now" action in the UI.
- [ ] Enable grblHAL parking (`settings.parking`) and `tool_change.mode = Manual`
      (`$341`), so `M6` parks, raises Z and enters `STATE_TOOL_CHANGE`.
- [ ] UI: on `state == "Tool change"`, show a modal ("fit the isolation bit, then
      press OK"); OK sends `0x7E`; Cancel stops and aborts the phase.
- [ ] The wizard's "Change bit" step before every phase: park → prompt → (optionally)
      probe Z → continue.
- [ ] Verify what `0x7E` does in this build when the machine is parked (it resumes the
      tool-change state, it does not start motion on its own).

**Acceptance:** M6 from the console parks and waits; the dialog appears; OK resumes and
nothing moves until then; Cancel leaves the machine parked and idle.

---

## 3. Heightmap compensation (currently decorative)

`CUTTER_COMP_ENABLE` is 0 (`main/my_machine.h:89`). **Do not simply flip it to 1:**
that was done on 2026-11-26 and every parsed command panicked (`reset_reason 4`) because
enabling the core's `mc_line` indirection also pulls in the tool-table path, and with no
tool configured the parser dereferences a NULL tool entry.

Options, cheapest first:

- [ ] **A. Tool table:** configure at least one tool (`N_TOOLS`/settings) so the cutter
      compensation path has a valid entry, then enable `CUTTER_COMP_ENABLE` and verify
      with one POSTed command before anything else (the panic test).
- [ ] **B. Own hook:** leave the flag off and patch the two `mc_line()` call sites in
      `gcode.c` (G0/G1) to call a weak hook — needs a submodule patch like the existing
      three, but no tool table and no cutter compensation code in the build.
- [ ] Whichever is chosen: apply `heightmap_offset(x, y, wco_z)` to Z, fail closed when
      the map is invalid, and **test it on the machine with the spindle off** (air cut)
      before any real job.

**Acceptance:** with a probed map, a `G1 Z-0.1` move at a point 0.2 mm higher than Z0
commands `Z-0.3`; with the map invalid the controller refuses instead of cutting.

---

## 4. Per-phase flow (what the wizard does around the runner)

For each phase: **park → prompt for the bit → jog → probe Z → zero Z → retract (1–3 mm)
→ "ready / start spindle" → run the file → park**.

- [ ] Top: heightmap (probe? / skip) → change bit → run `top.nc`.
- [ ] Alignment drills (double-sided only, new): `align.nc` before the flip.
- [ ] Flip: ask, re-zero at the mirrored corner (currently prose), heightmap again.
- [ ] Bottom: change bit → heightmap → run `bottom.nc`.
- [ ] Drills: change bit → probe Z → run `drills.nc`.
- [ ] Profile: change bit → probe Z → run `profile.nc`.
- [ ] Flatten: real job from `flatten.nc` (currently Skip-only).

## 5. Done page

- [ ] Wait for Idle, retract and park, show "PCB JOB finished", signal (buzzer tune —
      there is no LCD on this board), and return to Welcome.

---

## 6. Tests to add with each item

- [ ] Host: the job state machine (start/pause/stop/error transitions) against a fake
      file reader — no grbl, no hardware.
- [ ] UI: mocked `/api/job` — progress, pause/resume, stop, error line display.
- [ ] On the board, in this order: `M6` parking → dialog → resume; a 10-line dry file
      with Z well above the work; then a real phase.

## 7. Not in this list (decided earlier, recorded so it is not re-litigated)

- No `bottom.nc` for single-sided boards → the Flip step is skipped.
- Steps after Heightmap: Run → (Flip → Heightmap → Run) → Drills → Profile.
- The `flip Y` view mirror was removed deliberately (`e47e005`).
