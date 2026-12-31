# RC_device.md — Phase C (R9) OPERATOR device checklist — machine coordinate frame & limits

> **CONFIRMED FRAME (operator-verified 2026-12-20) — overrides every frame assumption
> in this document and in RC_plan.md:**
> - **Home switches and machine 0,0,0 are at the back-right (max) end** (standard GRBL);
>   machine coords run negative toward the front-left (front-left end = −300 / −180 / −200).
>   Homing parks one pull-off inside the switches (reads −2).
> - **Work zero (WCS X0 Y0) is the board corner — front-left on this setup**: set it with
>   Zero XY / probe Z at the board; the DRO's work coords read 0 there. Machine 0 stays
>   back-right.
> - This machine runs **`$3=5`, `$23=0`, `$22=1`** (X and Z direction-inverted, Y not; all
>   homing bits unset; force_set_origin off). **Do not change `$3` or `$23`** without re-verifying
>   the toolpath (operator-confirmed 2026-12-20). The firmware default for `$3` is still 0 — a
>   fresh-NVS flash must re-apply `$3=5`.
> - **Kinematics (moving-bed machine):** +Y = the cutting tool moves away from the operator
>   (toward the back of the workpiece); the table therefore slides toward the operator on +Y
>   (up arrow). The DRO/caption "+Y away" describes tool-relative motion, not table motion.
> - **Never command machine 0** (`G53 X0/Y0/Z0`): machine 0 is the back-right switch position —
>   it ends in ALARM 1 and needs a hand-released switch to recover.
> - **Work zero is set at the board corner** (Zero XY / probe Z): the DRO's work coords read
>   0 there; machine coords stay home-referenced.
> - The front-left / bed-corner home assumption (R9 as originally written, and the Phase A
>   UI marker) is **rejected**; the UI origin map now marks home at the far-right end.
> - After any frame change: **re-probe the heightmap** (stored maps are old-frame machine coords).
> - Alarm recovery: hand-move the axis a few mm to release the switch, then `$X`.

**OPERATOR-ONLY. NEVER AUTOMATED. This document is run by a person at the machine —
no script, gate or CI job executes any step of it, and nothing in `rc_gate.sh` can
move hardware.** It verifies on the physical machine what the CI gate cannot: the
metal must agree with the frame the firmware now assumes.

Machine: 3018-Pro, MKS DLC32 MAX (ESP32-S3), bed 300 × 180 mm, 4 axes (X, Y, Z, A —
A unused). Firmware: this repo, Phase C build. Companion docs: `tests/plan/RC_plan.md`
(the contract), `docs/HANDOFF.md` (board/network), `docs/board-settings-20261125.json`
(the pre-fix settings snapshot).

---

## 0. Safety rules (read first — non-negotiable)

1. **E-Stop within reach at all times.** One hand near it, the other free. Stop at the
   first sound, smell or motion that looks wrong — then investigate before continuing.
2. **One axis at a time.** Never jog two axes in one check. Never run a check with the
   spindle or coolant armed.
3. **Low feed for every direction check** (≤ 300 mm/min; the UI's direction test uses
   300). Homing runs at its own configured rates — do not raise them for this checklist.
4. **Nothing on the spoil board**, tools cleared from the travel path before homing, and
   make sure **no limit switch is already pressed** before `$H` (a pressed switch makes
   homing fail or behave oddly).
5. Settings are written one at a time and **read back** after every write (the console
   echoes the stored value; the UI's settings page re-reads on load).
6. If anything is unclear or any reading below surprises you: **stop and record it**.
   A surprised operator is a working sensor; do not "fix" a surprise by jogging more.
7. This checklist writes settings ($3/$5/$23/$20/$130-$133) and homes/jogs the machine.
   It assumes you are the only person at the machine and it is physically yours to operate.

---

## 1. Known-wrong reference (audit baseline) and the expected post-fix readings

The machine audit (pre-fix firmware) recorded, **with the bed at machine 0,0**:

| Axis | Audit DRO reading at the bed | Meaning of the wrong reading |
|---|---|---|
| X | **−100.296** | machine zero sat at the back-right/top, not the bed corner |
| Y | **−47.021** | same — the bed corner (front-left) read negative Y |
| Z | **+91.567** | Z sign/direction inversion — Z read positive where the frame says it cannot |

These values are the **known-wrong reference**: any build that still shows this pattern
at the bed has not fixed R9.

**Expected post-fix:** after `$H` with the bed in place, the DRO reads
**X 0.000 / Y 0.000 / Z 0.000**; a +Y jog shows the DRO Y **increasing** while the head
moves **away** from you; a +Z jog **raises** the tool with DRO Z **increasing**; the
head after homing sits at the **bed corner** (front-left) for X/Y.

---

## 2. Inspect and record the current settings (no motion)

Open the console (or the Machine/Settings pages) and **read, do not change yet**. Record
every value in the sheet in §9.

| Setting | What it is | Read it with | Pre-fix machine had | Expected after the R9 fix |
|---|---|---|---|---|
| `$3` | direction-invert mask (X bit0, Y bit1, Z bit2) | `$3` or the Direction invert card | `7` (all inverted) | **`0`** — machine coords must equal the physical convention (+X right / +Y away / +Z up); written in §4. With `$3=7`, machine-negative = physical max end, so `$23=7` homing would drive AWAY from the min-end switches |
| `$5` | limit-polarity mask (this tree's limit setting; **not** `$10` — `$10` is the status-report mask) | `$5` or the Limit switches card | `15` (NO switches to GND → inverted) | `15` for NO-to-GND switches; verify by hand test (§3) |
| `$23` | homing direction mask (bit set = home toward the bed corner / negative end) | `$23` or the Homing config card | `0` (the audited wrong frame) | **`7`** (X/Y/Z toward the bed corner; A unused) |
| `$130` `$131` `$132` | X/Y/Z max travel (mm) | `$130` etc. or the Travel card | `300 / 180 / 200` (Z "measure again") | physical travel, measured in §5 — enter **POSITIVE** spans (expect 300 / 180 / measured Z). Note: the settings dump / NVS shows the travel **negated** (−300 / −180 / −200) — that is the firmware's internal storage convention (it stores −value, `main/grbl/settings.c:1555`), NOT a negative entry. Never type a negative `$130` |
| `$20` | soft limits | Limits card | `0` (off) | stays 0 until §8 |
| `$21` | hard limits | Limits card | `1` (on) | stays on |
| `$22` | homing enable | Limits card | `1` (on) | stays on |

Also note what the **Homing config** card shows for the X/Y/Z home-direction buttons:
with the fixed firmware they should read as "toward the bed corner" (bits set, `$23=7`).

**Pass criteria:** all values recorded; `$23` is 7 (or will be set in §6); nothing edited
yet in this step.

---

## 3. Limit-switch polarity — hand test ($5, no motion)

For each axis in turn (X, Y, Z):

1. With the machine idle and motors off (or energized — either is fine, no motion),
   **press each limit switch by hand** (or briefly bridge the input pin to GND at the
   header — the setup wizard's own hand test).
2. Watch the **Live** indicator for that axis on the Limit switches card.
   - **Pressed → the axis indicator lights; released → it goes dark: polarity correct.**
   - Indicator lights when **released** (or never lights when pressed): the `$5` bit for
     that axis is wrong. This machine's switches are NO-to-GND, which needs the `$5` bit
     **SET** (invert ON — `config.h`: "If normally-open (NO) switches are used the logic
     of the input signals should be inverted"). Fix with the per-axis `invert` toggle,
     **Save $5**, retest. Do not use the NC/NO preset buttons unless you know which
     switch type is wired — the presets exist for exactly this, and after the R9 fix they
     read "All NC → invert OFF" / "All NO → invert ON".
3. Record each axis: pressed → lit? (yes/no), `$5` value after any fix.

**Pass criteria:** every axis lights when its switch is pressed and darkens when
released, at the recorded `$5`.

---

## 4. Frame reset: write `$3=0`, then verify axis directions (+1 mm jog, one axis at a time, low feed)

**Why `$3=0` first (review CRITICAL 2).** The R9 frame is: machine coordinates
equal the physical convention (+X right, +Y away, +Z up), the home switches are
PHYSICALLY at the min end (`docs/HANDOFF.md:39`), and homing at `$23=7` drives
each axis toward machine-negative = the bed corner where those switches are. `$3`
XORs the DIR pins (`main/driver.c:750`): with the machine's current `$3=7`,
machine-negative = PHYSICAL positive = the max end — `$23=7` homing would drive
toward the max end, where there are NO switches → homing failure/alarm. `$3=0` is
the only setting under which the R9 frame (`$23=7` + force-set-origin, envelope
[0, +travel]) is self-consistent, and it is what "+Y jog shows +Y, +Z raises"
and Phase A's all-positive work coordinates require.

**Warning — changing the frame INVALIDATES stored work:** a stored heightmap keeps
its geometry (x0/y0/dx/dy and machine Z) in the OLD frame's machine coordinates,
and any saved "return to WCS" origin likewise. After writing `$3=0` (and after any
frame change): **re-probe the heightmap and re-zero the work** — do not run a job
against the old map or origin. Record that you did.

Procedure:

1. Machine idle, E-Stop reached. **Write `$3=0`** (console `$3=0`, or Direction
   invert card → clear all axis buttons → Save $3). Read it back: `$3` must show
   `0`.
2. For each axis X, Y, Z (A is unused): note the DRO reading, then jog **+1 mm**
   at ≤ 300 mm/min (Move page, or the Direction invert card's "Test X/Y/Z/A +1 mm"
   button, which jogs +1 mm at 300 mm/min).
3. Expect **both**:
   - the head **moves the right way**: X → to your **right**; Y → **away** from you;
     Z → **up**;
   - the DRO reading **increases** by ≈ 1.000 (e.g. 0.000 → 1.000).
4. **If an axis moves the wrong way or the DRO moves the wrong way at `$3=0`: STOP
   and record it — do NOT re-invert that axis's `$3` bit.** A per-axis inversion
   would make that axis's machine-negative ≠ physical min, breaking `$23=7` homing
   for it and reintroducing exactly the frame inconsistency the audit found. A
   wrong-way axis at `$3=0` is a wiring/driver-direction anomaly to hand back to
   the lead (the firmware default is `$3=0`, `main/grbl/config.h:1999`, pinned by
   the CI gate).
5. Return the axis toward its start with a −1 mm jog at the same low feed only
   after §6/§7 have put the machine in a known frame; during bring-up, leaving the
   axis 1 mm off its start is harmless.

Record per axis: `$3` written = 0 ☐, moved right way? (yes/no), DRO before → after.

**Pass criteria:** `$3=0` stored; +X right, +Y away, +Z up, each with the DRO
increasing; no axis needed re-inversion. The pre-fix machine's `$3=7` with the
audit's negative readings (−100.296 / −47.021 / +91.567 at the bed) is the
known-wrong pattern.

---

## 5. Travel vs physical limits ($130-$133, measurement, no motion past the ends)

1. With the machine **not homed** (position unknown — that is fine here), measure each
   axis **end-to-end physically**: from the home-end stop (where the switch is) to the
   far end of travel, with a ruler/tape. Record X, Y, Z.
   - Expect ≈ **300 mm X**, ≈ **180 mm Y** (the bed), and **measure Z again** — the
     snapshot said 200 with "modified Z, measure again" (`docs/HANDOFF.md`).
2. Compare with `$130`/`$131`/`$132`. They must equal the measured travel (within
   ~1 mm). If not, set them: Travel card → enter the measured values → Apply travel
   (writes `$130-$132`), or console `$130=300` etc. **Enter the span as a POSITIVE
   number.** The firmware stores it negated internally (`main/grbl/settings.c:1555`
   "Store as negative for internal use"), which is why the settings dump shows
   −300 / −180 / −200 — that is the storage convention, not a negative entry. With
   the corrected frame (homing at the bed corner, `$23=7`, force-set-origin) the
   internal −300 yields the ordered work envelope **[0, +298]** (Y: [0, +178] at the
   2 mm pulloff): min at the bed corner, max at the far end. A negative `$130` would
   invert the envelope and every move would be rejected — never type one.
3. Record: measured X/Y/Z, `$130-$132` before and after (positive entries).

**Pass criteria:** `$130-$132` equal the measured physical travel, entered positive.
"Max travel matches physical limits" is this item — the firmware defaults (300/180,
positive) only help if the stored settings match too.

---

## 6. Homing — the R9 moment ($23=7, `$H`)

Prerequisites: §4 done (`$3=0` written and verified — homing at `$23=7` drives
toward the PHYSICAL min end, where the switches are, only under `$3=0`), §5 done
(travel correct).

1. Make sure **no switch is pressed** (all Live indicators dark) and nothing is on the
   spoil board.
2. Set the homing direction mask: `$23=7` (console), or on the Homing config card make
   sure the **X, Y and Z** home-direction buttons are lit (a lit button = bit set =
   homing toward the bed corner / negative end — the switch end) and press **Save
   homing**. A is unused — leave it. (The corrected Homing card and the `homingcfg`
   help now state the firmware semantics: set bit = negative-direction homing,
   switch at the negative end; unset = positive.)
3. Run **`$H`** (Move/Homing page, or the wizard's Home step).
4. Expect, in order:
   - **Z homes first**, then **X and Y together** (the default homing cycles: Z, then
     X|Y — `main/grbl/config.h` `DEFAULT_HOMING_CYCLE_0/1`);
   - each axis drives **toward the bed corner end**: X toward the left end, Y toward the
     front (toward you), Z toward its home switch at the bed end;
   - after the pull-off and re-engage, **no alarm** (no `ALARM:1` hard limit, no
     `ALARM:2` soft limit, no homing-fail alarm);
   - the head ends at the **front-left corner of the bed** for X/Y (where the bed is
     placed), Z at its home position.
5. Read the DRO. **Expected: X 0.000 / Y 0.000 / Z 0.000** (±0.001). The audit's
   −100.296 / −47.021 / +91.567 at the bed is the known-wrong pattern — if you see
   negative X/Y or positive Z at the bed corner, the frame is still wrong: stop and
   record it.
6. Record: `$3` and `$23` used, homing order observed, where each axis ended, final
   DRO, any alarm. Heightmap re-probed after the frame change? (see §4 warning)

**Pass criteria:** homing completes without alarm, axes drive toward the bed corner, DRO
reads 0,0,0 at the bed. ("Bed at machine 0,0,0; homing sets that origin; post-home DRO
0,0,0 at bed.")

---

## 7. Post-home jog verification (low feed, inside the bed only)

With the machine homed (DRO 0,0,0 at the bed corner):

1. **+Y check:** jog **+1 mm** Y at ≤ 300 mm/min. Expect: head moves **away** from you,
   DRO Y goes 0.000 → ≈1.000. (Acceptance: "+Y jog shows +Y / away".)
2. **+Z check:** jog **+1 mm** Z. Expect: tool **raises**, DRO Z increases.
   (Acceptance: "+Z raises".)
3. **+X check:** jog **+1 mm** X. Expect: head moves **right**, DRO X increases.
4. **Negative-direction check (safe version):** jog **+10 mm** on X, then **−10 mm** X
   back. Expect: the −10 returns the DRO to ≈0.000 and the head to the corner. This
   proves the negative direction works **inside** the envelope without approaching the
   switches. Repeat for Y and Z if desired (Z: +10 up, then −10 down toward the bed —
   never below the bed surface).
5. Record per axis: direction correct? DRO before → after.

**Pass criteria:** every +jog moves the right way with the DRO increasing; the −10/−10
round trip returns to ≈0.000. No inverted signs anywhere (X/Y/Z all agree with
+X right / +Y away / +Z up).

---

## 8. Soft limits never fire in normal travel ($20)

Only after §5 (travel correct) and §6 (homing correct) pass:

1. Enable soft limits: Limits card → Soft limits ($20) → Save flags (or console `$20=1`).
2. **Normal travel sweep:** jog inside the bed — e.g. X 5 → 100 → 5, Y 5 → 100 → 5,
   Z 0 → 20 → 0, at moderate feed. **No alarm may occur at any point** (a
   `ALARM:2 Soft limit` inside the bed means the envelope is on the wrong ends — stop
   and record it; that is the R9 failure mode this item exists to catch).
3. Run a real in-bed job path if one is handy (the PCB wizard's test board at the bed
   corner: copper X 3.65..76.15, Y 1.15..61.41 — entirely inside the bed) — it must
   complete with no soft-limit alarm. With the heightmap feature, the probe-area check
   ("HM: probe area outside the travel envelope") must also stay silent for an in-bed
   area.
4. *(Optional, experienced operators only — deliberately testing the limit itself:)*
   with soft limits on, jog X toward the far end; the machine must stop with `ALARM:2`
   **before** reaching the physical end (the envelope ends ~2 mm short — the homing
   pulloff). Only do this if you are certain of the envelope values from §5, keep the
   E-Stop reached, and accept that an alarm follows (clear with `$X` after).
5. Record: sweep results, any alarm, `$20` state.

**Pass criteria:** no alarm anywhere in normal in-bed travel. ("Soft limits never fire
in normal travel.")

---

## 9. Record sheet (fill in at the machine)

Machine/date/operator: ______________________  Firmware build: ______________________

| # | Item | Reading / observation | Pass? |
|---|---|---|---|
| 2 | `$3` = ____  `$5` = ____  `$23` = ____  `$130/131/132` = ____/____/____  `$20/21/22` = ____/____/____ | recorded before any change | ☐ |
| 3 | X pressed→lit ☐  Y pressed→lit ☐  Z pressed→lit ☐ ; `$5` after fixes = ____ | polarity matches switches | ☐ |
| 4 | `$3` written = 0 ☐ (read back ☐); +X right ☐ DRO ____→____ ; +Y away ☐ DRO ____→____ ; +Z up ☐ DRO ____→____ ; any wrong-way axis handed back? ☐ ; heightmap re-probed after frame change ☐ | frame reset + directions + DRO signs | ☐ |
| 5 | measured X ____ Y ____ Z ____ mm ; `$130-$132` after = ____/____/____ | travel = physical limits | ☐ |
| 6 | `$23` = 7 ☐ ; order: Z then X|Y ☐ ; head at bed corner ☐ ; **DRO 0.000/0.000/0.000** ☐ ; no alarm ☐ | homing sets the origin at the bed | ☐ |
| 7 | +Y away ☐ ; +Z up ☐ ; +X right ☐ ; +10/−10 returns to ≈0 ☐ | post-home jogs, no inverted signs | ☐ |
| 8 | in-bed sweep: no alarm ☐ ; job path clean ☐ ; (`$20` = 1) | soft limits silent in normal travel | ☐ |

Audit baseline for comparison (pre-fix, known-wrong): **X −100.296 / Y −47.021 /
Z +91.567** with the bed at machine 0,0. If item 6 reproduces anything like that
pattern instead of 0,0,0, the card is **not** done — record it and hand it back.

---

## 10. Acceptance mapping

| R9 acceptance item | Verified by |
|---|---|
| post-home DRO 0,0,0 at bed | §6 (item 6) + §1 baseline comparison |
| +Y/+Z jog correct | §4 + §7 (items 4, 7) |
| max travel matches physical limits | §5 (item 5) + firmware defaults (CI: `rc_gate.sh` R9-8) |
| no inverted signs | §4 + §7 (items 4, 7) + §6 DRO signs |
| soft limits never fire in normal travel | §8 (item 8) |

The CI-checkable half of R9 (firmware assumptions, UI text, origin map, envelope
consumer) is `tests/plan/rc_gate.sh` + `tests/plan/RC_plan.md`; this checklist is the
operator half and is never run by any script.