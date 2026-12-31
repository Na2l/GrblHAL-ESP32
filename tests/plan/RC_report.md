# RC_report.md — independent verification of Phase C (machine coordinate frame & limits, R9)

Tester: card `vc`. Plan + contract: `tests/plan/RC_plan.md` and `tests/plan/rc_gate.sh` (card `pc`,
untouched by this card), operator checklist: `tests/plan/RC_device.md` (also card `pc`, untouched).
Fix under test: card `tc` (`main/my_machine.h` R9 overrides; `main/index.html` D1/D2/D5/D6/D7 edits
incl. the `:907` setup-wizard homing-step follow-up). This card owns test code and reports only:
**no production file was modified** — `main/*.c`, `main/*.h`, `main/index.html`, `docs/` and the
contract files (`rc_gate.sh` / `RC_plan.md` / `RC_device.md`) are untouched by this card.

**Verdict: R9 PASS on every CI-checkable case — R9-1 … R9-18 and R9-B1 … R9-B3, all PASS.**
The gate `bash tests/plan/rc_verify.sh` exits 0 (§8), the host suite and the source guards are green
(33/33 each, §1), the page sweep is 18/18 with no failures (§3), the walkthrough baseline holds at
**168/172 page checks passed** with only the 4 known pre-existing failures (§3), and my independent
re-derivation `tests/plan/rc_spot.mjs` holds 48/48 observations (§4). **Device acceptance
(RC_device.md §2–§9) is PENDING-OPERATOR** — the controller is reachable but still runs the
PRE-REFLASH firmware, so it shows the old frame (§5); the `my_machine.h` overrides take effect only
after the firmware is rebuilt and flashed (§6).

Everything below was re-derived on my own tree, not taken from the gate's word: `rc_gate.sh` was run,
but the key numbers were also measured by `tests/plan/rc_spot.mjs` (my own host C TU compiled through
the REAL `driver.h` macro chain `my_machine.h → grbl/hal.h → grbl.h → config.h`, my own mocked page
with my own `/api` shapes, my own SVG geometry measurement, my own `cmdLine` captures invoking the
page's own `polPreset`/`polSave`/`stepMove`, and my own source pins), plus direct source reads.
48 independent observations, 0 contradictions.

---

## 1. What I ran (steps 1–3), verbatim tails

```sh
bash tests/plan/rc_gate.sh
sh tests/run_host_tests.sh
sh tests/test_source_invariants.sh
```

`bash tests/plan/rc_gate.sh` → **exit 0** (18 source assertions PASS, 4 browser checks PASS, the host
suite stays green; pre-fix it exited 1 naming R9-1/2/3/4/5/8/9/11/16/17 + B2/B3 — all now pass):

```
== rc_gate part 3: the host regression suite must stay green ==
PASS  [suite] sh tests/run_host_tests.sh is green (host tests + source guards)

RC GATE: PASSED - R9 (frame, homing, limits self-consistent) holds on the current code
```

`sh tests/run_host_tests.sh` → **exit 0**:

```
GUARD ok    LG9 hmlog worst case 24 x 103 + 2 = 2474 B fits its 3,072 B handler buffer, and /api/log holds NO static JSON buffer: the handler streams via lg_log_stream (4 sends in the pure writer, 0 static in the handler)

GUARD 33 ok, 0 failed
```

`sh tests/test_source_invariants.sh` → **exit 0**:

```
GUARD ok    LG9 hmlog worst case 24 x 103 + 2 = 2474 B fits its 3,072 B handler buffer, and /api/log holds NO static JSON buffer: the handler streams via lg_log_stream (4 sends in the pure writer, 0 static in the handler)

GUARD 33 ok, 0 failed
```

---

## 2. Independent re-derivation (my own numbers, not the gate's)

`tests/plan/rc_spot.mjs` — my own harness (it does not import or call `rc_gate.sh`). **Exit 0,
48 PASS / 0 FAIL.** Highlights, with the numbers it printed:

**(a) Effective-macro check — a host TU through the real driver.h chain.** My TU includes
`my_machine.h` first, then `grbl/hal.h` (→ `grbl.h` → `config.h`) — the exact chain `driver.h`
uses (driver.h:33 before driver.h:71), minus the ESP-IDF headers a host compiler does not have.
It compiled and printed:

```
effective macros: MASK=7 FORCE=1 XTRAVEL=300.0000 YTRAVEL=180.0000 DIRINV=0 PARK=0
```

Against the contract (RC_plan §2): `DEFAULT_HOMING_DIR_MASK` **7** (X/Y/Z bits set — home toward
the bed corner; A unused) ✓; `DEFAULT_HOMING_FORCE_SET_ORIGIN` **1/On** (homing sets 0,0,0 at the
switch) ✓; `DEFAULT_X_MAX_TRAVEL` **+300.0** / `DEFAULT_Y_MAX_TRAVEL` **+180.0** — POSITIVE,
matching the 300×180 bed ✓; `DEFAULT_DIR_SIGNALS_INVERT_MASK` **0** (no nonzero `my_machine.h`
override — machine coords = physical convention) ✓; `DEFAULT_PARKING_ENABLE` **0/Off** (parking +
force_set_origin is the `config.h:2566-2568` compile error) ✓. Every overridden macro sits behind
an `#if !defined` guard in config.h, so the override mechanism is real.

**The travel sign chain (R9-18), asserted in source and re-derived arithmetically:**
`settings.c:254/264/278` negate the macros (`.axis[X_AXIS].max_travel = (-DEFAULT_X_MAX_TRAVEL)`
and Y/Z — my pin located them at exactly those lines), the `$130` write path stores negated
(`settings.c` "Store as negative for internal use"), and `config.h` still documents "Must be a
positive values". Envelope arithmetic with the machine's 2 mm pulloff, from
`machine_limits.c:129-132` (set-bit branch `max = -(max_travel + pulloff)`):

```
positive X macro 300 -> internal -300 -> set-bit envelope [0, 298] is ORDERED, min at the bed corner
positive Y macro 180 -> internal -180 -> set-bit envelope [0, 178] is ORDERED, min at the bed corner
a NEGATIVE macro (300 -> -300) would store +300 internally -> envelope [0, -302] min > max: every position rejected
```

So the lead-review resolution (RC_plan §6, CRITICAL 1) is confirmed from both ends: the positive
macros yield the ordered `[0, +travel−pulloff]` envelope, and the rejected negative-macro "fix"
would indeed invert the envelope and reject every position (`x < min || x > max` in both consumers).

**(b) Origin-map machine-home marker (browser, mocked page, my own measurement).** My mock served
`main/index.html`; `originMapSVG()` rendered; I parsed the SVG attributes myself:

```
bed = x:30 y:20 w:300 h:180        (the bed rect, the map's largest)
label at (38, 196): "machine home = bed corner (0,0,0)"
near-left condition: x < 180 and y > 110  ->  label at (38, 196)  [PASS]
marker dot at (30, 200)              [the bed rect's near-left (bottom-left) corner]
no rendered text says back-right     [PASS]
```

The marker + label sit at the bed rect's near-left end (front-left, where Phase A puts WCS 0,0),
exactly where R9 puts machine 0,0,0 — and no `back-right` string remains anywhere in the file.

**(c) Polarity presets (the page's own handlers, cmdLine captured).**

```
polPreset(false) -> mask 0,  polSave sends "$5=0"    (NC button -> invert OFF)
polPreset(true)  -> mask 15, polSave sends "$5=15"   (NO button -> invert ON)
```

Button wiring and wording verified: `onclick="polPreset(false)"` carries "All NC → invert OFF",
`onclick="polPreset(true)"` carries "All NO → invert ON"; no button pairs NC with "invert ON" or
NO with "invert OFF". The polarity help entry pairs NC→invert OFF / NO→invert ON (word-bounded
sentence tests; see §7 for the two regex lessons my first cut hit).

**(d) Calibration step move (the page's own handler, cmdLine captured).**

```
stepMove('spot','X',20,300) sent: ["$J=G91 X+20 F300"]
message: "moving X +20 mm — measure the real distance"
stepsHTML button label: "Move X +20 mm"
```

Positive direction — into the bed, inside the R9 envelope `[0, +travel]`; no negative-distance form
(`-dist` / `−${dist}` / `-${dist}`) remains in `stepMove`. (The "Steps / backlash test" card's
+D/−D round trip is untouched, as RC_plan §3 D6 requires.)

**(e) The three $23-teaching texts + global string discipline.** All three state the firmware
semantics (set bit = negative-direction homing toward the bed corner / min end; unset = positive):

1. **Homing card** (rendered from `tpl-homing`): "Homing drives each axis toward its switch at the
   **bed corner** (front-left, where the bed sits at machine 0,0,0). In `$23` a **set** bit homes
   that axis toward the negative end (the bed corner), an **unset** bit toward the positive end
   … Default `$23=7`: X/Y/Z toward the corner, A unused." Buttons: `["X → corner","Y → corner",
   "Z → corner","A (unused)"]` — no "home +" labels.
2. **homingcfg help** (rendered via `showHelp('homingcfg')`): "A SET bit in `$23` homes the axis in
   the **negative** direction — its switch sits at the negative end; an UNSET bit homes toward the
   positive direction (X=1, Y=2, Z=4, A=8). This machine homes X/Y/Z toward the bed corner (the min
   end) with $23=7." The old inverted claims are gone.
3. **Setup-wizard homing step** (`SETUP.homing`, the `:907` area): "…toggle that axis' `$23` bit
   (Homing config: set = home toward the bed corner, unset = positive end)."

Global sweep: no `home +` string and no `back-right`/`back right` anywhere in `main/index.html`.

**Regression pins re-derived independently** (the gate's "passes today" cases): R9-7 homing direction
logic unchanged (set bit → seek `-distance`, pull-off `+=`, `config.h` unset=positive comment);
R9-10 `$5` grounding (`hal.limits.get_state = limitsGetState`, the $5 doc block still states
NC-to-ground + pull-ups default and NO switches need inversion); R9-12 heightmap envelope consumer
present ("outside the travel envelope" vs `sys.work_envelope.min/max`); R9-13 include order pinned
in the real sources; R9-14 `driver.c:750` pin-level XOR unchanged; R9-15 no nonzero $3 override.

---

## 3. Page sweep, walkthrough, and the baseline for later phases

**Page sweep** (`PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs
node scripts/test_all_pages.mjs`) → **exit 0**:

```
main              9 controls, 3 captured actions
move             15 controls, 9 captured actions
wizards           5 controls, 4 captured actions
wizard-pcb        6 controls, 3 captured actions
heightmap         5 controls, 3 captured actions
files             3 controls, 0 captured actions
motors            2 controls, 2 captured actions
settings-machine 49 controls, 25 captured actions
machine-setup     3 controls, 2 captured actions
calibration       3 controls, 2 captured actions
settings-view     2 controls, 2 captured actions
console          16 controls, 10 captured actions
settings          9 controls, 4 captured actions
job               2 controls, 0 captured actions
machine-menu      9 controls, 2 captured actions
firmware          2 controls, 1 captured actions
wizard-flat      not built (falls back to Home with a dialog)
wizard-simple    not built (falls back to Home with a dialog)

18/18 pages walked, 72 actions captured → docs/UI_COMMANDS.md
OK
```

**18/18 pages, no page errors, no failures.** The sweep walks every page that contains the areas `tc`
changed (the origin map, the homing card, the polarity presets, the calibration step, the homingcfg
help — all on `settings-machine` / `wizards` / `machine-setup` / `calibration`, all walked clean),
so there are no sweep failures in tc's areas to attribute, and nothing else failed either — no
pre-existing sweep failures to document. Side effect worth naming: `test_all_pages.mjs` rewrites
`docs/UI_COMMANDS.md` by design (its header says so); that file was already modified before this
card ran, and my run only refreshed its cache-buster timestamps. I edited nothing in `docs/`.

**Wizard walkthrough** (`node scripts/test_wizard_flow.mjs`, offline mode) → exit 1 (expected while
the 4 known failures exist), summary line:

```
168/172 page checks passed
failed: change bit shows the diameter the CAM assumed, the halt dialog is anchored at the bottom so it cannot hide the canvas, heightmap: probe carries centre and size, heightmap: area comes from the copper layer and fits inside it
```

**168/172 with ONLY the 4 known failures** — the exact baseline recorded in `RA_plan.md` §1 and
carried through Phase B (`RB_report.md` §4). `tc`'s fix added no walkthrough failures. The 4:
change-bit diameter, halt dialog anchor, heightmap probe centre/size, heightmap area fits copper —
all pre-date Phase C and are unrelated to the frame (they live in the PCB wizard's copper/probe
path).

---

## 4. Machine availability probe (read-only) and the pre-fix baseline

The controller **IS reachable** from this container. One read-only `GET /api/status` and one
`GET /api/settings` (the URL convention of `scripts/test_heightmap_live.mjs` /
`heightmap_load_live.mjs`: `http://192.168.1.66`), no writes, no motion, no `$` commands:

```
/api/status   200: {"state":"Idle","x":-100.296,"y":-47.021,"z":91.567,"a":0.000,
                    "mx":-293.302,"my":-172.021,"mz":-2.000,"limits":0,"limits_seen":7,
                    "homed":0,"alarm":0,"last_alarm":1, ...}
/api/settings 200: dir_invert 7; limits {invert:15, hard:1, soft:0, homing:1};
                   travel X -300.0 / Y -180.0 / Z -200.0 / A -200.0 (internal, negated);
                   homingcfg {dir:0, pulloff:2.00, ...}
```

**These are the OLD frame, exactly as expected — the board still runs the pre-reflash firmware.**
The readings match the pre-fix snapshot of record: DRO **X −100.296 / Y −47.021 / Z +91.567** at the
bed is the audit baseline of `RC_plan.md` §1 / `RC_device.md` §1 verbatim; `$3=7`, `$5=15`,
`$23=0`, travel stored −300/−180/−200 (= `$130-$132` 300/180/200), hard limits on, soft limits off,
homing on. This is recorded as **pre-fix baseline context ONLY** — it is NOT evidence of the fix
failing: the fix lives in `main/my_machine.h` + `main/index.html` and reaches the machine only after
a rebuild + reflash, which has not happened. The Phase C CI verdicts (§2) stand on the source and
the mocked page; the machine-side acceptance is the operator checklist, §6 below.

---

## 5. Verdict per case (RC_plan.md §4 table: R9-1 … R9-18 + the B checks)

| case | verdict | what I ran | observed |
|---|---|---|---|
| R9-1 | PASS | gate part 1 + my source sweep of `main/index.html` | no `back-right`/`back right` anywhere (the old marker at `:526-527` is gone) |
| R9-2 | PASS | gate part 1 + my rendered-card check | no "must home in the positive direction", no `home +` labels; card states set bit = negative end, unset = positive; buttons "X/Y/Z → corner" |
| R9-3 | PASS | gate part 1 + my rendered-card check | card ties homing to the bed corner / switches ("toward its switch at the bed corner (front-left…)") and still names `$23` |
| R9-4 | PASS | my host TU through the driver.h chain | effective `DEFAULT_HOMING_DIR_MASK` = 7 (bits 0-2 set, X/Y/Z toward the bed corner) |
| R9-5 | PASS | my host TU | effective `DEFAULT_HOMING_FORCE_SET_ORIGIN` = 1 (On) — homing sets 0,0,0 at the switch |
| R9-6 | PASS | my host TU + gate | effective `DEFAULT_PARKING_ENABLE` = 0 (Off) — no `config.h:2566-2568` compile conflict |
| R9-7 | PASS | my source pins (gate regression pin) | `machine_limits.c` set bit → seek `-distance` / pull-off `+=` unchanged; `config.h` unset=positive comment intact |
| R9-8 | PASS | my host TU | effective `DEFAULT_X_MAX_TRAVEL` = +300.0, `DEFAULT_Y_MAX_TRAVEL` = +180.0 — POSITIVE, matching the bed; Z unpinned (operator measures) |
| R9-9 | PASS | my handler-chain capture (gate part 1) | NC → `polPreset(false)` → `$5=0` (0x00, invert OFF); NO → `polPreset(true)` → `$5=15` (0x0f, invert ON); wording pairs match |
| R9-10 | PASS | my source pins (gate regression pin) | `$5` XOR on the raw pin level, triggered=1 (`driver.c` limitsGetState path); `config.h` $5 doc still states NO switches need inversion |
| R9-11 | PASS | my handler capture (gate part 1) | `stepMove` emits `$J=G91 X+20 F300` for dist 20; label "Move X +20 mm"; message "moving X +20 mm"; no negative form remains |
| R9-12 | PASS | my source pin (gate regression pin) | `heightmap_plugin.c` probe-area vs `sys.work_envelope.min/max` check ("outside the travel envelope") still present |
| R9-13 | PASS | my source pins | `driver.h` includes `my_machine.h` (char 960) before `grbl/hal.h` (char 1740); `hal.h`→`grbl.h`→`config.h` |
| R9-14 | PASS | my source pin (gate regression pin) | `driver.c:750` `dir_out.bits ^= settings.steppers.dir_invert.bits;` unchanged |
| R9-15 | PASS | my host TU + my_machine.h read | effective `DEFAULT_DIR_SIGNALS_INVERT_MASK` = 0; no nonzero override in `my_machine.h` |
| R9-16 | PASS | my rendered-help checks (gate part 1) | homingcfg help: set = NEGATIVE-direction homing / switch at negative end, unset = positive, bed corner/min end named; wizard `:907` step: "set = home toward the bed corner, unset = positive end"; old inverted claims gone |
| R9-17 | PASS | my rendered-help check (gate part 1) | polarity help pairs NC→invert OFF, NO→invert ON (this machine: NO + $5=15 named); no NC+invertON / NO+invertOFF pairing |
| R9-18 | PASS | my source pins + arithmetic (gate part 1) | `settings.c:254/264/278` negate the macros; `$130` write stores negative; `config.h` "Must be a positive values"; +300→[0,298] ordered, −300 macro would give [0,−302] min>max |
| R9-B1 | PASS | my mocked page boot (gate part 2) | page boots with no uncaught page errors on my own mock |
| R9-B2 | PASS | my own SVG measurement (gate part 2) | "machine home = bed corner (0,0,0)" label at (38,196), marker dot at (30,200) — near-left half of the bed rect x30..330 y20..200 (x<180, y>110) |
| R9-B3 | PASS | my rendered-text scan (gate part 2) | no rendered text and no source text says back-right |

Acceptance mapping (RC_plan §4): *bed at machine 0,0,0 / homing sets that origin* = R9-4 + R9-5 +
R9-15 (+ R9-7 semantics); *envelope min&max on the correct physical ends so soft limits, homing and
the envelope check agree* = R9-5 + R9-8 + R9-12 + R9-18; *max travel matches physical limits* =
R9-8 (firmware defaults) + the device checklist (measured travel); *directions/UI not teaching the
wrong frame* = R9-1/2/3/9/11/16/17. **All CI-checkable halves PASS.**

---

## 6. Device-checklist status (RC_device.md) — PENDING-OPERATOR

**Reflash prerequisite, stated explicitly:** the R9 fix lives in `main/my_machine.h` (compile-time
defaults) and `main/index.html` (the UI). It takes effect on the machine **only after the firmware
is rebuilt and flashed** — a reflash is the precondition for every motion item below. The probe of
§4 confirms the board still runs the old build (old frame in NVS and DRO). After the reflash, the
operator must, per `RC_device.md`: write **`$3=0`** (§4 — the board holds `$3=7`; with `$3=7`,
`$23=7` homing would drive toward the max end where the min-end switches are not), verify travel
against the physical limits (§5, enter POSITIVE `$130-$133`), then home (§6, expect DRO 0,0,0 at
the bed), jog-verify directions (§7) and sweep soft limits (§8). **The frame change INVALIDATES the
stored heightmap** (its x0/y0/dx/dy and machine Z are machine coords of the old frame): **re-probe
the heightmap and re-zero the work** after `$3=0` — do not run a job against the old map.

Each `RC_device.md` item (no operator has run it yet; §4's readings are the pre-reflash build):

| RC_device.md item | status |
|---|---|
| §2 inspect + record current settings (no motion) | PENDING-OPERATOR (pre-fix baseline recorded in §4 above: `$3=7`, `$5=15`, `$23=0`, travel −300/−180/−200 internal, `$20=0`/`$21=1`/`$22=1`) |
| §3 limit-switch polarity hand test ($5) | PENDING-OPERATOR |
| §4 frame reset: write `$3=0` + per-axis +1 mm direction check | PENDING-OPERATOR (requires the reflash first) |
| §5 travel vs physical limits, `$130-$133` positive entries (measure Z again) | PENDING-OPERATOR |
| §6 homing at `$23=7`: Z then X\|Y, no alarm, DRO 0.000/0.000/0.000 at the bed | PENDING-OPERATOR (requires reflash + §4/§5 first) |
| §7 post-home jog verification (+Y away/+Z up/+X right, ±10 round trip) | PENDING-OPERATOR |
| §8 soft limits never fire in normal travel (`$20=1` sweep + in-bed job path) | PENDING-OPERATOR |
| §9 record sheet | PENDING-OPERATOR |
| heightmap re-probe after the frame change (§4 warning) | PENDING-OPERATOR |

Audit baseline for the operator's comparison (known-wrong, pre-fix): **X −100.296 / Y −47.021 /
Z +91.567** at the bed; expected post-fix: **0.000/0.000/0.000** post-home at the bed. If §6
reproduces the old pattern instead of 0,0,0, the card is not done — record and hand back.

---

## 7. Notes for the lead (observations, nothing fixed here)

1. **Two RC_plan §5.5 out-of-scope items remain open** (neither is gate-asserted; both are
   production files this card must not touch): (a) `main/index.html:819` — the limits help still
   says "Nothing lights → check `$10`/`$13`", but in this tree `$10`/`$13` are the
   status-report/inches settings, the limit settings are `$5`/`$18`/`$21`; (b)
   `main/grbl/machine_limits.c:625-626` — the `limits_soft_check` comment still documents the old
   "the workspace volume is in all negative space" assumption, which the R9 frame
   (`[0, +travel]`) contradicts. Suggest a small follow-up card or fold into the reflash card.
2. **Upstream typo, not a tc defect:** the `config.h` `$5` doc reads "the logic of the input
   signals should be **be** inverted" (doubled "be"). Harmless; my R9-10 pin asserts on the block's
   substrings rather than its grammar.
3. **Two harness lessons from my first spot cut** (recorded so the next tester does not repeat
   them): a case-insensitive `\bNO\b`-style pairing test matched inside the word "normally" —
   polarity-pairing assertions need word boundaries; and the `machine_limits.c` homing-seek pin
   must account for the `if(...)` closing paren between `bit(idx))` and the target assignment.
4. `scripts/test_all_pages.mjs` rewrites `docs/UI_COMMANDS.md` on every run (by design, per its
   header); the file was already dirty before this card. Only cache-buster timestamps changed in my
   run.

---

## 8. This card's gate

`tests/plan/rc_verify.sh` (executable) re-runs, in order: `rc_gate.sh`, `run_host_tests.sh`,
`test_source_invariants.sh`, the walkthrough (judging the 168/172 summary line and the exact
4-failure list, not the exit code), `rc_spot.mjs`, and checks this report for a PASS verdict per
case (R9-1 … R9-18, R9-B1 … R9-B3), the 168/172 baseline, the PENDING-OPERATOR device status and
the reflash prerequisite. It sets the Playwright environment itself and exits 0 only if all are
green. **Run it: `bash tests/plan/rc_verify.sh` → exit 0 (this card's definition of done).**

## 9. Overall flow status

- **Phase A (R1–R3, orientation & work zero): COMPLETE** — `RA_report.md`, gate `ra_verify.sh` green.
- **Phase B (R4–R8, heightmap correctness & safety): COMPLETE** — `RB_report.md`, gate `rb_verify.sh` green.
- **Phase C (R9, machine coordinate frame & limits — CI half): COMPLETE** — this report; `rc_gate.sh`
  and `rc_verify.sh` green; walkthrough baseline 168/172 held; page sweep 18/18; independent
  re-derivation 48/48.
- **Device acceptance (R9 metal half): PENDING-OPERATOR** — rebuild + reflash, then
  `tests/plan/RC_device.md` §2–§9 (with `$3=0`, positive `$130-$133`, homing to DRO 0,0,0 at the
  bed, and the heightmap re-probe). The controller was probed read-only and still shows the old
  frame, as expected pre-reflash.