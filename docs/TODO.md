# TODO — PCB job runner and the missing machine side

## Design rules (non-negotiable, apply to every item below)

**Keep one design language.** The UI has an established shape - cards, `h3` headers,
the shared footer (`Cancel` / `Skip` / `Back` / action), the same CSS tokens, the same
"small muted" hints, the same canvas painters. New pages and dialogs reuse it; no new
ad-hoc styles, no second way to do the same thing.

**Use templates for UI.** Every page is a template function plus a render function, the
way the existing steps are (`tpl-*`, `wizXxxStep()`, `paintLayers()`,
`browserMarkup()`). No HTML built inside event handlers, no duplicated markup between
the wizard and the Files page - share the function instead. A canvas painter is a pure
function of its data: feed it a state object, do not read globals inside it.

**Keep it clean.** No dead buttons (the `Start job` lesson: a button that does not do
what it says is a bug), no duplicated blocks (the trace code was pasted twice once
already), no commented-out code left behind, no magic numbers without a named constant
and a comment. Labels must tell the truth: if it says "Change bit", the bit changes.

**One dialog, never the browser's.** `alert()`, `confirm()` and `prompt()` are banned in
`main/index.html`: they cannot be styled, they ignore the design, they queue behind each
other and they cannot show the machine state. Everything goes through the one sheet -
`dialogAlert(body, title)`, `dialogConfirm(body, title, okLabel)` and
`dialogChoose({title, body, options})` - and the HALT control lives in the halt dialog,
not in a page. The walkthrough installs a `page.on('dialog')` trap and fails if the
browser is ever asked to show one.

**There is ONE clearance and it is a floor, not a raise.** `ensureClear()` keeps the head
`PCB_RETRACT_MM` (2 mm) above the surface this side was probed on, and does **nothing** when
it is already there. Two numbers is what made the machine climb: the probe retracted 1 mm
and the heightmap step then lifted to *its* 5 mm, so every page pressed the head further up
(and a 5 mm lift before probing is why Probe Z then found no contact - `ALARM:5`).
The target is a `G53` machine coordinate computed from the machine Z just read and clamped
to the Z home, never `G90 G0 Z5`: with no work zero (a reset, an unlock, the other side of
the board) that is an absolute machine move through the top switch. With no probed surface
and no saved origin there is nothing to measure against, so Z is left alone.
Nothing moves before a probe - not Z (no "approach" lift) and not X/Y either.

**Review the code you generate before claiming anything.**
- read the diff you just wrote - every line, as if reviewing someone else's patch;
- run the host checks (`tests/run_host_tests.sh`), the UI walkthrough
  (`scripts/test_wizard_flow.mjs`, 100+ checks) and the live heightmap check
  (`scripts/test_heightmap_live.mjs`, offline: the matrix must fill in while the
  probe is still running) - they exist to be run *before* the firmware is flashed,
  not after a bug report;
- grep for the failure modes already seen: identifiers deleted but still referenced
  (`k is not defined`), work/machine frames mixed, values read from a stale parser cache,
  API fields produced but never consumed;
- firmware: work vs machine coordinates stated in the comment, units in the name,
  bounded moves, fail closed on an invalid map or unknown tool;
- never write "fixed" without saying what was verified and how (console line, log line,
  test name). If it was not verified on the machine, say so.

**Keep the documents current.** When behaviour changes, the page order, the flow and this
document change in the same commit.

---

Status snapshot (2026-11-28). Both halves exist now:

- **preparation**: home, change bit (lifts Z itself), set WCS, probe Z0, flatten page,
  heightmap (probes the centre as Z0, then the grid, live);
- **job**: the SD plugin streams the file (`$F=`), the UI starts/pauses/resumes/stops it,
  reports `line/total/percent` and the parser's `error:N`, parks afterwards, and the
  wizard walks Project -> ... -> Done with a `/wizard.json` session that survives a reload
  and follows a second tablet.

Build facts worth keeping: a tool table in NVS (`N_TOOLS`) moved the driver-settings
block and reset the board's WiFi once, so `N_TOOLS` is 0 and the table is a card file;
a setting defined in `my_machine.h` never reaches `grbl/*.c`; the "NULL tool entry"
diagnosis for the 11-26 panic was wrong (see section 3).

**Not yet verified on the machine** - everything else has a test or a log line behind it:
a real job end to end (section 1 acceptance), `M6` parking -> dialog -> `0xA3` (section 2),
and the section 3 A4 air cut. Those need the machine and a person at it.

---

## 0. Decisions to confirm before writing code

| question | proposal | why |
|---|---|---|
| One route or several? | `POST /api/job?path=/<project>/<file>` (start), `DELETE /api/job` (stop), `POST /api/job?action=pause\|resume`, and job fields inside `/api/poll` | one streamer, one state, no second mechanism to keep in sync |
| Tool change: plugin or core? | **core**: M6 + `settings.tool_change.mode = Manual` + parking; the UI shows the dialog on `state == "Tool change"` and resumes with **`0xA3` (CMD_TOOL_ACK), never `0x7E`** | grblHAL already has `STATE_TOOL_CHANGE`, `gc_tool_changed()` and parking. A plugin would duplicate it and lose the planner/state integration |
| What is a "phase"? | a file + its own Z zero + its own tool prompt: `top.nc`, `bottom.nc`, `align.nc`, `drills.nc`, `profile.nc`, `flatten.nc` | each changes the tool, so each needs its own surface |
| Heightmap compensation | **route A, staged** (turn the core path on one step at a time) — see §3 | the "it panicked, leave it off" note rested on a misdiagnosis; route B is a four-site submodule patch, not the two lines it looks like |

---

## 0b. Implementation order (dependency-driven, not by section number)

The sections below are ordered by topic; this is the order they must be *built* in.
Each stage ends with something testable on the machine, and none of them starts with a
real job.

| # | stage | why it is here | done when |
|---|---|---|---|
| 1 | **Decisions in §0** settled on paper: `0xA3` vs `0x7E`, Manual vs SemiAutomatic, park defaults, whether compensation ships now or later | they change the code shape; deciding late means rewriting the UI twice | the four rows in §0 have an answer, no code |
| 2 | **State exposure** — `/api/poll` reports `tool`, `job` (phase/file/line/total/state) alongside `state` | the dialog, the runner and the session file all read it; nothing else can be built honestly without it | poll carries `tool` + `job` (done 2026-11-28); the `M6` half is still to be seen |
| 3 | **Tool change end-to-end**: park position, parking enabled, `M6` parks, dialog appears, `0xA3` releases, reload re-arms | it is the smallest slice that touches every layer (settings, plugin, firmware byte, UI, state, reload) and it proves the byte | `M6` → dialog → reload → dialog again → OK → state leaves `Tool change`; Cancel leaves it parked |
| 4 | **Heightmap compensation decision executed** (§3 route A or B) and validated with an **air cut** | an air cut on a build where compensation is still compiled out proves nothing; this must precede §1's runner being called "done" | with a probed map, a Z move over a 0.2 mm step commands 0.2 mm lower; with an invalid map it refuses |
| 5 | **Job runner** (§1) + progress in the poll | first thing that actually streams; the phases are meaningless before it | a 200-line file runs unattended, pause/resume, stop ⇒ Idle, line count correct |
| 6 | **Session file** (§2b) + `syncUiToState()` | needs the `job`/`tool` fields from stage 2 and a runner worth resuming | reload / reboot / second tablet mid-phase land on the same page |
| 7 | **Per-phase flow** (§4): top, flip + bottom, drills, profile, flatten, alignment drills | all of it is prompt-chains around stages 3–5 | each phase parks, prompts for its bit, probes, runs, parks |
| 8 | **Done page** (§5) + signal + clearing the session | last by definition | finished state, return to Welcome, clean session file |

Notes on the order:

- **The byte (stage 1/3) comes before any §1 UI work**: if the dialog's OK button sends
  the wrong byte, every later test hangs in `Tool change` and looks like a firmware bug.
- **§3 (compensation) must be settled before an air cut is treated as evidence.** Today
  it is compiled out, so an air cut exercises the runner but not the heightmap; calling
  that "validated" would be the same self-deception as the earlier "fixed" claims.
- **Stage 6 can start in parallel with 5** (it only needs stage 2), but it must not ship
  before there is a runner — a session file that resumes nothing is just a trap.
- **Stage 7 is where the old firmware's flow is reproduced**; do not start it before 3–5
  are stable, or every phase re-implements the same prompts.

## 1. Job runner (blocks everything else)

The streaming itself already exists: the SD plugin runs a file with `$F=<file>`
(`main/sdcard/fs_stream.c`) and reports `name`/`size`/`pos`/`line_number` through
`stream_get_job_info()`. What was missing was exposing it - so no second streamer
was written.

- [x] Streaming + job fields: `sdcard/fs_stream.h` is gated by `FS_STREAM_ENABLE`,
      now a component define, so `ui.c` can read the streamer's job info.
- [x] `POST /api/job?path=...` - start; refuses with a reason unless the path is
      absolute and sane, the machine is Idle, homed, and the file exists. (This API
      answers `{ok:false,msg}` everywhere else, so it does that rather than `409`.)
      Verified live 2026-11-28: `bad path` and `not homed` refused, `/api/poll`
      carries `job`.
- [x] `POST /api/job?action=pause` → `CMD_FEED_HOLD` (0x82); `...resume` →
      `CMD_CYCLE_START` (0x81), or `CMD_TOOL_ACK` (0xA3) while a tool change is
      pending (§2); `DELETE /api/job` → `CMD_RESET` (0x18).
      **Exercise on the machine 2026-11-28**: the runner streams, reports `line 6 of 11`
      and pauses exactly at the `M6` (job state `paused`, 69 %). Three faults came out of it:
      `state_t` is a bitmask (`STATE_CYCLE` = bit 3, `STATE_HOLD` = bit 4,
      `STATE_TOOL_CHANGE` = bit 9) and `ui_status.state` was a `uint8_t`, so a tool change
      truncated to 0 and the UI showed "Idle" over a suspended job - fixed by widening it
      and by having `/api/poll` read live state (the snapshot task runs in the grbl loop,
      which is blocked while the ACK is awaited, so it froze too); the UI also sent realtime
      bytes straight to `protocol_enqueue_realtime_command()`, bypassing the handler the
      suspended stream installs (fixed via `stream_inject_rt`, now a local patch). One run
      Then, with the machine homed and both hooks installed (`tc_hook`, `suspend_fn` in
      `/api/diag`), the tool change engages reliably: `state 512`, `/api/poll` says
      `Tool change`, the job sits at `line 6 of 11` and the instrumented trace reads
      `TC: enter -> retracting -> retracted -> sync -> synced`. Two earlier runs had stayed
      in `STATE_CYCLE` (8) with a pending tool instead; that difference is **not explained**
      yet - with the current build it engaged on both attempts.
      **Release - solved and verified on the machine 2026-11-28.** What actually releases a
      tool change is a **cycle start**: `protocol.c:1043` clears `gc_state.flags.tool_change`
      on `EXEC_CYCLE_START`, then `state_await_toolchanged` restores the stream
      (`hal.stream.suspend_read(false)`) and applies the tool. The `0xA3` byte only restores
      the input handler a suspended stream may have swapped; it does nothing on its own.
      `/api/job?action=resume` therefore sends cycle start first, then the ack. Two more
      traps found: realtime bytes must go to the dispatcher (`protocol_enqueue_realtime_command`),
      never through the stream handler (only `0xA3` belongs there), and `M6 T<n>` is a no-op
      when `T<n>` is already the current tool - that is what made some runs look stuck.
      Verified: `M6 T2` mid-file -> Z retracts, parks at G30 (the board centre), state
      `Tool change`, poll says `Tool change`, resume -> tool 2, file continues 6 -> 11,
      `end_line 11`, then the job-end park returns to the origin.
- Known limitation: `job.total` is a line count taken once at start, and percent is byte-based
      (`pos/size`) because that is what the streamer exposes. Report lines instead
      once the plugin counts them.
- [x] On completion or abort: park. Firmware-side, not from the browser: `on_file_end`
      arms it and the grbl-task snapshot runs one command per tick while Idle -
      `G90` / `G91G0Z5` (relative, so it does not depend on where the file stopped) /
      `G90` / `G53G0X..Y..` to the origin (work zero + offset). It stands down if the
      machine is not homed (after the retract) or in alarm. The retract is clamped to the
      homed Z position so it cannot push past the top of travel. **Verified 2026-11-28**:
      after a job that included an M6, `end_line` reported 11 and the park ran
      `G90` -> `G53 G0 X-209.349 Y-118.594` (the origin), with the log lines `PARK n: <cmd>`
      as evidence.
- [x] Errors: `/api/poll` carries `last_error` (the parser status the file ended with)
      and `end_line`; the Run card shows "Stopped at line N - error:X" instead of
      "failed". Live on the board as `last_error:0, end_line:0` when idle.

**Acceptance:** a 200-line test file runs to the end unattended; pause holds within a
block; stop ends in Idle without an alarm; the line counter matches the file.

**Measured on the machine 2026-11-28** with `top_air.nc` (the real 11 911-line job with
every Z lifted 2.5 mm and the spindle lines removed): the job streamed, `line` advanced,
Pause -> `Hold` at line 142, Resume -> `Run`, Stop -> **Idle, no alarm**. Two bugs were
found and fixed on the way, both of which had driven the head into the Y switch:

- the **post-job park** built its target from the parser's cached work offsets
  (`gc_get_offset()`), which read **0** once a program had ended - so the line became
  `G53 G0 X0 Y0` and drove to machine zero. It now reads the configured `G30` from settings
  and does nothing when no park position is stored: `PARK 4: G53G0X-210.000Y-118.000`.
- **Stop** reset the controller while the planner was still decelerating, which leaves it in
  `Alarm 3` (abort during cycle). It now sends a feed hold and waits until the axes stop
  moving before resetting.

---

## 2. Park position and tool change

- [x] **No new park setting: it already exists as `G30`.** Move to the change position,
      `G30.1`, then set `$341` bit `0b010` (`settings.flags.tool_change_at_g30`,
      `settings.c:1353`) and the change returns there (`tool_change.c:497`). This is
      configuration, not code.
- [x] **Do not enable `settings.parking` for this.** It is not what raises Z on `M6`:
      `tool_change.c` calls `go_linear_home()` (`:169`), which retracts the linear axis to
      `sys.home_position[Z]`. Parking on would only add door/sleep/feed-hold parking -
      unwanted on a 3040.
      `tool_change.c` calls `go_linear_home()` (`:169`), which retracts the linear axis
      to `sys.home_position[Z]`. Turning parking on only adds door/sleep/feed-hold
      parking - unwanted on a 3040.
- [x] `tool_change.mode = Manual`, no toolsetter - verified live: the poll reports
      `tc_mode:0` (Manual) and `tc_flags:1` (change-at-G30 off until the page enables it).
- [x] The park position is configurable from the Change-bit page: `Set park here (G30.1)`
      and `Use it for M6`. **Correction, measured on the machine**: the parking bits are in
      `$346` (options: restore position / change at G30 / fast pull-off), not `$341` -
      `$341` is the tool change *mode* (`0` Disabled, `1` Manual, `2` Manual @ G59.3,
      `3` SemiAutomatic, `4` Ignore). Mode `1` and `$346=3` are what this machine runs.
      The UI card must be pointed at `$346`. It shows whether parking is on instead of making the operator
      remember a `$` number.
- [x] UI: on `state == "Tool change"` a modal opens with the file and the `T` number,
      OK sends **`0xA3`** (via `/api/job?action=resume`, which picks the ACK byte whenever
      the state carries `STATE_TOOL_CHANGE`) and Cancel soft-resets. It is derived from the
      poll on every render (`syncUiToState`), so a reload re-arms it; one press, one byte.
      Code landed 2026-11-28 - **not yet seen against a real `M6`**, which needs the park
      position and `$341` set.
- [x] The wizard's "Change bit" pages exist (top before page 4, bottom after the flip) and
      **lift Z by themselves** - one clamped 5 mm move per visit, then the prompt. Asking
      the operator to press a "lift" button first is asking them to forget, and a head
      resting on the copper is how bits break. In Alarm the page offers Unlock instead of
      a button that would be refused. Park/`G30` is not automated yet (needs the park
      position set on the machine).
- [x] **Resume byte: `0xA3`, not `0x7E`.** `/api/job?action=resume` sends the ACK byte
      whenever the state carries `STATE_TOOL_CHANGE` and cycle start otherwise (on-machine
      check still pending). The original note follows: During a tool change `stream.c` swaps the
      input handler to `await_toolchange_ack()`, which restores normal input only on
      `CMD_TOOL_ACK` (`grbl.h:151`, `stream.c:175`, documented in `stream.h:314`).
      A premature `0x7E` is *not* silent: `state_await_toolchanged`
      (`state_machine.c:470`) sees `gc_state.flags.tool_change` still set, skips both the
      unsuspend and `gc_tool_changed()`, and the state bounces
      `Tool change -> Idle/Cycle -> Tool change` (`state_machine.c:479`, `:504`). Same
      dead end, but it shows as a status flicker - that is what to grep for in the log.
      `block_cycle_start` (`tool_change.c:468`) is a *different* guard: it traps the
      `tool_change.c` cycle-start hooks (`:362`, `:387`), not this byte.
- SemiAutomatic is the one exception (`0x7E` would run the toolsetter probe) - not used
      here, there is no toolsetter: `0x7E` is allowed and runs the
      toolsetter probe (`execute_probe`). We do not have a toolsetter, so stay on
      `Manual` and send `0xA3`.
- [x] Whatever the UI sends is visible in the log: a resume reports `Tool change ack 0xA3`
      or `Cycle start 0x81` on the active stream, so a hang is diagnosable. ("tool change ack 0xA3") so a
      hang is diagnosable.

**Acceptance:** M6 from the console parks and waits; the dialog appears; OK resumes and
nothing moves until then; Cancel leaves the machine parked and idle.

### Re-arming the dialog after a reload (and with two browsers open)

The controller holds the pause; the browser holds nothing. So the dialog must be
**derived from the machine state on every render**, never from a page variable:

- what happens today: the wizard decides "show the change-bit dialog" in the click
  handler that sent `M6`. Refresh (or a second tab, or the installed app reopening) and
  the machine waits in `Tool change` with nothing on screen to release it.
- the fix, in `/api/poll`: report the state **and** what is pending -
  `state: "Tool change"`, `tool`: the `T` number (`gc_state.tool`/`settings.tool_id`),
  and `job`: the phase and file. Then the UI has one rule: *if `state == "Tool change"`
  and no dialog is open, open it.* No stored flag anywhere.
- the dialog is then identical after a reload: phase, file, tool (from §"Where the tool
  values…"), and the same buttons. Resuming sends `0xA3`; the state leaves
  `Tool change`, so a second tab's dialog disappears on its next poll by itself.
- double-press guard: disable the OK button while the `0xA3` request is in flight and
  ignore further presses until the state changes - the state, not a flag, is the guard.
- every tab shows it; that is fine, since all of them reflect the same state. Only one
  `0xA3` is needed and a second one is harmless (it asks the controller to continue an
  already-continuing job), but the in-flight guard keeps it to one.
- if nobody comes back, nothing burns: the machine is parked, `Tool change` holds the
  planner, and Cancel (or `0x18`) ends it. Worth stating in the dialog: "the machine
  waits here until you answer".
- [x] also re-arm after a *page* reload for the other blocking states, same rule:
      `Alarm` (banner with Unlock), `Door` (banner with Resume) and `E-Stop` (banner with
      Reset), shown from `syncUiToState()` on load and on every poll, on whatever page
      is open. One function, `syncUiToState()`, run on load and on every poll.
- [x] **HALT is a dialog, not a button** (2026-12-05). There is no HALT in the header,
      the footer or any card; the one halt control is the `#workdlg` dialog, which opens
      by itself for Run/Homing and for every blocking operation (Return to WCS, trace,
      probe) and says what is running. Jog is excluded - it lasts as long as the button is
      held and a dialog over the jog pad would be in the way. Hide dismisses it until the
      machine is idle again, and a new operation re-opens it. It never stacks on another
      dialog (the generic dialog wins, and the halt one comes back when it is answered).

**Acceptance:** send `M6` from the console, reload the page - the dialog appears and OK
resumes; open a second tab - the dialog is there and one OK resumes; close the tab
entirely - the machine stays parked in `Tool change` until something resumes it.

### Where the tool values in the dialog come from

The controller cannot measure the bit, so the dialog is a **prompt for the operator,
not a check**. Mix three sources, each labelled, and never invent a diameter:

| value | source | present today |
|---|---|---|
| phase (top / bottom / drills / profile / flatten) | wizard step | — |
| file to stream | the project folder on the card | ✅ |
| tool diameter, copper + profile | the file's header comment `(TOOL DIAMETER: ... mm)` — what the CAM assumed | ✅ shown on the Change-bit page and in the tool-change dialog |
| tool diameter, drilling | the **tool table / Excellon**, not the `T` word; `drills.nc` carries `T1/T2/T3` and changes tool mid-file | numbers exist in the file; the table is a card file (`/linuxcnc/tooltable.tbl`, `TOOLTABLE_ENABLE`), not wired yet |
| spindle, feeds, depth of cut | the file header (`Feedrate_XY`, `Z_Cut`, `Feedrate rapids`) | ✅ |
| tool offsets / radius | grblHAL tool table (`tool_data_t`: `radius`, `front_angle`, `back_angle`; `tool_table_entry_t` has a `name`) | exists in the core, unused by us |
| whether the right bit is fitted | **nobody** — that is why the flow stops and waits | — |

Shape of the message, copper phase and drilling respectively:

```
Phase: top side
File : /relay4_1o/top.nc
Tool : Ø0.1536 mm   (from the file header)
       spindle 10000 rpm · Z-cut -0.10 mm · Z0 at the surface
[Park and fit this bit]  [Probe Z]  [Cancel]

Phase: drilling · tool T1 of 3
Tool : Ø0.8 mm      (from the tool table, not the T word)
[Fit the 0.8 mm drill]  [Probe Z]  [Skip tool]
```

Rules:

- if the file has no `T` word (copper, profile) show the header comment and mark it
  *assumed* — it is not a machine value;
- if the file has `T` words (drills) look the diameter up in the tool table, and if the
  table has no entry say so instead of guessing from `T1`;
- never block the phase on a diameter mismatch — only an explicit operator OK releases
  the tool-change state.

---

## 2b. Session state — so a reload resumes the job, not just the dialog

The browser is stateless: today only preferences live in `localStorage` (jog step,
feeds, console history, the flip-Y flag) and *nothing* records the session. A refresh
loses the project, the wizard step, the phase and the flip flag; the controller can say
"Tool change" but not which file it belongs to. The machine state re-arms the *dialog*
(§2); a **state file on the card** is needed to re-arm the *job*.

- [x] `/wizard.json` on the card (global, project name inside), written whenever a page
      or a flag actually changes and read when the wizard opens. Falls back to
      `localStorage` when the card is missing or read-only - the wizard never blocks on it.
- [x] Schema v1: `v`, `project`, `step`, `key`, `flipped`, `done` (xy/z/bits/runs),
      `skipped`, `device`, `updated`. The `phase`/`hm`/`phases` maps from the sketch below
      are **not** stored: the controller reports heightmap state and a stale "ready" in a
      file would be a lie after a re-zero.
- [x] Load order: read the file -> project folder gone, clear the file and start at
      Project; else jump to the stored page. Then the controller overrides it: a running
      or paused job jumps to that side's Run page, a pending tool change opens its dialog.
      Verified in the walkthrough: save at page 5, reload, reopen -> same project, same
      page; Cancel clears the file.
- [x] The file is a hint; the controller wins (running job, tool change, alarm).
- [x] Two devices: each browser has an id; the newest write wins and the other tablet
      follows it within 5 s (`wizSessionWatch`) - but only while the wizard is on screen
      and the machine is idle, never under a running job. Verified in the walkthrough.
      silently. The job itself is controller-owned, so two jobs still cannot start.
- [x] Cleared on Cancel and on Finish.

**Sketch of the schema (kept for reference):**

```json
{ "v": 1,
  "project": "relay4_1o",
  "step": 8,
  "key": "run_top",
  "flipped": false,
  "done": { "xy": true, "z": true, "bitTop": true },
  "skipped": { "flatten": true, "heightmap": false },
  "device": "tablet", "updated": "2026-11-28T01:10:00Z" }
```

**Acceptance:** mid-phase reload → the same page, same project, same phase, dialog if
the machine is waiting; reboot the controller mid-phase → same; second tablet opens the
URL → same page; delete the project folder → a clean fall back to Project.

## 3. Heightmap compensation (currently decorative)

`CUTTER_COMP_ENABLE` is off, and it cannot be switched from `main/my_machine.h`: the
core (`grbl/*.c`) never includes that header - only `main/*.c` does, via `driver.h` - so
the flag defined there compiled `heightmap_plugin.c`'s hook while the core kept calling
`mc_line()` directly, i.e. silently nothing. It is a `target_compile_definitions` entry
in `main/CMakeLists.txt` now, one value for both sides.

The 11-26 attempt (`reset_reason 4`, every parsed command) is **unexplained**, and the
cause recorded here was wrong:

- the cited dereference (`gcode.c:770`) is under `#if COMPATIBILITY_LEVEL > 1`, which
  this build does not compile (`COMPATIBILITY_LEVEL` is 0);
- `settings_get_tool_data()` returns `&tool` on every path (`settings.c:2918`, `:2972`),
  and with `n_tools == 0` the live cold-start path memsets a valid zeroed entry
  (`gcode.c:780`) - a stub tool config does not produce a NULL tool.

**Decision: route A - enable the core path, staged.** It is configuration plus code that
is already in the tree (`heightmap_plugin.c:257` chains the hook and installs it from a
startup task), not a flag flip. Each step is verified before the next:

- [x] **A1. Tool table - dropped.** `N_TOOLS=8` was built and flashed on 2026-11-28 and
      **reset the board's WiFi configuration**. The tool region sets the address of the
      driver-settings block (`nvs.h:81` -> `nvs_alloc()`), so 0 -> 8 slots moved the
      stored `wifi_settings_t`; the checksum failed at the new address,
      `wifi_settings_restore()` wrote defaults (Mode = AP, empty SSID/password) and those
      were pushed into `esp_wifi`, destroying the real credentials - `$RB` could not undo
      it, only re-entering them did. `$` settings were unaffected (fixed addresses below
      1024). `N_TOOLS` is back to 0; a tool table is **not** needed for this route
      (`gcode.c:2411` accepts any `T` while `n_tools == 0`, and `gcode.c:780` handles the
      empty table at cold start). When one is wanted, it comes from
      `/linuxcnc/tooltable.tbl` on the card (`TOOLTABLE_ENABLE`,
      `main/plugins/tooltable.c`) - file-driven, no NVS layout change.
- [x] **A2. `CUTTER_COMP_ENABLE=1`** in `main/CMakeLists.txt` - done 2026-11-28, over
      OTA, serial attached. Evidence: boot printed `HM: Z compensation active (hook
      installed)`, `/api/diag` reports `hook_installed:true, orig_set:true`, `[NEWOPT:...CCMP...]`,
      `G91 G0 X0.5` then `G91 G0 X-0.5` ran `ok` with the spindle off and the position
      moved and came back, and `uptime` kept climbing - no reset, no reason 4. The 11-26
      panic did **not** reproduce on a fresh boot, so A3 was not needed.
- [ ] **A3. Only if it panics** (kept as the fallback, not done): assign `grbl.mc_line` unconditionally in `gc_init()` and guard
      the call site (`if(!grbl.mc_line) return Status_Unhandled;` plus one log line -
      `Status_Unhandled` out of `gc_execute_line` carries no status text of its own, so a
      mute stop would look like a hang). Then retest.
- [ ] **Heightmap resume** (2026-12-06): a grid run that stops keeps its measured points
      (`heightmap_resume_begin()`, state stays `Invalid`, no `heightmap_reset()`), and
      `POST /api/heightmap?action=probe&resume=1` continues at `count`. The page asks before
      resuming and says what makes it unsafe (Z re-zeroed, bit changed, board moved).
      `heightmap_reset()` is now only for: a new run (`heightmap_begin`), a load, `M104`, a
      WCO change, or a reboot.
- [ ] **Probe floor**: each grid point is probed to a FLOOR of 0.2 mm below the centre
      touch (`HEIGHTMAP_PROBE_DEPTH_MM`), never to a height derived from the start position -
      deriving it from the start turned the floor into a 2 mm search window, which missed low
      copper and entered high copper.
- [ ] **A4. Air cut** with a probed map: `G1 Z-0.1` at a point 0.2 mm above Z0 must
      command `Z-0.3`; an invalid map must refuse.

**Known gap, both routes: arcs.** `mc_arc()` emits its segments with a direct `mc_line()`
call (`motion_control.c:374`, `:380`), so G2/G3 bypass the hook even with the flag on.
Settle it from a real job file rather than by assumption: if the isolation and profile
output contain G2/G3, patch those two calls under `CUTTER_COMP_ENABLE`; if not, document
it. Either way the job runner counts `G2`/`G3` on open and warns when compensation is
active, so the limitation cannot ship silently.

**Route B** (own hook, no cutter compensation code in the build) is the fallback if
A2/A3 will not work. It is not the two-line change it looks like: the `grbl.mc_line`
member exists only under `#if CUTTER_COMP_ENABLE` (`core_handlers.h:286`), so B edits
that header and the plugin's own `#if CUTTER_COMP_ENABLE` blocks
(`heightmap_plugin.c:261`, `:517`) as well - four sites across three files, one of them
the parser.

**Acceptance:** with a probed map, a `G1 Z-0.1` move at a point 0.2 mm higher than Z0
commands `Z-0.3`; with the map invalid the controller refuses instead of cutting.

---

## 4. Page order (the target) and what happens on each

The current array is `['Project','Home','Zero XY','Jog Z','Probe Z','Flatten','Heightmap',
'Run','Flip','Drills','Profile']` (`index.html:1445`): **no Change bit page, no Done page,
no alignment step**, and the change of bit only exists buried inside the phase prompts.

Canonical order, with today's state:

| # | page | does | today |
|---|---|---|---|
| 1 | Project | folder + description detection, sets the phase flags (has `bottom.nc`, `profile.nc`, …) | ✅ |
| 2 | Home | `$H` | ✅ |
| 3 | **Change bit** | Z up, park, prompt for the **first bit** | ❌ missing — and it must come **before** Z0 is probed: you cannot zero Z on copper with the wrong tool |
| 4 | Set WCS | `X0 Y0` at the board corner | ✅ |
| 5 | Probe Z0 | `G38.2`, `G10 L20 P1 Z0`, lift | ✅ (needs 3 in front of it) |
| 6 | Flatten | optional | ❌ Skip only |
| 7 | Heightmap | optional, top | ✅ (probe + live map) |
| 8 | Run `top.nc` | stream | ❌ no runner |
| 9 | **Alignment drills** | only if `bottom.nc` | ❌ missing |
| 10 | Flip | flip, then **re-zero XY → probe Z0 → heightmap** for the second side | ⚠️ page exists; the re-zero is optional prose |
| 11 | **Change bit** | bottom bit | ❌ missing |
| 12 | Run `bottom.nc` | stream | ❌ |
| 13 | Drills | optional | ✅ runs `drills.nc` (Skip offered; no file means nothing to do) |
| 14 | Profile | optional | ✅ runs `profile.nc` |
| 15 | **Done** | wait Idle → finished → Welcome | ❌ missing |

Notes:

- pages 3 and 11 are the same component with a different expected bit (see §2 for what the
  prompt can and cannot know);
- page 10 must be *forced*: flip → re-zero → probe → heightmap, not "the buttons are
  there if you want them";
- **Jog is a component, not a page.** The `Jog Z` page is deleted from the array; its
  content (jog pad + "move over the copper") becomes a shared component embedded in the
  Probe Z0 card and in every phase's probe prompt. Change bit stays narrow: Z up → park →
  prompt for the bit → Continue. It does **not** end with a jog - the bit is in, the tool
  is high, and moving to the copper is the probe step's business. Order is then clean:
  Change bit → Set WCS (`X0 Y0` at the corner) → Probe Z0 (jog to the centre, probe, lift);
- the array is one edit, in the same commit that adds Change bit and Done:

```js
['Project','Home','Change bit','Set WCS','Probe Z0','Flatten','Heightmap',
 'Run','Alignment','Flip','Change bit','Run','Drills','Profile','Done']
```

  with **pages 9-12 dropped** when there is no `bottom.nc` (Project → Home → Change bit →
  Set WCS → Probe Z0 → Flatten → Heightmap → Run → Drills → Profile → Done).

The Heightmap page now does the whole centre sequence itself: raise Z, move to the
design centre, **probe there and make that touch Z0**, then walk the grid - the corner
zero is not carried over silently. It waits for the move to finish before starting the
probe (the controller refuses probes while moving, which is why the probe used to be
skipped silently), polls the map every 800 ms while it walks, and the Run page keeps the
surface map on screen while the job runs.

**Both map views are drawn in work coordinates** (2026-12-05): column = X (left to right),
row = Y with the **far side at the top** (+Y runs away from the operator), on the 3D canvas
and the matrix alike. The plugin stores `[ix][iy]` and the probe walks `ix` slowest
(`z[ix*n+iy]`), so reading the array row-major drew the bed transposed and upside down -
the matrix was never wrong about the numbers, only about which corner they belonged to.
The matrix is also built once per grid size and updated cell by cell afterwards; clearing
the container on every poll is what made it blink and reflow while the probe walked.

**Implemented 2026-11-28**: `wizPages()` builds that list and drops 9-12 for a
single-sided project; every page is dispatched, skipped and gated by **key**, so the
repeated labels cannot confuse it. Jog Z is gone as a page - the jog pad lives inside
Probe Z0. A Run page cannot be passed by pressing Continue: that side must actually have
run (`WIZ.done.run_top` / `run_bottom`, set when a job ends on that page). Walkthrough
updated to the new order: 104/104.
- because the labels repeat (`Change bit` twice, `Run` twice), the code must key pages by
  **index**, not label, and the chips should disambiguate for the operator: `Change bit
  (top)` / `Change bit (bottom)`, `Run top` / `Run bottom`.

## 5. Done page

- [x] Wait for Idle, retract and park (the runner's park sequence, section 1), show
      "PCB JOB finished", signal with an M300 tune (there is no LCD on this board), and
      Finish returns to Welcome and resets the wizard state.

---

### Before every test on the machine (non-negotiable)

1. **Back the WCS up first.** The work zero lives in the controller's NVS; its machine
   coordinates are mirrored to `/wcs.json` and `/wcs-backup.json` on the card. A wrong or
   stale copy is worse than none: on 2026-11-28 the card held `x -2.001, y -2` (the home
   corner) while the real zero was at machine `-210, -118` - a "return to WCS" from that
   file drives the head to the corner instead of the work.
2. **Home first** (`$H`), always. Nothing about machine coordinates means anything until
   the homed mask is complete. The firmware now does this itself: `AUTO_HOME_ON_BOOT`
   (`my_machine.h`) enqueues `$H` once the controller is idle after a reboot and skips it if
   it booted into an alarm. Verified 2026-11-28: a flash reboot went `Homing` -> `Idle` with
   `homed:7` with no command sent.
3. **Go to the backed-up WCS** (the "Return to WCS" tile) and check the DRO reads
   `X0 Y0` with Z about 5 mm above Z0 before touching anything else. The action reads the
   **live** state (a cached "Alarm" a moment after Unlock used to make it refuse and do
   nothing), offers **Unlock ($X) and continue** when it really is in alarm, names the step
   that failed in a dialog instead of failing silently, and its final 5 mm descent is a
   `G1` - grbl ignores `F` on a `G0`, so the "slow" plunge was a rapid.
4. Only then probe, jog or run - and never a blind relative Z move near the top of travel
   (that jammed the axis switch twice; the lift is clamped to the published `home_z`).

## 6. Tests to add with each item

- [x] Host: the runner's decisions - path rules, percent, state mapping and the
      park sequence order - in `tests/test_job.c` (`main/job.h`). The streaming is the
      SD plugin's and is not faked: start/pause/stop go through the UI mock and, on the
      machine, through the acceptance run.
- [x] UI: `/api/job` is mocked in the walkthrough - Start posts the path, the card shows
      the controller's state, Pause/Stop send their requests, and the verdict shows the
      line and `error:N`. This test caught an infinite recursion in `jobUpdate`.
- [x] **On the board** (2026-11-28), with the corrections the run produced:

  1. **Home** - `$H` -> state `Homing` -> `Idle`, `/api/poll` reports `homed:7`. Verified;
     nothing else is trusted until this passes.
  2. **Park + tool change** - verified, but not the way this list first said: the parking
     options are `$346` (bit `0b010` = change at G30), **not** `$341`, which is the mode
     (`1` = Manual). The park position was set to the **board centre** with `G30.1`. A
     console `M6` does nothing by design (a tool change only engages mid-stream) and
     `M6 T<n>` is a no-op when `T<n>` is already the current tool. Verified sequence:
     `M6 T2` mid-file -> Z retracts, XY parks at the centre, state `Tool change`, the
     dialog opens by itself, OK -> cycle start + `0xA3` -> tool T2, file continues,
     `end_line 11`, then the job-end park returns to the origin.
  3. **Dry run** - verified: an 11-line file with a tool change in the middle ran to the
     end, `end_line` matched, no alarm, and the machine parked afterwards.
- [ ] **A4 air cut** - the only machine item left. Needs the probe clip on the bit and on
      copper: Probe Z0 at the centre, then Heightmap. With a map ready, `G1 Z-0.1 F100` at a
      point 0.2 mm above Z0 must command `Z-0.3` (read `?` MPos); with the map invalid the
      controller must refuse rather than cut. Spindle off throughout.
      Tool ready: `scripts/air_cut_check.mjs` reads the map, picks the highest and lowest
      cell, commands the SAME work Z at both (surface + a margin, so the tip stays clear) and
      checks that the machine Z follows the map - then clears the map with `M104` and repeats
      one point as the control, which must show no correction. It never probes; the map has
      to exist first.
- [ ] A real PCB phase (top.nc end to end with Z motion) - needs a prepared board.

## 7. Already decided (recorded so it is not re-litigated)

- No `bottom.nc` for single-sided boards → the Flip/bottom pages are skipped.
- The `flip Y` view mirror was removed deliberately (`e47e005`) because it turned the
  drawing upside down; that is a *view* decision and has nothing to do with page order.
- The `Start job` button was removed while there was no runner and is back on the Run,
  Drills and Profile pages now that it starts a real job.

---

**Bug fixes in flight:** see [FIXBUG.md](FIXBUG.md) - the heightmap/probe frame bugs, what caused each, and the tests that must exist before the next grid run.
