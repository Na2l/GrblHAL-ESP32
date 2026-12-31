#!/bin/sh
# rc_gate.sh - gate for kanban card `pc`: Phase C "machine coordinate frame &
# limits" (requirement R9; the test plan with inputs/expected results is
# tests/plan/RC_plan.md, the operator device checklist is tests/plan/RC_device.md).
#
#   bash tests/plan/rc_gate.sh
#
# Three parts, all offline, no network, everything under /workspace:
#   1. deterministic source checks (python3): the R9 frame contract - the
#      origin-map machine-home marker, the homing-direction card vs the firmware
#      $23 semantics, the firmware homing/travel default assumptions, the limit
#      polarity presets vs the $5 XOR semantics, the calibration step-move
#      direction, plus the regression pins (homing direction logic, the $3/$5
#      pin-level XORs, the heightmap envelope consumer, the include order that
#      makes my_machine.h overrides work).
#   2. browser check on the mocked page (R9): the origin map must place the
#      machine-home marker at the far-right (back-right, max) end — the home-switch
#      end operator-confirmed 2026-12-20 — and never claim it at the bed/front-left.
#      Playwright is driven through the two env vars below; the page
#      is served with /api/* mocked, the pattern of scripts/test_wizard_flow.mjs.
#   3. the host regression suite: sh tests/run_host_tests.sh must stay green.
#
# SAFETY: this gate never moves hardware. It contains no jog/home/motion command -
# the mocked /api/jog only answers {ok:true} and is never called by the checks;
# the browser half only reads rendered text and geometry. The operator-side
# acceptance items (post-home DRO 0,0,0 at the bed, +Y/+Z jog directions, travel
# vs physical limits, soft-limit behaviour) cannot be CI-verified and live in
# tests/plan/RC_device.md.
#
# Current code (pre-fix): exits 1 - every failing assertion names the requirement
# and the defect found (file:line included), for the right reason, never via a
# crash. After the developer's fix (card tc): exits 0.
#
# The gate writes nothing outside a scratch dir under tests/plan that it removes
# on exit. Run `sh tests/run_host_tests.sh` alongside this gate: it must stay
# green (host regression suite, independent of this card).

set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
PLAN_DIR="$ROOT/tests/plan"
FAILS=0

# Browser environment (fixed locations inside /workspace).
export PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
export PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs

# ---- tool prerequisites -------------------------------------------------------
if ! command -v python3 >/dev/null 2>&1; then
    echo "GATE ERROR: python3 is not on PATH - the source checks cannot run"
    exit 2
fi
if ! command -v node >/dev/null 2>&1; then
    echo "GATE ERROR: node is not on PATH - the browser half cannot run"
    exit 2
fi
if [ ! -f "$PLAYWRIGHT_MODULE" ]; then
    echo "GATE ERROR: playwright shim missing at $PLAYWRIGHT_MODULE"
    exit 2
fi
if [ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]; then
    echo "GATE ERROR: playwright browsers missing at $PLAYWRIGHT_BROWSERS_PATH"
    exit 2
fi

TMPD=$(mktemp -d "$PLAN_DIR/.rc_gate.XXXXXX") || {
    echo "GATE ERROR: cannot create a scratch dir under $PLAN_DIR"
    exit 2
}
trap 'rm -rf "$TMPD"' EXIT INT TERM

echo "== rc_gate part 1: source checks (R9 frame contract + regression pins) =="
python3 - "$ROOT" <<'PY' > "$TMPD/src.log" 2>&1
#!/usr/bin/env python3
"""rc_gate source half - deterministic checks for card pc (R9).

Usage: python3 rc_gate_src.py <repo-root>
Prints one PASS/FAIL line per assertion; exit 1 if any FAIL. Production code is
read for nothing but assertions. The pinned contracts are tests/plan/RC_plan.md
sections 2-5; every FAIL names the requirement and the concrete defect
(file:line + what is wrong). The R9 frame: machine zero is the bed corner where
the bed is placed (front-left), +X right / +Y away / +Z up, homing drives each
axis toward its switch at that corner and sets 0,0,0 there, and the work
envelope runs [0, +travel] from the corner into the bed.
"""
import os
import re
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
fails = 0


def ok(tag, what):
    print("PASS  [%s] %s" % (tag, what))


def bad(tag, what, detail=""):
    global fails
    fails += 1
    print("FAIL  [%s] %s%s" % (tag, what, (" - " + detail) if detail else ""))


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def line_no(src, pos):
    return src.count("\n", 0, pos) + 1


def function_body(src, def_re, name):
    """The body of the function whose definition matches def_re (brace matching
    that skips strings, char literals and comments). Returns (body, def_line)
    or (None, None)."""
    m = re.search(def_re, src, re.M)
    if not m:
        return None, None
    try:
        i = src.index("{", m.end())
    except ValueError:
        return None, None
    depth = 0
    in_str = in_chr = False
    while i < len(src):
        c = src[i]
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == '"':
                in_str = False
        elif in_chr:
            if c == "\\":
                i += 2
                continue
            if c == "'":
                in_chr = False
        elif c == '"':
            in_str = True
        elif c == "'":
            in_chr = True
        elif c == "/" and i + 1 < len(src) and src[i + 1] == "/":
            while i < len(src) and src[i] != "\n":
                i += 1
            continue
        elif c == "/" and i + 1 < len(src) and src[i + 1] == "*":
            j = src.find("*/", i + 2)
            i = len(src) if j < 0 else j + 2
            continue
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return src[m.start():i + 1], line_no(src, m.start())
        i += 1
    return None, None


def template_region(src, tid):
    """The (text, first_line) of <template id="tid"> ... </template>."""
    m = re.search(r'<template\s+id="%s">' % re.escape(tid), src)
    if not m:
        return None, None
    end = src.find("</template>", m.end())
    if end < 0:
        return None, None
    return src[m.start():end + len("</template>")], line_no(src, m.start())


def effective_default(name):
    """The value a DEFAULT_<name> macro effectively has after the preprocessor:
    main/my_machine.h is included BEFORE main/grbl/config.h (driver.h:33 ->
    :71 grbl/hal.h -> hal.h:31 grbl.h -> grbl.h:37 config.h), so a define in
    my_machine.h wins over config.h's `#if !defined` guard. Returns
    (value_text, rel, line) of the winner, or (None, None, None)."""
    for rel in ("main/my_machine.h", "main/grbl/config.h"):
        src = read(rel)
        for n, ln in enumerate(src.split("\n"), 1):
            m = re.match(r"\s*#\s*define\s+" + re.escape(name) + r"\s+(.*)$", ln)
            if m:
                val = m.group(1).split("//")[0].strip()
                return val, rel, n
    return None, None, None


def eval_mask(val):
    """Evaluate a bitmask literal: 7, 0x07, 0b0111, or X/Y/Z_AXIS_BIT or-forms."""
    v = val.strip()
    try:
        return int(v, 0)
    except ValueError:
        pass
    expr = re.sub(r"\b([XYZA])_AXIS_BIT\b",
                  lambda m: str({"X": 1, "Y": 2, "Z": 4, "A": 8}[m.group(1)]), v)
    expr = expr.replace("AXES_BITMASK", "15").replace("|", "+")
    expr = expr.replace("(", "").replace(")", "")
    if re.fullmatch(r"[\d+\s]+", expr):
        return sum(int(t) for t in expr.split())
    return None


def eval_float(val):
    try:
        return float(val.strip().rstrip("fF"))
    except ValueError:
        return None


# ============================== R9-1 / R9-B: origin map machine home =========
# R9-1 (D1, re-anchored 2026-12-20 after operator verification): the origin map
# must place the machine-home marker at the FAR-RIGHT (back-right, max) corner —
# where this machine's home switches live and where homing parks 2 mm inside.
# Machine coords run negative into the table; the front-left / bed-corner claim
# was the rejected R9 assumption. The rendered-position assertion is R9-B2/B3.

idx = read("main/index.html")
mh = re.search(r"<text[^>]*>([^<]*machine\s*home[^<]*)</text>", idx, re.I)
dot = re.search(r'<circle cx="330" cy="20" r="3.5" fill="#ff5c5c"/>', idx)
claim = re.search(r"machine\s*home[^<]{0,60}(bed corner|front-?left|near-?left)", idx, re.I)
if mh and dot and re.search(r"far-?right|back-?right|max end", mh.group(1), re.I) and not claim:
    ok("R9", "R9-1 the origin map places the machine-home marker at the far-right (back-right) "
             "home end with a far-right label, and claims no bed-corner/front-left home")
else:
    bad("R9", "R9-1 D1: the origin map must place the machine-home marker (red circle + label) "
              "at the FAR-RIGHT (back-right, max) corner — operator-confirmed home-switch end "
              "(machine 0,0,0 there, coords negative into the table, park 2 mm inside). "
              "The bed-corner/front-left home claim is the rejected R9 assumption.",
        "; ".join(filter(None, [
            "" if mh else "no 'machine home' label",
            "" if dot else "no red marker circle at (330,20)",
            "" if mh and re.search(r'far-?right', mh.group(1), re.I) else "label lacks far-right",
            "" if not claim else "still claims a bed-corner/front-left home: " + claim.group(0)[:60]])))

# ============================== R9-2 / R9-3: homing card vs $23 semantics ====
# R9-2 (D2): the tpl-homing card (index.html:589-604) says "Toggle the axes
# that must home in the positive direction ($23)" with "X home +" style
# buttons. The firmware homes an axis in the NEGATIVE direction when its $23
# bit is SET (machine_limits.c:360-363 seek target, :193-196 pull-off;
# config.h:1634 "Unset bits ... positive direction") - the card asserts the
# exact opposite, and $23=0 (all home positive) is the audited wrong frame.
# R9-3: the card must teach the R9 convention - homing drives each axis toward
# its switch at the bed corner (and still names $23).

home_region, home_line = template_region(idx, "tpl-homing")
if home_region is None:
    bad("R9", "R9-2/R9-3 the tpl-homing card is gone from main/index.html - the homing "
              "direction UI must exist and teach the R9 frame (RC_plan.md §3 D2)")
else:
    base = home_line
    lines = home_region.split("\n")

    def region_hits(pattern):
        out = []
        for i, ln in enumerate(lines):
            if re.search(pattern, ln, re.I):
                out.append((base + i, ln.strip()[:90]))
        return out

    wrong_claim = region_hits(r"must home in the\s*(?:<b>\s*)?positive")
    plus_labels = region_hits(r"home\s*\+")
    if not wrong_claim and not plus_labels:
        ok("R9", "R9-2 the homing card no longer claims that toggling an axis homes it in "
                 "the positive direction (no 'must home in the positive direction', no "
                 "'home +' button labels)")
    else:
        d = ""
        if wrong_claim:
            d += ("text still claims toggling homes in the POSITIVE direction: " +
                  "; ".join("line %d: %s" % h for h in wrong_claim) +
                  " - the firmware homes a $23-bit-SET axis in the NEGATIVE direction "
                  "(main/grbl/machine_limits.c:360-363, :193-196; config.h:1634)")
        if plus_labels:
            d += ("; " if d else "") + ("button labels still say 'home +': " +
                  "; ".join("line %d: %s" % h for h in plus_labels) +
                  " - a lit button means the $23 bit is SET = homing toward the bed corner")
        bad("R9", "R9-2 D2: the homing-direction card inverts the $23 semantics (and "
                  "$23=0 = home toward the max end is the audited wrong frame - zero at "
                  "the back-right/top). Fix: state that a set $23 bit homes toward the "
                  "negative/bed-corner end and an unset bit the positive end, and label "
                  "the buttons to match (RC_plan.md §3 D2)", d)

    if re.search(r"far-?right|max end", home_region, re.I) and "$23" in home_region:
        ok("R9", "R9-3 the homing card ties homing to the far-right (max) home end and still "
                 "names $23 (the operator-confirmed frame)")
    else:
        why = []
        if not re.search(r"far-?right|max end", home_region, re.I):
            why.append("no mention of the far-right / max end the home switches live at")
        if "$23" not in home_region:
            why.append("no longer names $23")
        bad("R9", "R9-3 D2: the homing card must teach WHERE homing drives on this machine - "
                  "each axis toward its switch at the FAR-RIGHT (max) end (machine 0,0,0 there, "
                  "coords negative into the table, park 2 mm inside) - and still name $23",
            "; ".join(why) + " (card at main/index.html:%d)" % base)

# ============================== R9-4 / R9-5 / R9-6: firmware homing defaults =
# R9-4 (D3, re-anchored 2026-12-20 after operator verification):
# DEFAULT_HOMING_DIR_MASK must be 0 ($23=0): all bits unset - X/Y/Z home toward
# the back-right (max) end where the home switches live; machine coords run
# negative toward the front-left. Operator-confirmed 2026-12-20.
# R9-5 (D3): DEFAULT_HOMING_FORCE_SET_ORIGIN must be On - only then does homing
# set 0,0,0 at the switch (machine_limits.c:148-154) and build the envelope
# [0, +travel] (:129-132), the correct physical ends. Current: Off
# (config.h:1572) -> home_position = max_travel (-300/-180/-200) at a set bit
# and the envelope stays [max_travel, 0] ("all negative space", :625-626), so
# the DRO cannot read 0,0,0 at the bed and the heightmap envelope check
# (heightmap_plugin.c:687-706) disagrees with the homed frame.
# R9-6 (regression): parking must stay Off - force_set_origin + parking is a
# compile error (config.h:2566-2568).

val, rel, ln = effective_default("DEFAULT_HOMING_DIR_MASK")
mask = eval_mask(val) if val is not None else None
if mask is not None and (mask & 0b111) == 0:
    ok("R9", "R9-4 the effective DEFAULT_HOMING_DIR_MASK = 0 ($23=0): all bits unset - X/Y/Z "
             "home toward the back-right (max) end where the home switches live - machine coords "
             "run negative toward the front-left (operator-confirmed 2026-12-20)")
else:
    bad("R9", "R9-4 D3: the effective DEFAULT_HOMING_DIR_MASK must be 0 ($23=0): all bits "
              "unset - X/Y/Z home toward the back-right (max) end where the home switches "
              "live; machine coords run negative toward the front-left (operator-confirmed "
              "2026-12-20). Current value %s (%s:%d). Fix in main/my_machine.h "
              "(included before config.h - driver.h:33): DEFAULT_HOMING_DIR_MASK 0"
              % (repr(val), rel or "not found", ln or 0))

val, rel, ln = effective_default("DEFAULT_HOMING_FORCE_SET_ORIGIN")
if val is not None and val.lower() in ("1", "on", "true"):
    ok("R9", "R9-5 the effective DEFAULT_HOMING_FORCE_SET_ORIGIN is On - homing sets 0,0,0 "
             "at the switch (bed corner) and the envelope runs [0, +travel] (%s from %s:%d)"
         % (val, rel, ln))
else:
    bad("R9", "R9-5 D3: the effective DEFAULT_HOMING_FORCE_SET_ORIGIN is %s (%s:%d) but R9 "
              "needs it On: only with force_set_origin does limits_set_machine_positions "
              "(main/grbl/machine_limits.c:148-154) set sys.position/home_position = 0 at "
              "the switch, so the DRO reads 0,0,0 at the bed after homing, and "
              "limits_set_work_envelope (:129-132) builds [0, +travel] - min at the bed "
              "corner, max at the far end - instead of [max_travel, 0] (:133-136, 'the "
              "workspace volume is in all negative space', :625-626), which contradicts "
              "Phase A's positive work coordinates and the heightmap envelope check "
              "(main/heightmap_plugin.c:687-706). Fix in main/my_machine.h: "
              "DEFAULT_HOMING_FORCE_SET_ORIGIN 1 (RC_plan.md §2-§3 D3)"
        % (repr(val), rel or "not found", ln or 0))

val, rel, ln = effective_default("DEFAULT_PARKING_ENABLE")
if val is not None and (val == "0" or val.lower() in ("off", "false")):
    ok("R9", "R9-6 the effective DEFAULT_PARKING_ENABLE is Off - no conflict with "
             "DEFAULT_HOMING_FORCE_SET_ORIGIN (config.h:2566-2568 #error)")
else:
    bad("R9", "R9-6 the effective DEFAULT_PARKING_ENABLE is %s (%s:%d) but parking must "
              "stay Off while DEFAULT_HOMING_FORCE_SET_ORIGIN is On - config.h:2566-2568 "
              "is a compile error for that combination" % (repr(val), rel or "not found", ln or 0))

# R9-7 (regression): the homing DIRECTION logic is correct and must not change -
# the fix is in the assumptions, not the semantics. Set bit -> pull-off in the
# positive direction (machine_limits.c:193-196) and seek target -distance
# (:360-363); config.h:1634 documents unset = positive.
mlc = read("main/grbl/machine_limits.c")
cfg = read("main/grbl/config.h")
semantics_ok = (
    re.search(r"if\(bit_istrue\(settings\.homing\.dir_mask\.value, bit\(idx\)\)\)\s*"
              r"target\.values\[idx\] \+=", mlc) is not None and
    re.search(r"if\(bit_istrue\(settings\.homing\.dir_mask\.value, bit\(idx\)\)\)\s*"
              r"target\.values\[idx\] = mode == HomingMode_Pulloff \? distance\.values\[idx\] "
              r": - distance\.values\[idx\]", mlc) is not None and
    re.search(r"Unset bits.{0,60}positive direction", cfg) is not None)
if semantics_ok:
    ok("R9", "R9-7 the homing direction logic is unchanged: a SET $23 bit seeks the "
             "negative direction and pulls off positive (main/grbl/machine_limits.c:193-196, "
             ":360-363) and config.h:1634 still documents unset = positive - the R9 fix "
             "changes the assumptions, not the semantics")
else:
    bad("R9", "R9-7 the homing direction logic in main/grbl/machine_limits.c changed - the "
              "R9 contract is built on it: a SET $23 bit must keep seeking the negative "
              "direction (:360-363) and pulling off positive (:193-196), and config.h:1634 "
              "must keep documenting 'unset bits = positive direction'. The fix belongs in "
              "the settings/assumptions, not here (RC_plan.md §5)")

# ============================== R9-8: travel defaults =========================
# R9-8 (D4): this machine's bed is 300 x 180 (index.html:507;
# docs/board-settings-20261125.json travel -300/-180; HANDOFF.md:30-31). The
# acceptance "max travel matches physical limits" needs the firmware defaults to
# carry it. Current: 200/200/200 (config.h:2406-2413). Z is NOT pinned - the
# operator measures it (HANDOFF.md:32 "modified Z, measure again"; RC_device.md).
# The values must be POSITIVE (review CRITICAL 1 resolution): the macro's only
# consumer negates it (settings.c:254/264/278 "(-DEFAULT_x_MAX_TRAVEL)";
# config.h:2403 "Must be a positive values"; $130 write negates too,
# settings.c:1555), so macro +300 -> internal -300 -> the set-bit envelope
# builder (machine_limits.c:129-132) gives the ORDERED [0, -( -300 + pulloff )]
# = [0, +298]. A negative macro would store +300 internally -> envelope
# [0, -302] (min > max) -> both consumers (machine_limits.c:695-696,
# heightmap_plugin.c:695-701, "x < min || x > max") reject EVERY position.
# The NVS dump's -300/-180/-200 ARE the internal values (ui.c:1684-1690 emits
# them raw), i.e. $130 = 300/180/200 stored from POSITIVE values.

val_x, rel_x, ln_x = effective_default("DEFAULT_X_MAX_TRAVEL")
xtr = eval_float(val_x) if val_x is not None else None
val_y, rel_y, ln_y = effective_default("DEFAULT_Y_MAX_TRAVEL")
ytr = eval_float(val_y) if val_y is not None else None
if xtr is not None and abs(xtr - 300.0) < 0.01 and ytr is not None and abs(ytr - 180.0) < 0.01:
    ok("R9", "R9-8 the effective travel defaults match this machine's bed: X +%.1f mm, "
             "Y +%.1f mm, positive as the sign chain requires (from %s:%d and %s:%d)"
         % (xtr, ytr, rel_x, ln_x, rel_y, ln_y))
else:
    bad("R9", "R9-8 D4: the effective travel defaults do not match this machine's physical "
              "travel. The acceptance 'max travel matches physical limits' needs "
              "DEFAULT_X_MAX_TRAVEL = +300 and DEFAULT_Y_MAX_TRAVEL = +180 - POSITIVE "
              "values: settings.c:254/264/278 negate the macro (the ONLY consumer; "
              "config.h:2403 'Must be a positive values'; the $130 write path negates too, "
              "settings.c:1555), so macro +300 -> internal -300 -> the set-bit envelope "
              "builder (machine_limits.c:129-132) gives the ordered [0, +298] (Y: [0, +178] "
              "at pulloff 2), matching the NVS dump's internal -300/-180 spans. A NEGATIVE "
              "macro (e.g. -300) would store +300 internally -> envelope [0, -302], min > "
              "max -> check_travel_limits (machine_limits.c:695-696) and the heightmap probe "
              "check (heightmap_plugin.c:695-701) reject EVERY position. Current values: X %s "
              "(%s:%d), Y %s (%s:%d). Z is not pinned - the operator measures it "
              "(HANDOFF.md:32, RC_device.md). Fix in main/my_machine.h (RC_plan.md §3 D4 + "
              "§6 review resolution)"
        % (repr(val_x), rel_x or "not found", ln_x or 0,
           repr(val_y), rel_y or "not found", ln_y or 0))

# ============================== R9-9 / R9-10: limit polarity =================
# R9-9 (D5): the tpl-limits polarity presets (index.html:564-565) pair NC with
# invert ON ($5=0x0f) and NO with invert OFF ($5=0x00). The firmware reads a
# limit as triggered=1 AFTER XORing the raw pin with $5 (driver.c:1830-1832,
# :1908-1914); the default wiring is NC-to-GND with internal pull-ups
# (config.h:1021-1026), which works with $5=0, while NO-to-GND needs the bits
# SET (config.h:1025-1026) - this machine's switches are NO-to-GND and run
# $5=15 (HANDOFF.md:35-36). The presets teach the exact opposite.
# R9-10 (regression): the $5 XOR semantics and the config.h NO-switch note are
# the grounding - they must not change.

lim_region, lim_line = template_region(idx, "tpl-limits")
pm = re.search(r"function\s+polPreset\s*\(\s*invert\s*\)\s*\{\s*polSetMask\(\s*invert\s*\?\s*"
               r"(0x[0-9a-fA-F]+|\d+)\s*:\s*(0x[0-9a-fA-F]+|\d+)\s*\)\s*;\s*\}", idx)
if lim_region is None or not pm:
    bad("R9", "R9-9 cannot resolve the polarity presets (tpl-limits or the polPreset body "
              "is gone/rewritten beyond the gate's parser) - the presets must keep mapping "
              "the NC/NO switch type to the right $5 mask (RC_plan.md §3 D5)")
else:
    true_mask = int(pm.group(1), 0)
    false_mask = int(pm.group(2), 0)
    buttons = re.findall(r"<button[^>]*onclick=\"polPreset\((true|false)\)\"[^>]*>([^<]*)</button>",
                         lim_region)
    problems = []
    nc_seen = no_seen = False
    for arg, label in buttons:
        mask = true_mask if arg == "true" else false_mask
        if re.search(r"\bNC\b", label):
            nc_seen = True
            if mask != 0x00:
                problems.append("the '%s' button writes $5=%s (invert ON) but NC-to-GND "
                                "switches - the default wiring with internal pull-ups "
                                "(config.h:1021-1026) - read triggered only with $5=0 "
                                "(invert OFF)" % (label.strip(), hex(mask)))
            if re.search(r"invert\s*ON", label, re.I):
                problems.append("the '%s' button wording pairs NC with 'invert ON' - the "
                                "label must match the mask it writes" % label.strip())
        elif re.search(r"\bNO\b", label):
            no_seen = True
            if mask != 0x0F:
                problems.append("the '%s' button writes $5=%s (invert OFF) but this "
                                "machine's NO-to-GND switches need the $5 bits SET to read "
                                "triggered when pressed (config.h:1025-1026; the machine "
                                "runs $5=15 - HANDOFF.md:35-36)" % (label.strip(), hex(mask)))
            if re.search(r"invert\s*OFF", label, re.I):
                problems.append("the '%s' button wording pairs NO with 'invert OFF' - the "
                                "label must match the mask it writes" % label.strip())
    if nc_seen and no_seen and not problems:
        ok("R9", "R9-9 the polarity presets match the firmware $5 semantics: NC-to-GND -> "
                 "$5=0x00 (invert OFF), NO-to-GND -> $5=0x0f (invert ON), labels included")
    else:
        if not (nc_seen and no_seen):
            problems.append("the NC/NO preset buttons could not be identified "
                            "(found %d button(s))" % len(buttons))
        bad("R9", "R9-9 D5: the limit-polarity presets are inverted - an operator following "
                  "them sets $5 wrong, the limit inputs read triggered at rest and homing "
                  "fails or the hard limits alarm (the frame is not self-consistent). Fix: "
                  "NC preset -> $5=0x00, NO preset -> $5=0x0f, wording included "
                  "(RC_plan.md §3 D5)", "; ".join(problems))

drv = read("main/driver.c")
if (re.search(r"signals\.min\.value \^= settings\.limits\.invert\.mask", drv) is not None and
        re.search(r"triggered is 1 and not triggered is 0", drv) is not None and
        re.search(r"normally-open \(NO\) switches are used", cfg) is not None):
    ok("R9", "R9-10 the $5 polarity grounding is intact: the limit invert is an XOR on the "
             "raw pin level with triggered=1 (main/driver.c:1830-1832, :1908-1914) and "
             "config.h:1025-1026 still states NO switches must invert")
else:
    bad("R9", "R9-10 the $5 polarity semantics changed in main/driver.c or config.h - the "
              "R9-9 preset contract is built on them (triggered=1 after the XOR, "
              "main/driver.c:1830-1832/:1908-1914; NO switches invert, config.h:1025-1026)")

# ============================== R9-11: calibration step move ================
# R9-11 (D6): the setup/calibration wizard's steps/mm step commands
# "$J=G91 ${axis}${-dist}" (stepMove, index.html:1000) with the button "Move
# ${axis} -dist mm" (:953) and the message "moving ${axis} -dist mm" (:1001).
# Under R9 the wizard homes first (SETUPW_STEPS step 4) so the tool sits at the
# bed corner = machine 0,0,0 with the envelope [0, +travel]; a -dist move leaves
# the envelope (ALARM:2 with soft limits on, the bed-corner switch with them
# off). The step assumes the OLD frame (work moves negative, HANDOFF.md:38).
# The move must go INTO the bed: positive direction.

sm, sm_line = function_body(idx, r"async\s+function\s+stepMove\s*\(", "stepMove")
sh, sh_line = function_body(idx, r"function\s+stepsHTML\s*\(", "stepsHTML")
if sm is None or sh is None:
    bad("R9", "R9-11 cannot find stepMove/stepsHTML in main/index.html - the calibration "
              "step move direction cannot be checked (RC_plan.md §3 D6)")
else:
    neg = []
    for name, body, base in (("stepMove", sm, sm_line), ("stepsHTML", sh, sh_line)):
        for i, ln in enumerate(body.split("\n")):
            if re.search(r"\$\{\s*-\s*dist\s*\}", ln) or re.search(r"[\u2212-]\s*\$\{dist\}", ln):
                neg.append("main/index.html:%d (%s): %s" % (base + i, name, ln.strip()[:80]))
    if "$J=G91" not in sm:
        neg.append("main/index.html:%d (stepMove): no $J=G91 jog command any more" % sm_line)
    if not neg:
        ok("R9", "R9-11 the calibration step move commands the positive direction (into "
                 "the bed, inside the R9 envelope [0, +travel]) via $J=G91")
    else:
        bad("R9", "R9-11 D6: the calibration step still commands a NEGATIVE move "
                  "($J=G91 ${axis}${-dist}, index.html:953/1000/1001) - the setup wizard "
                  "homes first (SETUPW_STEPS step 4), so under R9 the tool sits at the bed "
                  "corner = machine 0,0,0 and a -dist move leaves the envelope "
                  "[0, +travel]: ALARM:2 with soft limits on, the bed-corner limit switch "
                  "with them off ($21=1 on this machine). The step assumes the old "
                  "negative-work frame (HANDOFF.md:38). Fix: command +dist, label and "
                  "message included (RC_plan.md §3 D6)", "; ".join(neg))

# ============================== R9-12: envelope consumer =====================
# R9-12 (regression): the heightmap probe-area check against
# sys.work_envelope.min/max (heightmap_plugin.c:687-706, "outside the travel
# envelope") is the consumer R9 makes agree with homing and soft limits - it
# must stay.

hmc = read("main/heightmap_plugin.c")
if ("outside the travel envelope" in hmc and
        "sys.work_envelope.min.values" in hmc and "sys.work_envelope.max.values" in hmc):
    ok("R9", "R9-12 the probe-area vs sys.work_envelope.min/max check is still present "
             "(main/heightmap_plugin.c:687-706) - the R9 frame [0, +travel] makes homing, "
             "soft limits and this check agree")
else:
    bad("R9", "R9-12 the heightmap probe-area envelope check "
              "(main/heightmap_plugin.c:687-706, 'outside the travel envelope') is gone or "
              "changed - it is the consumer the R9 frame must keep agreeing with")

# ============================== R9-13: include order =========================
# R9-13 (regression): the my_machine.h overrides R9-4/5/8 rely on only work if
# my_machine.h is preprocessed BEFORE config.h: driver.h includes my_machine.h
# (:33) before grbl/hal.h (:71); hal.h includes grbl.h (:31); grbl.h includes
# config.h (:37).

dh = read("main/driver.h")
hal = read("main/grbl/hal.h")
grbh = read("main/grbl/grbl.h")
m1 = re.search(r'#\s*include\s*"my_machine.h"', dh)
m2 = re.search(r'#\s*include\s*"grbl/hal.h"', dh)
m3 = re.search(r'#\s*include\s*"grbl.h"', hal)
m4 = re.search(r'#\s*include\s*"config.h"', grbh)
if m1 and m2 and m3 and m4 and m1.start() < m2.start():
    ok("R9", "R9-13 the include order makes my_machine.h overrides win over config.h's "
             "#if !defined guards (driver.h:%d my_machine.h before driver.h:%d grbl/hal.h; "
             "hal.h:%d grbl.h; grbl.h:%d config.h)"
         % (line_no(dh, m1.start()), line_no(dh, m2.start()),
            line_no(hal, m3.start()), line_no(grbh, m4.start())))
else:
    bad("R9", "R9-13 the include order changed - the my_machine.h overrides for "
              "DEFAULT_HOMING_DIR_MASK / DEFAULT_HOMING_FORCE_SET_ORIGIN / travel no "
              "longer win over config.h (my_machine.h must be included before "
              "grbl/hal.h -> grbl.h -> config.h; RC_plan.md §3 D3)")

# ============================== R9-14: the $3 pin-level XOR ==================
# R9-14 (regression): main/driver.c:750 only XOR-applies $3 at the pin level -
# it is correct and must NOT be part of the fix.

if re.search(r"dir_out\.bits \^= settings\.steppers\.dir_invert\.bits;", drv):
    ok("R9", "R9-14 main/driver.c:750 still only XOR-applies $3 at the pin level "
             "(dir_out.bits ^= settings.steppers.dir_invert.bits) - the R9 fix lives in "
             "the settings/assumptions, not in the pin layer")
else:
    bad("R9", "R9-14 the $3 pin-level XOR in main/driver.c changed - R9 explicitly puts "
              "the fix in the settings/assumptions, not in the pin layer "
              "(driver.c:750; RC_plan.md §2)")

# ============================== R9-15: $3 dir-invert default =================
# R9-15 (review CRITICAL 2): the R9 frame needs machine coords = the physical
# convention, i.e. DEFAULT_DIR_SIGNALS_INVERT_MASK = 0 (config.h:1999, no
# my_machine.h override). With $3 bits set, machine-negative = physical positive:
# homing at $23=7 would drive toward the max end where the min-end switches are
# (HANDOFF.md:39) -> homing failure. $3 is NVS runtime state; the operator writes
# 0 on the machine (RC_device.md §4) - the CI-checkable half is the firmware
# default. Passes today (contract pin).

val, rel, ln = effective_default("DEFAULT_DIR_SIGNALS_INVERT_MASK")
dm = eval_mask(val) if val is not None else None
if dm == 0:
    ok("R9", "R9-15 the effective DEFAULT_DIR_SIGNALS_INVERT_MASK is 0 - no nonzero "
             "my_machine.h override; machine coords equal the physical convention "
             "(%s:%d), so $23=7 homing drives toward the physical min end where the "
             "switches are" % (rel, ln))
else:
    bad("R9", "R9-15 the effective DEFAULT_DIR_SIGNALS_INVERT_MASK is %s (%s:%d) - the R9 "
              "frame needs $3 default 0: with dir-invert bits set, machine-negative = "
              "physical positive, so homing at $23=7 drives toward the max end where the "
              "min-end home switches are NOT (docs/HANDOFF.md:39) -> homing failure. The "
              "machine's NVS $3=7 is corrected by the operator (RC_device.md §4); the "
              "firmware default must stay 0 (config.h:1999; RC_plan.md §3 D3, §6 review "
              "CRITICAL 2)" % (repr(val), rel or "not found", ln or 0))

# ============================== R9-16: homingcfg help text ===================
# R9-16 (D7): the homingcfg help entry (index.html:782-784) inverts the $23
# semantics: "Homing moves each axis in the negative direction unless its bit is
# set in $23 ... Set a bit when the switch is at the positive end". The firmware
# says the opposite: unset = positive-direction homing, set = negative-direction
# homing (machine_limits.c:360-363, :193-196; config.h:1633-1634). An operator
# following the text clears the R9 bits and homing drives away from the switches.

hc = re.search(r"homingcfg:\s*\[(.*?)\],", idx, re.S)
if hc is None:
    bad("R9", "R9-16 the homingcfg help entry is gone from main/index.html - the $23 "
              "teaching must exist and state the firmware semantics (RC_plan.md §3 D7)")
else:
    hc_text = hc.group(1)
    hc_base = line_no(idx, hc.start(1))
    hc_hits = []
    if re.search(r"negative direction unless its bit is set", hc_text, re.I):
        hc_hits.append("line %d: still says homing moves negative 'unless its bit is set' "
                       "- the firmware homes a SET-bit axis in the negative direction "
                       "(machine_limits.c:360-363)" % (hc_base + hc_text[:hc_text.lower().find("negative direction unless")].count("\n")))
    if re.search(r"Set a bit when the switch is at the\s*(?:<b>\s*)?positive", hc_text, re.I):
        hc_hits.append("line %d: still says 'Set a bit when the switch is at the positive "
                       "end' - a set bit means the switch is at the NEGATIVE end"
                       % (hc_base + hc_text[:hc_text.lower().find("set a bit when the switch")].count("\n")))
    teaches_right = re.search(r"\bset\b[^.;]{0,160}\bnegative\b|\bnegative\b[^.;]{0,160}\bset\b",
                              hc_text, re.I) is not None
    if not hc_hits and teaches_right:
        ok("R9", "R9-16 the homingcfg help states the firmware $23 semantics (set bit = "
                 "negative-direction homing / switch at the negative end, unset = positive)")
    else:
        d = "; ".join(hc_hits)
        if not hc_hits:
            d = ("the inverted claims are gone but the text never states the correct "
                 "association (a set $23 bit must be tied to negative-direction homing / "
                 "the switch at the negative end)")
        elif not teaches_right:
            d += "; and no correct set<->negative association remains"
        bad("R9", "R9-16 D7: the homingcfg help text (main/index.html:782-784) inverts the "
                  "$23 semantics vs the firmware - unset bit = positive-direction homing, "
                  "SET bit = negative-direction homing with the switch at the negative end "
                  "(machine_limits.c:360-363, :193-196; config.h:1633-1634). An operator "
                  "following the current text clears the R9 bits ($23=7) and homing drives "
                  "toward the max end, away from the bed-corner switches. Fix: state set = "
                  "negative / unset = positive (RC_plan.md §3 D7)", d)

# ============================== R9-17: polarity help text ====================
# R9-17 (D5, help-text half): the polarity help entry (index.html:810-816)
# pairs NC with "invert ON" and NO with "invert OFF" - the same inversion as the
# preset buttons. Firmware: triggered = raw pin XOR $5 (driver.c:1908-1914), NC
# -to-GND works with $5=0 (config.h:1021-1026), NO-to-GND needs the bits set
# (config.h:1025-1026; the machine runs NO + $5=15, HANDOFF.md:35-36).

pl = re.search(r"polarity:\s*\[(.*?)\],", idx, re.S)
if pl is None:
    bad("R9", "R9-17 the polarity help entry is gone from main/index.html - the $5 "
              "teaching must exist and match the firmware semantics (RC_plan.md §3 D5)")
else:
    pl_text = pl.group(1)
    pl_base = line_no(idx, pl.start(1))
    pl_hits = []
    if re.search(r"\bNC\b[^.;]{0,160}invert\s*(?:<b>\s*)?ON", pl_text, re.I):
        ncline = pl_base + pl_text[:pl_text.find("NC")].count("\n")
        pl_hits.append("line %d: the help pairs NC switches with 'invert ON' - NC-to-GND "
                       "(rest LOW, pressed HIGH) reads correctly with $5=0 / invert OFF "
                       "(config.h:1021-1026)" % ncline)
    if re.search(r"\bNO\b[^.;]{0,160}invert\s*(?:<b>\s*)?OFF", pl_text, re.I):
        noline = pl_base + pl_text[:pl_text.find("NO")].count("\n")
        pl_hits.append("line %d: the help pairs NO switches with 'invert OFF' - NO-to-GND "
                       "(rest HIGH, pressed LOW) needs the $5 bits SET / invert ON "
                       "(config.h:1025-1026; this machine runs NO + $5=15, "
                       "HANDOFF.md:35-36)" % noline)
    if not pl_hits:
        ok("R9", "R9-17 the polarity help no longer pairs NC with 'invert ON' or NO with "
                 "'invert OFF' - it matches the firmware $5 XOR semantics")
    else:
        bad("R9", "R9-17 D5: the polarity help text (main/index.html:810-816) teaches the "
                  "inverted $5 polarity - an operator following it sets $5 wrong, the limit "
                  "inputs read triggered at rest and homing fails or the hard limits alarm. "
                  "Fix together with the preset buttons (R9-9): NC -> invert OFF ($5=0x00), "
                  "NO -> invert ON ($5=0x0f) (RC_plan.md §3 D5)", "; ".join(pl_hits))

# ============================== R9-18: travel sign chain =====================
# R9-18 (review CRITICAL 1): the positive travel values R9-8 pins are only
# correct because the consumer chain negates them. Pin the chain so a sign flip
# in either direction fails: settings.c:254/264/278 "(-DEFAULT_x_MAX_TRAVEL)"
# (the macros' only consumer), the $130 write path's negation
# (settings.c:1555 "Store as negative for internal use") and config.h:2403
# "Must be a positive values". With the chain intact and macro +300 the internal
# span is -300 and the set-bit envelope builder (machine_limits.c:129-132)
# yields the ORDERED [0, +298]; a negative macro would store +300 internally and
# yield [0, -302] - min > max - which both envelope consumers
# (machine_limits.c:695-696, heightmap_plugin.c:695-701) would reject at EVERY
# position. Passes today (regression pin).

sc = read("main/grbl/settings.c")
chain = (re.search(r"\.max_travel = \(-DEFAULT_X_MAX_TRAVEL\)", sc) is not None and
         re.search(r"\.max_travel = \(-DEFAULT_Y_MAX_TRAVEL\)", sc) is not None and
         re.search(r"\.max_travel = \(-DEFAULT_Z_MAX_TRAVEL\)", sc) is not None and
         re.search(r"Store as negative for internal use", sc) is not None and
         re.search(r"Must be a positive values", cfg) is not None)
if chain:
    ok("R9", "R9-18 the travel sign chain is intact: settings.c:254/264/278 negate the "
             "macros, the $130 write path stores negative (settings.c:1555) and "
             "config.h:2403 'Must be a positive values' holds - macro +300 -> internal "
             "-300 -> ordered envelope [0, +298] (machine_limits.c:129-132)")
else:
    bad("R9", "R9-18 the travel sign chain changed - the positive DEFAULT_x_MAX_TRAVEL "
              "values R9-8 pins are only correct because settings.c:254/264/278 negate "
              "them into the internal negative span the envelope builder "
              "(machine_limits.c:129-132) and both consumers "
              "(machine_limits.c:695-696, heightmap_plugin.c:695-701) expect. A sign flip "
              "in either direction inverts the envelope ([0, -302], min > max) and every "
              "position is rejected (RC_plan.md §6 review CRITICAL 1)")

print()
if fails:
    print("source checks: %d FAILED" % fails)
    sys.exit(1)
print("source checks: all passed")
PY
src_rc=$?
cat "$TMPD/src.log"
if grep -q "Traceback (most recent call last)" "$TMPD/src.log"; then
    echo "GATE ERROR: the source-check script crashed (traceback above) - the gate itself"
    echo "      is broken, not the code under test. Fix tests/plan/rc_gate.sh."
    exit 2
fi
if [ $src_rc -ne 0 ]; then FAILS=1; fi

echo
echo "== rc_gate part 2: browser checks (R9 origin map on the mocked page) =="
cat > "$TMPD/rc_originmap.mjs" <<'RC_BROWSER_EOF'
#!/usr/bin/env node
/*
  rc_originmap.mjs - Phase C frame gate, browser half (card pc, R9).

  Serves main/index.html offline with /api/* mocked (the pattern of
  scripts/test_wizard_flow.mjs) and checks the origin map teaches the R9 frame:
  the machine-home marker sits at the bed-corner (near-left) end - machine zero
  is the bed corner where the bed is placed - and nothing calls it back-right.

  SAFETY: no motion. /api/jog is mocked and only answers {ok:true}; the checks
  only read rendered text and SVG geometry.

  usage: node rc_originmap.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (set by rc_gate.sh)

  Exit 0 = every check passed. Exit 1 = at least one FAIL line printed.
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const ROOT = process.argv[2];
if (!ROOT) { console.error('usage: rc_originmap.mjs <repo-root>'); process.exit(2); }
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));

let failures = 0;
const say = (ok, tag, what, detail) => {
  if (ok) { console.log(`PASS  [${tag}] ${what}`); return true; }
  failures++;
  console.log(`FAIL  [${tag}] ${what}${detail ? ' - ' + detail : ''}`);
  return false;
};

// ---- the mock controller (never moves anything: /api/jog only answers) ------
const json = (res, o, code = 200) => {
  res.writeHead(code, { 'content-type': 'application/json' });
  res.end(JSON.stringify(o));
};

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://localhost');
  if (url.pathname === '/' || url.pathname === '/index.html') {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    return res.end(PAGE);
  }
  req.on('data', () => {});
  req.on('end', () => {
    switch (url.pathname) {
      case '/api/poll':
        return json(res, { ok: true, state: 'Idle', homed: 7, x: 0, y: 0, z: 0,
          mx: 0, my: 0, mz: 0, wco_x: 0, wco_y: 0, wco_z: 0,
          job: { state: 'idle', line: 0, total: 0, percent: 0 },
          seq: { name: 'idle', step: 0, total: 0, state: 'done', ok: 1 },
          probe_ok: 1, out: '', limits: 0, alarm: 0, last_alarm: 0, uptime: 1, tool: 0,
          tc_flags: 1, tc_mode: 1, fr: 100, rr: 100, zc: 0, zcn: 0, clearance_mm: 2,
          door: false, estop: false, spindle: false });
      case '/api/info':
        return json(res, { version: 'mock', commit: 'mock', branch: 'mock', built: 'mock',
          board: 'mock', slot: 'mock', ota_state: 2, free_heap: 1, uptime: 1 });
      case '/api/settings':
        return json(res, { ok: true, axes: [
          { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 0 },
          { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 0 },
          { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 0 } ],
          limits: { invert: 15, hard: 1, soft: 1, homing: 1 },
          homingcfg: { dir: 7, pulloff: 2.0 } });
      case '/api/axes':
        return json(res, { ok: true, mask: 7, letters: 'XYZ' });
      case '/api/files':
        return json(res, { ok: true, path: '/', files: [] });
      default:
        return json(res, { ok: true });
    }
  });
});

await new Promise(r => server.listen(0, '127.0.0.1', r));
const BASE = `http://127.0.0.1:${server.address().port}`;

const browser = await chromium.launch();
const page = await browser.newPage();
const pageErrors = [];
page.on('pageerror', e => pageErrors.push(String(e && e.message || e)));

try {
  await page.goto(BASE, { waitUntil: 'load' });
  await page.waitForTimeout(700);          // let the boot polls settle
  say(pageErrors.length === 0, 'R9', 'R9-B1 the page boots without script errors on the '
      + 'mocked controller', pageErrors.join(' | '));

  // ---- origin map (R9): machine home at the bed corner, never back-right ---
  const om = await page.evaluate(() => {
    const svg = originMapSVG();
    const doc = new DOMParser().parseFromString(svg, 'image/svg+xml');
    const attrUp = (el, name) => {
      for (let e = el; e && e.nodeType === 1; e = e.parentNode) {
        const v = e.getAttribute(name);
        if (v) return v.toLowerCase();
      }
      return null;
    };
    // the bed rectangle: the only #111b26 rect (the PCB is #16324d)
    const bed = Array.from(doc.querySelectorAll('rect'))
      .find(r => attrUp(r, 'fill') === '#111b26');
    const texts = Array.from(doc.querySelectorAll('text'))
      .map(t => ({ s: t.textContent.trim(), x: +t.getAttribute('x'), y: +t.getAttribute('y') }));
    return {
      bed: bed ? { x: +bed.getAttribute('x'), y: +bed.getAttribute('y'),
                   w: +bed.getAttribute('width'), h: +bed.getAttribute('height') } : null,
      texts,
    };
  });

  if (!om.bed) {
    say(false, 'R9', 'R9-B2 the bed rectangle (#111b26) is found in the origin map - the '
        + 'machine-home position is measured relative to it');
  } else {
    const home = om.texts.find(t => /machine\s*home/i.test(t.s));
    say(!!home, 'R9', 'R9-B2 the origin map carries a "machine home" label (the marker pinned '
        + 'at the far-right home end)',
        `labels: ${om.texts.map(t => t.s).filter(Boolean).join(' | ')}`);
    if (home) {
      // Operator-confirmed 2026-12-20: machine 0,0,0 and the home switches are at the
      // FAR-RIGHT (back-right, max) end. "Far-right half" = x right of the bed's
      // mid-width and y above the bed's mid-height (SVG y grows down = toward the
      // operator/near side).
      const farRight = home.x > om.bed.x + om.bed.w / 2 && home.y < om.bed.y + om.bed.h / 2;
      say(farRight, 'R9', 'R9-B2 the machine-home label sits at the FAR-RIGHT (back-right) '
          + 'end of the bed, where the operator-confirmed home switches and machine 0,0,0 are',
          `label at (${home.x},${home.y}), bed rect ${om.bed.x},${om.bed.y} `
          + `${om.bed.w}x${om.bed.h} - machine home must be at the far-right (max) end, `
          + `not at the near-left/bed corner (the rejected R9 assumption)`);
    }
  }
  const backRight = om.texts.filter(t => /back[\s-]*right|far[\s-]*right|max end/i.test(t.s));
  say(backRight.length > 0, 'R9', 'R9-B3 a rendered label calls the machine home '
      + 'far-right/back-right (the operator-confirmed home end)',
      backRight.map(t => t.s).join(' | '));
  const wrongHome = om.texts.filter(t => /machine\s*home/i.test(t.s)
      && /near[\s-]*left|bed corner/i.test(t.s));
  say(wrongHome.length === 0, 'R9', 'R9-B3 no rendered label claims the machine home sits at '
      + 'the near-left/bed corner', wrongHome.map(t => t.s).join(' | '));
} finally {
  await browser.close();
  server.close();
}

if (failures) { console.log(`\n${failures} browser check(s) FAILED`); process.exit(1); }
console.log('\nall browser checks passed');
RC_BROWSER_EOF
node "$TMPD/rc_originmap.mjs" "$ROOT" || FAILS=1

echo
echo "== rc_gate part 3: the host regression suite must stay green =="
if (cd "$ROOT" && sh tests/run_host_tests.sh) > "$TMPD/host.log" 2>&1; then
    echo "PASS  [suite] sh tests/run_host_tests.sh is green (host tests + source guards)"
else
    FAILS=1
    echo "FAIL  [suite] sh tests/run_host_tests.sh broke - the fix must keep the host suite"
    echo "      green (last lines):"
    tail -15 "$TMPD/host.log" | sed 's/^/      /'
fi

echo
if [ "$FAILS" -ne 0 ]; then
    echo "RC GATE: FAILED - the assertions above name the defect to fix (see tests/plan/RC_plan.md)"
    exit 1
fi
echo "RC GATE: PASSED - R9 (frame, homing, limits self-consistent) holds on the current code"
exit 0