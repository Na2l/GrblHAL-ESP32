# RC_plan.md — Phase C: machine coordinate frame & limits (card `pc`, requirement R9)

Tester: `pc`. Developer of the fix: card `tc`. This plan and the gate
`tests/plan/rc_gate.sh` are the definition of done for the Phase C work. The gate
FAILS on the current (buggy) code with every defect named, and must exit 0 once
`tc`'s fix is in. No production code is written by this card: the deliverables are
this plan, the gate, and the operator device checklist `tests/plan/RC_device.md`.

Run the gate:

```sh
bash tests/plan/rc_gate.sh        # exits 1 today, must exit 0 after the fix
sh tests/run_host_tests.sh        # host regression suite: must stay green (today: GUARD 33 ok, 0 failed)
```

The gate is offline (no network, no hardware — it contains nothing that could move
a machine; the browser half drives the mocked page only). Part 1 is deterministic
source checks (python3); part 2 drives the real page in headless Chromium with
`/api/*` mocked (the pattern of `scripts/test_wizard_flow.mjs`), asserting the
origin-map geometry; part 3 runs the host regression suite. It sets
`PLAYWRIGHT_BROWSERS_PATH` and `PLAYWRIGHT_MODULE` itself (both under
`/workspace/.tools`). The operator-side acceptance items (what the machine must
physically do) CANNOT be CI-verified and live in `tests/plan/RC_device.md`.

---

## 1. Baseline (recorded so `tc` can prove no new failures)

Verified at the time of writing this plan, on the unmodified tree:

- `sh tests/run_host_tests.sh` → **exit 0**, ends `GUARD 33 ok, 0 failed`.
- Browser environment: `PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers`,
  `PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs`; the mocked page boots without
  script errors (the gate's own part 2 harness verifies this).
- Wizard walkthrough (`scripts/test_wizard_flow.mjs`): 168/172 with the 4 known
  pre-existing failures (`tests/plan/RA_plan.md` §1). `tc`'s fix must not add
  walkthrough failures beyond those 4. The walkthrough never touches the
  homing card, the polarity presets, or the calibration step moves (checked:
  no `stepMove` / `polPreset` / `home +` references in it), so the text edits
  below cannot break it.
- **Audit baseline (ground truth about the current WRONG state, from the machine
  audit):** with the bed at machine 0,0 the DRO read **X −100.296 / Y −47.021 /
  Z +91.567**. Consistent with machine zero sitting at the back-right/top
  instead of the bed corner (bed at front-left reads negative X/Y), plus a Z
  sign/direction inversion. Expected post-fix: **0,0,0 post-home at the bed**.
- Machine settings snapshot (`docs/board-settings-20261125.json`,
  `docs/HANDOFF.md:26-40`): `$3=7` (X/Y/Z dir inverted), `$5=15` (limit
  polarity inverted — NO switches to GND), hard limits ON, soft limits OFF,
  homing ON, `$23=0` (homing dir mask 0), travel X −300 / Y −180 / Z −200
  (stored negative; HANDOFF: "modified Z, measure again"). HANDOFF:38-39:
  "Machine homes at the max end; work moves are negative. Home switches are at
  the min end after inversion config."
- Note on setting numbers: in this tree the limit-polarity setting is **$5**
  (`Setting_LimitPinsInvertMask = 5`, `main/grbl/settings.h:53`; the UI and
  HANDOFF both say `$5`). `$10` is the status-report mask (`settings.h:59`) —
  the "limit polarity" fix surface is $5, not $10.

---

## 2. The contract R9 pins (one sentence)

**Machine zero is the corner of the bed where the bed is placed (front-left, the
same corner Phase A puts WCS 0,0 on): +X right, +Y away, +Z up with machine
coordinates equal to the physical convention ($3 dir-invert default 0); homing
drives each axis toward its switch at that corner and sets the origin there, so
with the bed in place the DRO reads 0,0,0 after homing; the work envelope runs
[0, +travel] from the corner into the bed (min at the bed corner, max at the far
end), so soft limits, homing and the heightmap envelope check agree; $130-$133
equal the physical travel (X 300, Y 180, Z measured), entered POSITIVE — the
firmware stores them negated internally.**

Why this is the only self-consistent frame, derived from the firmware (all verified
in the current tree):

- Homing direction semantics of `$23` (pinned by the gate, part 1 R9-7): a **set**
  bit homes the axis in the **negative** direction — `homing_cycle` seeks
  `-distance` when the bit is set (`main/grbl/machine_limits.c:360-363`) and
  pulls off in the positive direction (`:193-196`); the config.h comment agrees
  (`main/grbl/config.h:1633-1634`: "Unset bits in the mask results in movement in
  positive direction").
- **`$3` dir-invert must be 0** (review CRITICAL 2): the home switches are
  PHYSICALLY at the min end (`docs/HANDOFF.md:39`). `$3` XORs the DIR pins
  (`main/driver.c:750`), so with `$3=7` machine-negative = PHYSICAL positive =
  the max end — where there are NO switches; homing at `$23=7` would drive toward
  the max end and fail. With `$3=0`, machine coords equal the physical convention
  (+X right / +Y away / +Z up — also what R9's "+Y jog shows +Y, +Z raises" and
  Phase A's all-positive work coords require), machine-negative homing = physical
  min = the bed corner where the switches are. The firmware default
  `DEFAULT_DIR_SIGNALS_INVERT_MASK` is already 0 (`config.h:1999`, no
  `my_machine.h` override — gate pin R9-15); the machine's NVS currently holds
  `$3=7` (`docs/board-settings-20261125.json` dir_invert 7) — the operator writes
  `$3=0` per `RC_device.md` §4, which INVALIDATES any stored heightmap (its
  x0/y0/dx/dy and machine Z are machine coords of the old frame) → re-probe
  required after the frame fix.
- With `force_set_origin` **Off** (`config.h:1572`, current default) the frame
  cannot satisfy "post-home DRO 0,0,0 at the bed" together with a bed-corner
  origin: `limits_set_machine_positions` (`machine_limits.c:144-163`) then puts
  `home_position` at `max_travel` (= −300/−180/−200) for a set `$23` bit, so the
  DRO would read −300,−180,−200 at the bed corner — and
  `limits_set_work_envelope` (`:116-140`) keeps the envelope `[max_travel,
  −pulloff]` = `[−travel, 0]` regardless of the bits ("the workspace volume is in
  all negative space", `:625-626`), while Phase A's work coordinates and the
  G-code are positive (`pcb-test-gen/top.nc` Y 1.15..61.41) and the heightmap
  envelope check (`main/heightmap_plugin.c:687-706`) rejects probe areas that
  reach past machine Y=0.
- With `force_set_origin` **On** and the X/Y/Z `$23` bits **set**: homing seeks
  the negative direction (toward the min-end switches at the bed corner —
  HANDOFF:39), sets `sys.position = 0` / `home_position = 0` at the switch
  (`machine_limits.c:148-154`) → DRO 0,0,0 at the bed; and the envelope becomes
  `[0, −(max_travel + pulloff)]` = `[0, +travel−pulloff]` (`:129-132`) — min at
  the bed corner, max at the far end: the correct physical ends, so soft limits
  (`check_travel_limits`, `:687-699`) and the heightmap envelope check both agree,
  and positive work coordinates sit inside it. **Travel-sign chain (review
  CRITICAL 1 resolution):** the macro `DEFAULT_x_MAX_TRAVEL` must be POSITIVE —
  `config.h:2403` "__NOTE:__ Must be a positive values" — because its only
  consumer negates it: `settings.c:254/264/278` `.max_travel =
  (-DEFAULT_x_MAX_TRAVEL)` (the `$130` write path does the same,
  `settings.c:1555` "Store as negative for internal use", and the report path
  re-negates, `:1625`). With X macro +300 the internal span is −300 and the
  set-bit branch gives the ordered envelope `[0, −(−300+2)] = [0, +298]` (Y:
  `[0, +178]` at pulloff 2) — exactly the NVS dump's convention
  (`board-settings-20261125.json` travel −300/−180/−200 = internal values, i.e.
  `$130`=300/180/200 stored). A NEGATIVE macro default (−300) would store
  +300 internally and yield `[0, −302]` — min > max, and both consumers compare
  `x < min || x > max` (`machine_limits.c:695-696`, `heightmap_plugin.c:695-701`),
  so EVERY position would be rejected: soft limits would alarm on all travel and
  every probe area would fail. The gate pins the positive values (R9-8) AND the
  negation chain itself (R9-18).
- `$23 = 7` (bits 0-2) homes X/Y/Z toward the bed corner; A is unused
  (`HANDOFF.md:184`) and is not in any homing cycle (`DEFAULT_HOMING_CYCLE_0/1` =
  Z, then X|Y, `config.h:1704-1717`), so bit 3 is irrelevant.
- The fix is in SETTINGS/ASSUMPTIONS and firmware/UI assumptions — **not** in
  `main/driver.c:750` (`dir_out.bits ^= settings.steppers.dir_invert.bits;` —
  the pin-level XOR, correct as-is) and not in the direction logic of
  `machine_limits.c` (pinned unchanged by the gate, R9-7).

---

## 3. The defects `tc` must fix (each named with the current file:line)

### D1 — the origin map marks machine home at the back-right (`main/index.html:526-527`)

- Current: `<circle cx="310" cy="20" ...>` (red dot at the TOP-RIGHT corner of
  the bed rect `x=30 y=20 w=300 h=180`) labelled
  `machine home (back-right)` (`:527`).
- Wrong: R9 puts machine zero at the bed corner where the bed is placed — the
  FRONT-LEFT corner, the same corner Phase A puts WCS 0,0 on. The map teaches
  the operator that machine home is the corner opposite the origin, which is the
  audited wrong frame ("machine zero sitting at the back-right/top").
- Fix: move the machine-home marker to the bed rect's near-left (bottom-left)
  corner and relabel it (e.g. "machine home = bed corner (0,0,0)"). The phrase
  "back-right" must disappear from the file entirely (the Phase A R1-1
  discipline). Keep the map's Phase A orientation (crosshair near-left, +X
  right, +Y up) — R9 must not contradict it.

### D2 — the homing card inverts the $23 semantics and teaches the audited wrong direction (`main/index.html:590-593`, handlers `:1292-1299`, `:5543-5544`)

- Current text (`:590`): "Homing drives each axis toward its switch. Toggle the
  axes that must home in the **positive** direction ($23)." Buttons (`:592-593`):
  "X home +", "Y home +", "Z home +", "A home +".
- Wrong, twice over: (a) the firmware homes an axis in the NEGATIVE direction
  when its `$23` bit is SET (`machine_limits.c:360-363` seek, `:193-196`
  pull-off; `config.h:1634` comment agrees) — the button toggles the bit ON, so
  "toggle … home in the positive direction" and the "home +" labels assert the
  exact opposite of what the firmware does; (b) the implied default ($23=0, all
  axes home positive) is the audited wrong state — zero at the max/back-right/top
  end (`HANDOFF.md:38`).
- Fix: rewrite the card so it (i) states the firmware semantics correctly (a set
  `$23` bit = homing toward the negative end, an unset bit = positive end),
  (ii) teaches the R9 convention: homing drives each axis toward its switch at
  the bed corner, and by default X/Y/Z home toward the bed corner (negative
  direction, `$23=7`), and (iii) labels the buttons to match their real effect
  (a lit button = bit set = homing toward the bed corner). The card must mention
  the bed corner / switches — that is the R9 teaching point. `HOMECFG` default
  (`:1292`) and the save path (`:1309`, `$23=` + mask) keep their wiring; the
  page loads the controller's real `$23` at `:1543`.

### D3 — the firmware homing defaults encode the audited wrong frame (`main/grbl/config.h:1636`, `:1572`; no override in `main/my_machine.h`)

- Current: `DEFAULT_HOMING_DIR_MASK 0` (`config.h:1636`) — all axes home toward
  the positive end, zero at the max end (the audited back-right/top); and
  `DEFAULT_HOMING_FORCE_SET_ORIGIN Off` (`config.h:1572`) — homing cannot set
  0,0,0 at a min-end switch (§2 derivation: home_position would be −travel and
  the envelope would stay `[−travel, 0]`).
- Wrong: acceptance "post-home DRO 0,0,0 at bed" + "bed at machine 0,0,0" +
  "envelope min&max for Y and Z on the CORRECT physical ends" all fail with
  these defaults; the heightmap envelope check (`heightmap_plugin.c:687-706`)
  disagrees with the homed frame for any probe area reaching past machine Y=0.
- Fix (in `main/my_machine.h` — it is included BEFORE `config.h`, so its defines
  win over the `#if !defined` guards: `main/driver.h:33` → `:71` `grbl/hal.h` →
  `hal.h:31` `grbl.h` → `grbl.h:37` `config.h`; the gate pins this include
  order, R9-13):
  - `DEFAULT_HOMING_DIR_MASK` = 7 (X/Y/Z bits set: home toward the bed corner;
    A unused, bit 3 irrelevant);
  - `DEFAULT_HOMING_FORCE_SET_ORIGIN` = 1 (homing sets the origin 0,0,0 at the
    switch = the bed corner; envelope `[0, +travel]`);
  - **`$3` dir-invert stays 0** (review CRITICAL 2): the firmware default
    `DEFAULT_DIR_SIGNALS_INVERT_MASK` is already 0 (`config.h:1999`) and must NOT
    be overridden nonzero in `my_machine.h` (gate pin R9-15) — machine coords
    must equal the physical convention, or machine-negative homing (`$23=7`)
    drives toward the max end where the min-end switches are not (homing failure).
    The machine's NVS holds `$3=7` today — the operator writes `$3=0` per
    `RC_device.md` §4, with the heightmap re-probe warning there.
  - keep `DEFAULT_PARKING_ENABLE` Off — parking + force_set_origin is a compile
    error (`config.h:2566-2568`); the gate pins it (R9-6);
  - do NOT touch `machine_limits.c` direction logic or `driver.c:750` — the
    semantics are right, the assumptions were wrong.

### D4 — the travel defaults do not match this machine's physical travel (`main/grbl/config.h:2406-2410`)

- Current: `DEFAULT_X_MAX_TRAVEL 200.0f`, `DEFAULT_Y_MAX_TRAVEL 200.0f`
  (Z likewise 200).
- Wrong: acceptance "max travel matches physical limits". This machine's bed is
  300 × 180 (`index.html:507` "machine bed 300 × 180"); the settings snapshot and
  HANDOFF table give X 300 / Y 180 / Z 200 ("modified Z, measure again").
- Fix: override in `main/my_machine.h`: `DEFAULT_X_MAX_TRAVEL 300.0f`,
  `DEFAULT_Y_MAX_TRAVEL 180.0f` — **POSITIVE values**. Z stays 200 in firmware
  until the operator measures it (device checklist item) — the gate does not pin
  the Z value.
- **REVIEW RESOLUTION (CRITICAL 1 — the review's negative-value correction is
  REJECTED, with evidence; keep the positive sign):** the review proposed
  overriding travel to X −300.0f / Y −180.0f, reasoning that the NVS dump stores
  negative spans. That conflates the INTERNAL stored value with the config macro.
  The macro's only consumer NEGATES it — `settings.c:254/264/278`:
  `.axis[x].max_travel = (-DEFAULT_x_MAX_TRAVEL)` — and `config.h:2403` says
  "__NOTE:__ Must be a positive values." The `$130` write path negates too
  (`settings.c:1555` "Store as negative for internal use"; the report path
  re-negates at `:1625`), and `/api/settings` emits the raw internal value
  (`ui.c:1684-1690`) — so the dump's −300/−180/−200 ARE the internal values,
  i.e. `$130`=300/180/200 stored, produced by POSITIVE macro values. Chain check:
  macro +300 → internal −300 → set-bit envelope `[0, −(−300+2)] = [0, +298]`
  ordered ✓ (the review's own ground truth). Macro −300 → internal **+300** →
  envelope `[0, −302]` — min > max, and both consumers compare
  `x < min || x > max` (`machine_limits.c:695-696`, `heightmap_plugin.c:695-701`)
  → EVERY position rejected: soft limits alarm on all travel and every probe area
  fails "outside the travel envelope" — the exact catastrophe the review cited,
  produced by the review's own fix. The gate therefore pins the POSITIVE values
  (R9-8, citing the builder + NVS chain) AND the negation chain itself
  (`settings.c:254/264/278` + `config.h:2403`, R9-18) so a sign flip in either
  direction fails the gate.

### D5 — the limit-polarity teaching is inverted: presets AND help text (`main/index.html:564-565`, `:810-816`, `:1472`)

- Current: `<button onclick="polPreset(true)">All NC → invert ON</button>` and
  `<button onclick="polPreset(false)">All NO → invert OFF</button>`;
  `polPreset(invert)` writes `invert ? 0x0f : 0x00` (`:1472`). The polarity HELP
  text (`:812-814`) teaches the same inversion: "NC ... at rest the input is low
  → set **invert ON**" / "NO ... at rest open → **invert OFF**" — and it is
  internally inconsistent: its own symptom line ("all indicators ON at rest")
  describes exactly what NO switches with invert OFF produces, which the text
  recommends.
- Wrong: firmware semantics (pinned by the gate, R9-10): a limit input reads
  "triggered = 1" after the raw pin value is XORed with `$5`
  (`main/driver.c:1830-1832` "triggered is 1", `:1908-1914`;
  `hal.limits.get_state = limitsGetState`, `:3504`), and the default wiring is
  NC-to-GND with internal pull-ups (`config.h:1021-1026`) — NC switches work
  with `$5=0` (invert OFF: rest LOW → not triggered, pressed HIGH → triggered);
  NO switches to GND need the bits SET (`config.h:1025-1026`: "If normally-open
  (NO) switches are used the logic of the input signals should be inverted") —
  this machine's switches ARE NO-to-GND and run `$5=15` (`HANDOFF.md:35-36`),
  which is why it homes today. The UI teaches the exact opposite in both places:
  an operator following it sets `$5` wrong → limits read triggered at rest →
  hard-limit alarm / homing failure. The frame is not self-consistent.
- Fix: make the NC preset write `$5=0x00` and the NO preset write `$5=0x0f`, and
  make the button wording match the mask each writes ("All NC → invert OFF",
  "All NO → invert ON" or equivalent). Correct the help text the same way: NC →
  invert OFF, NO → invert ON. Per-axis `invert` toggles (`polToggle`, `:1470`)
  and the Live-indicator hand test stay as they are.

### D6 — the calibration step move assumes the negative-work direction (`main/index.html:953`, `:998-1001`)

- Current: the setup/calibration wizard's steps/mm step commands
  `$J=G91 ${axis}${-dist}` (`stepMove`, `:1000`) with the button "Move ${axis}
  −${dist} mm" (`:953`) and the message "moving ${axis} −${dist} mm" (`:1001`).
- Wrong under R9: the setup wizard homes the machine first (step 4 of
  `SETUPW_STEPS`), so the tool sits at the bed corner = machine 0,0,0 with the
  envelope `[0, +travel]`. A −dist move leaves the envelope: ALARM:2 with soft
  limits on, and with them off it drives toward/past the bed-corner limit switch
  (hard limits are ON on this machine, `$21=1`). The step assumes the OLD
  frame where work moves are negative (`HANDOFF.md:38`).
- Fix: command the move INTO the bed — positive direction: `$J=G91 ${axis}${dist}`
  (or `${axis}+${dist}`), button "Move ${axis} +${dist} mm", message
  "moving ${axis} +${dist} mm". The "Steps / backlash test" card (`calStart`,
  `:1377` ff.) moves +D then −D from the current position and stays inside the
  envelope when started inside — it is NOT a defect and must not change.

### D7 — the homingcfg help text inverts the `$23` semantics (`main/index.html:782-784`)

- Current (`:783-784`): "Homing moves each axis in the negative direction unless
  its bit is set in `$23` (X=1, Y=2, Z=4, A=8). Set a bit when the switch is at
  the **positive** end of that axis."
- Wrong: the firmware says the OPPOSITE — an UNSET bit homes in the POSITIVE
  direction (`config.h:1633-1634` "Unset bits ... positive direction";
  `machine_limits.c:360-363`: bit set → seek target `-distance`; `:193-196`: bit
  set → pull-off positive). A SET bit means the switch is at the NEGATIVE end.
  An operator following this text sets `$23` backwards: with the R9 default
  (`$23=7`, switches at the min/negative end) the text tells them to CLEAR the
  bits — homing then drives toward the max end, away from the switches. Same
  defect family as D2 (the homing card) — both must state the firmware semantics.
- Fix: state the correct association: a SET `$23` bit homes the axis toward the
  NEGATIVE direction (switch at the negative end), an UNSET bit toward the
  positive direction. Keep the bit values (X=1, Y=2, Z=4, A=8), the `$27`
  pull-off paragraph and the "no switch is pressed" warning. Gate pin R9-16.

---

## 4. Test cases (gate assertion IDs in brackets)

CI-checkable subset — the gate `tests/plan/rc_gate.sh`:

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R9-1 | scan `main/index.html` for the stale machine-home claim | no `back-right` / `back right` anywhere (D1) | part 1 — today FAILs, quoting line 527 |
| R9-2 | the `tpl-homing` card text + button labels | no claim that toggling homes in the positive direction (`must home in the … positive direction`, `home +`) (D2) | part 1 — today FAILs, quoting lines 590, 592-593 |
| R9-3 | the `tpl-homing` card text | ties homing to the bed corner / switches (matches `/bed|corner/i`) and still names `$23` (D2 teaching point) | part 1 — today FAILs (no bed/corner in the card) |
| R9-4 | effective `DEFAULT_HOMING_DIR_MASK` (my_machine.h override wins over config.h; accepts literal ints and X/Y/Z_AXIS_BIT forms) | bits 0-2 all set (X/Y/Z home toward the bed corner) (D3) | part 1 — today FAILs (0, config.h:1636) |
| R9-5 | effective `DEFAULT_HOMING_FORCE_SET_ORIGIN` | non-zero (On/1) — homing sets 0,0,0 at the switch, envelope `[0, +travel]` (D3) | part 1 — today FAILs (Off, config.h:1572) |
| R9-6 | effective `DEFAULT_PARKING_ENABLE` | 0/Off — force_set_origin + parking is a compile error (config.h:2566-2568) | part 1 — passes today (regression pin) |
| R9-7 | `machine_limits.c` homing direction logic | unchanged: set bit → pull-off `+=` (`:193-196`), seek `-distance` (`:360-363`); `config.h:1634` comment intact | part 1 — passes today (regression pin: the fix changes assumptions, not semantics) |
| R9-8 | effective `DEFAULT_X_MAX_TRAVEL` / `DEFAULT_Y_MAX_TRAVEL` | **+300 / +180** (POSITIVE — the only consumer negates them, `settings.c:254/264/278`; internal −300 → ordered envelope `[0, +298]`; a negative macro would store +300 → `[0, −302]` → every position rejected; D4, review CRITICAL 1 resolution); Z not pinned (operator measures) | part 1 — today FAILs (200/200, config.h:2406-2410) |
| R9-9 | the two polarity preset buttons in `tpl-limits`: resolve `onclick` → `polPreset` body → mask | NC button → 0x00 (invert OFF), NO button → 0x0f (invert ON), and no button wording pairs NC with "invert ON" or NO with "invert OFF" (D5) | part 1 — today FAILs (both buttons) |
| R9-10 | `driver.c` limit polarity + `config.h` comment | `$5` applied as XOR on the raw pin level with triggered=1 (`:1830-1832`, `:1908-1914`, `hal.limits.get_state = limitsGetState` `:3504`); config.h:1025-1026 states NO switches must invert | part 1 — passes today (regression pin grounding R9-9/R9-17) |
| R9-11 | `stepMove` body + `stepsHTML` button label | still sends `$J=G91`, but no negative-distance command or label (`${-dist}`, `−${dist}`, `-${dist}`) (D6) | part 1 — today FAILs, quoting lines 953, 1000, 1001 |
| R9-12 | `heightmap_plugin.c` envelope check | the probe-area vs `sys.work_envelope.min/max` check ("outside the travel envelope", `:687-706`) is still present — the R9 frame makes homing, soft limits and this check agree | part 1 — passes today (regression pin) |
| R9-13 | include order | `driver.h` includes `my_machine.h` before `grbl/hal.h`; `hal.h` includes `grbl.h`; `grbl.h` includes `config.h` — the override mechanism R9-4/5/8 rely on | part 1 — passes today (regression pin) |
| R9-14 | `main/driver.c:750` | `dir_out.bits ^= settings.steppers.dir_invert.bits;` unchanged — the fix is in settings/assumptions, not the pin level | part 1 — passes today (regression pin) |
| R9-15 | effective `DEFAULT_DIR_SIGNALS_INVERT_MASK` | 0 — no nonzero `my_machine.h` override (review CRITICAL 2): machine coords = physical convention; `$3` is NVS runtime state the operator sets to 0 (RC_device §4) | part 1 — passes today (contract pin, config.h:1999) |
| R9-16 | the `homingcfg` help entry (`:782-784`) | no "negative direction unless its bit is set" / "Set a bit when the switch is at the positive end" claim, and the text states set bit → NEGATIVE-direction homing / switch at the negative end (D7) | part 1 — today FAILs, quoting lines 783-784 |
| R9-17 | the `polarity` help entry (`:810-816`) | no pairing of NC with "invert ON" or NO with "invert OFF" (D5, help-text half) | part 1 — today FAILs, quoting lines 812, 814 |
| R9-18 | travel sign chain | `settings.c:254/264/278` still negate the macros (`(-DEFAULT_x_MAX_TRAVEL)`) and `config.h:2403` "Must be a positive values" intact — a sign flip in either direction inverts the envelope and breaks R9-8's consumers (review CRITICAL 1) | part 1 — passes today (regression pin) |
| R9-B1 | mocked page boot | no uncaught page errors | part 2 — passes today |
| R9-B2 | origin map as rendered (`originMapSVG()`): a `machine home` label exists and is anchored in the NEAR-LEFT half of the bed rect (x < bed.x + bed.w/2, y > bed.y + bed.h/2) | the marker sits at the bed corner end, not the far end (D1) | part 2 — today FAILs (label at 306,14 = far/top-right) |
| R9-B3 | origin map as rendered | no text matching `back-right` in the rendered SVG (D1) | part 2 — today FAILs |

Acceptance mapping: *bed at machine 0,0,0 / homing sets that origin* = R9-4 +
R9-5 + R9-15 (+ R9-7 semantics pin); *envelope min&max on the correct physical
ends so soft limits, homing and the envelope check agree* = R9-5 + R9-8 +
R9-12 + R9-18; *max travel matches physical limits* = R9-8 (firmware defaults) +
the device checklist (measured travel); *directions/UI not teaching the wrong
frame* = R9-1/2/3/9/11/16/17.

**Device-only boundary** (CANNOT be CI-verified — no CI check can see the metal):
post-home DRO 0,0,0 with the bed in place; +Y jog moves away and shows +Y; +Z jog
raises; travel vs $130-$133 vs the physical limits; soft limits never fire in
normal travel; per-axis $3 direction correctness; $5 polarity vs the real
switches. These are the operator checklist `tests/plan/RC_device.md`, and they
carry the audit baseline (X −100.296 / Y −47.021 / Z +91.567 at the bed = the
known-wrong reference; expected post-fix 0,0,0 post-home at the bed).

---

## 5. Contract for the developer (card `tc`)

1. **`main/my_machine.h`** (the machine-specific header, included before
   `config.h` — verified include order pinned by R9-13): add the R9 overrides
   `DEFAULT_HOMING_DIR_MASK 7`, `DEFAULT_HOMING_FORCE_SET_ORIGIN 1`,
   `DEFAULT_X_MAX_TRAVEL 300.0f`, `DEFAULT_Y_MAX_TRAVEL 180.0f` (travel values
   POSITIVE — settings.c:254/264/278 negate them; see D4 review resolution), each
   with a comment naming the R9 frame (bed at machine 0,0,0; homing toward the
   bed corner; envelope [0, +travel]). Do NOT override
   `DEFAULT_DIR_SIGNALS_INVERT_MASK` (it stays 0 — R9-15). Keep
   `DEFAULT_PARKING_ENABLE` Off.
2. **`main/index.html`**: the edits D1, D2, D5, D6, D7 above (origin-map machine
   home marker to the bed corner; homing card rewritten to the firmware
   semantics + the bed-corner convention; polarity presets AND the polarity help
   text NC→$5=0 / NO→$5=0x0f with matching wording; calibration step move
   positive; homingcfg help text set=NEGATIVE/unset=POSITIVE). Do not regress the
   Phase A orientation (crosshair near-left, +X right, +Y up — `ra_gate.sh`
   pins it).
3. **Do not touch**: `main/driver.c:750` (the $3 pin-level XOR), the direction
   logic of `main/grbl/machine_limits.c` (R9-7 pins it), the travel sign chain in
   `main/grbl/settings.c:254/264/278` (R9-18 pins it), the jog pad,
   `scripts/test_wizard_flow.mjs`, `docs/`, anything under `main/grbl/` except
   where a comment is factually wrong (not required by the gate).
4. Keep `sh tests/run_host_tests.sh` green and the walkthrough at 168/172 (the 4
   known failures only).
5. Out of scope but noted for the lead: the setup-wizard limits help text says
   "check `$10`/`$13`" for dead limit inputs (`main/index.html:820`) — in
   this tree $10/$13 are the status-report/inches settings, not limit settings
   ($5/$18 are); and `main/grbl/machine_limits.c:625-626` still documents the
   old "workspace volume is in all negative space" assumption. Neither is
   gate-asserted; fixing them is `tc`'s/lead's call.

---

## 6. Lead review resolution (round 1)

The lead reviewed the first cut and raised two "critical" items and one missed
defect. Disposition, with the evidence re-verified in the tree:

- **CRITICAL 1 (travel sign) — REJECTED, D4 keeps the POSITIVE values.** The
  review reasoned from the NVS dump's negative spans (−300/−180/−200) that the
  config macros must be negative. But the dump is the INTERNAL value: the macro's
  only consumer negates it (`settings.c:254/264/278` `(-DEFAULT_x_MAX_TRAVEL)`;
  `config.h:2403` "Must be a positive values"), the `$130` write path negates
  (`settings.c:1555`), the report path re-negates (`:1625`), and `/api/settings`
  emits the raw internal value (`ui.c:1684-1690`). Macro −300 → internal +300 →
  set-bit envelope `[0, −302]` (min > max) → both consumers (`x < min || x > max`,
  `machine_limits.c:695-696`, `heightmap_plugin.c:695-701`) reject EVERY position
  — the exact catastrophe the review cited. Macro +300 → internal −300 → ordered
  `[0, +298]` — the review's own ground truth. The gate now pins BOTH ends: the
  positive values (R9-8) and the negation chain (R9-18), so a sign flip in either
  direction fails.
- **CRITICAL 2 (`$3` dir_invert) — ACCEPTED.** `$3=7` on the machine + `$23=7`
  would home toward machine-negative = physical max end (no switches there) →
  homing failure. The frame needs `$3=0`: firmware default already 0, pinned by
  new R9-15 (no nonzero `my_machine.h` override); `RC_device.md` gains the
  operator step "write `$3=0`" with the rationale and the heightmap re-probe
  warning (stored x0/y0/dx/dy + machine Z are machine coords of the old frame).
- **Missed defect D7 (homingcfg help text) — ACCEPTED.** `index.html:783-784`
  inverts the `$23` semantics vs the firmware; added to the defect list and pinned
  by new R9-16. The review also implied the polarity help text family; D5 was
  extended to cover `index.html:812-814` (pinned by new R9-17).

Everything else (D1, D2, D5, D6, regression pins R9-6/7/10/12/13/14) stands.

---

## 7. Gate behaviour (verified both ways)

- Current code: `bash tests/plan/rc_gate.sh` → exit **1**; the R9 assertions
  R9-1, R9-2, R9-3, R9-4, R9-5, R9-8, R9-9, R9-11, R9-16, R9-17 (source) and
  R9-B2, R9-B3 (browser) FAIL, each naming the requirement and the concrete
  defect with the current file:line; the regression pins (R9-6, R9-7, R9-10,
  R9-12, R9-13, R9-14, R9-15, R9-18, R9-B1) PASS. No crashes, no missing-tool
  failures: the script pre-checks `python3`, `node`, the playwright shim and the
  browsers dir and exits 2 with a clear message only if the environment itself
  is broken.
- Simulated fix: the same script exits **0** on a fresh scratch copy of the tree
  at `/tmp/rcsim` with the `tc` fix simulated (my_machine.h overrides + the
  index.html edits D1/D2/D5/D6/D7). The repo stays untouched; the scratch copy is
  outside it.
- Scratch files: the gate writes its node harness to
  `tests/plan/.rc_gate.XXXXXX` and removes it on exit; nothing else is created.
- The gate contains nothing that could move hardware: no jog/home/motion command
  is ever sent — the browser half mocks `/api/jog` and only reads rendered text.