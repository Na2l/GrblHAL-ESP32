#!/bin/sh
# rb_gate.sh - gate for kanban card `pb`: Phase B "heightmap correctness & safety"
# (requirements R4-R8; the test plan with inputs/expected results is
# tests/plan/RB_plan.md).
#
#   bash tests/plan/rb_gate.sh
#
# Four parts, all offline, no network, everything under /workspace:
#   1. deterministic source checks (python3): the R4 phantom-field removal pin, the
#      R5 bench-inject safety pins, the R6/R7 plugin-wiring pins and the R8 arc
#      routing contract.
#   2. host seam tests (cc): tests/test_rb_resume.c (R6) and tests/test_rb_comp.c
#      (R7) compiled against main/heightmap.c + main/heightmap_math.c, plus the R5
#      shipping-default compile check. Today both seam tests fail to COMPILE because
#      the seam they test does not exist yet - a missing-symbol failure (the compiler
#      names the seam), the expected pre-fix reason. The gate verifies that exact
#      failure reason; any other compile failure is a GATE ERROR (exit 2). After the
#      developer's fix (card tb) they compile and their assertions must pass.
#   3. browser check on the mocked page (R4): the run-page heightmap note must show
#      the real grid size (n) and the real z spread from /api/heightmap, never the
#      phantom 5x5 / 0.00. Playwright is driven through the two env vars below; the
#      page is served with /api/* mocked, the pattern of scripts/test_wizard_flow.mjs.
#   4. the host regression suite: sh tests/run_host_tests.sh must stay green.
#
# Current code (pre-fix): exits 1 - every failing assertion names the requirement and
# the defect found (file:line included), for the right reason, never via a crash.
# After the developer's fix (card tb): exits 0.
#
# The new tests are deliberately NOT wired into tests/run_host_tests.sh (that suite
# must stay green today); tb wires them in as part of the fix. This gate compiles
# them itself.
#
# The gate writes nothing outside a scratch dir under tests/plan that it removes on
# exit. Run `sh tests/run_host_tests.sh` alongside this gate: it must stay green
# (host regression suite, independent of this card).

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
if ! command -v cc >/dev/null 2>&1; then
    echo "GATE ERROR: cc is not on PATH - the seam tests cannot compile"
    exit 2
fi

TMPD=$(mktemp -d "$PLAN_DIR/.rb_gate.XXXXXX") || {
    echo "GATE ERROR: cannot create a scratch dir under $PLAN_DIR"
    exit 2
}
trap 'rm -rf "$TMPD"' EXIT INT TERM

echo "== rb_gate part 1: source checks (R4 phantom fields, R5 inject safety, R6/R7 wiring, R8 arcs) =="
python3 - "$ROOT" <<'PY'
#!/usr/bin/env python3
"""rb_gate source half - deterministic checks for card pb (R4-R8).

Usage: python3 rb_gate_src.py <repo-root>
Prints one PASS/FAIL line per assertion; exit 1 if any FAIL. Production code is read
for nothing but assertions. The pinned contracts are tests/plan/RB_plan.md sections
2-6; every FAIL names the requirement and the concrete defect (file:line + what is
wrong).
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
    """The body of the function whose definition matches def_re (brace matching that
    skips strings, char literals and comments). Returns (body, def_line) or (None, None)."""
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


# ============================== R4 ===========================================
# R4 - the run-page heightmap line shows real values. The API (heightmap.c
# heightmap_json) answers n/count/x0/y0/dx/dy/wco_z/ref_z/z[]; hm.nx/hm.ny/hm.spread
# do not exist, so hmRunNote (index.html:4643-4651) always shows "5x5 points,
# spread 0.00". The fix reads the real fields; the phantom READS must be gone.
# Comments are stripped first: naming the retired fields in a comment is fine, the
# note must simply not read them.

def strip_comments(text):
    """Drop JS // and /* */ comments and HTML <!-- --> comments, keeping strings
    (a phantom field read inside a string literal would still be flagged) and keeping
    every newline, so line numbers stay identical to the real file."""
    out = []
    i = 0
    n = len(text)
    in_str = None
    while i < n:
        c = text[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if c == in_str:
                in_str = None
            i += 1
            continue
        if c in ("'", '"', "`"):
            in_str = c
            out.append(c)
            i += 1
            continue
        if text.startswith("<!--", i):
            j = text.find("-->", i)
            j = n if j < 0 else j + 3
            out.append("\n" * text.count("\n", i, j))
            i = j
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue                      # the terminating newline is appended by the main loop
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
            continue
        out.append(c)
        i += 1
    return "".join(out)


idx = read("main/index.html")
idx_code = strip_comments(idx)
idx_lines = idx_code.split("\n")
seen = {}
for m in re.finditer(r"hm\.nx|hm\.ny|hm\.spread", idx_code):
    n = line_no(idx_code, m.start())
    seen.setdefault(n, idx_lines[n - 1].strip()[:90])
phantom = sorted(seen.items())
if not phantom:
    ok("R4", "index.html no longer reads the phantom fields hm.nx / hm.ny / hm.spread")
else:
    bad("R4", "index.html still reads the phantom fields - the API (main/heightmap.c:203-252 "
              "heightmap_json) never sends hm.nx / hm.ny / hm.spread, so the run-page note can "
              "only ever show the 5x5 / 0.00 fallback; the fix must read n for the grid size and "
              "compute spread = max(z) - min(z) from the finite z[] values (RB_plan.md §2)",
        "; ".join("line %d: %s" % h for h in phantom))

# ============================== R5 ===========================================
# R5 - bench inject unreachable in production, never mid-job. my_machine.h:94 ships
# HM_TEST_INJECT=1; the inject handler (ui.c:1805-1839, inside #if HM_TEST_INJECT)
# has no idle check while the load handler above it refuses with "machine not idle"
# unless state_get() == STATE_IDLE (ui.c:1791-1792).

mm = read("main/my_machine.h")
mm_lines = mm.split("\n")
defines = []
for n, ln in enumerate(mm_lines, 1):
    m = re.match(r"\s*#\s*define\s+HM_TEST_INJECT\s+(\S+)", ln)
    if m:
        defines.append((n, m.group(1), ln.strip()))
nonzero = [d for d in defines if d[1] not in ("0", "(0)")]
ui = read("main/ui.c")
ui_overrides = [(n, ln.strip()) for n, ln in enumerate(ui.split("\n"), 1)
                if re.search(r"#\s*(define|undef)\s+HM_TEST_INJECT\b", ln)]
if not nonzero and not ui_overrides:
    ok("R5", "my_machine.h leaves HM_TEST_INJECT at 0 by default and ui.c does not "
             "redefine it (the shipping default is off)")
else:
    d = ""
    if nonzero:
        d += "; ".join("main/my_machine.h:%d: %s - the shipping default must be 0 "
                       "(a bench hook is not a feature; RB_plan.md §3 pins the #ifndef "
                       "guard form so a bench build can still override with -D)"
                       % (h[0], h[2]) for h in nonzero)
    if ui_overrides:
        d += ("; " if d else "") + "; ".join("main/ui.c:%d: %s - the default must come "
                                              "from the header only" % h for h in ui_overrides)
    bad("R5", "the bench inject hook is switched ON in shipping builds", d)

# The inject action handler must stay entirely inside the #if HM_TEST_INJECT region,
# so the shipping default compiles it out (regression pin).
region = None
ui_lines = ui.split("\n")
start = None
for n, ln in enumerate(ui_lines):
    if re.match(r"\s*#\s*if\s+HM_TEST_INJECT\b", ln):
        start = n
        break
if start is None:
    bad("R5", "the #if HM_TEST_INJECT region is gone from main/ui.c - the inject handler "
              "must stay compiled out of shipping builds via that guard (RB_plan.md §3)")
else:
    depth = 0
    end = start
    for n in range(start, len(ui_lines)):
        if re.match(r"\s*#\s*(if|ifdef|ifndef)\b", ui_lines[n]):
            depth += 1
        elif re.match(r"\s*#\s*endif\b", ui_lines[n]):
            depth -= 1
            if depth == 0:
                end = n
                break
    region = "\n".join(ui_lines[start:end + 1])
    outside = [(n + 1, ui_lines[n].strip()[:90]) for n in range(len(ui_lines))
               if (n < start or n > end) and '"inject"' in ui_lines[n]]
    if not outside:
        ok("R5", "the inject action (\"inject\") appears only inside the #if HM_TEST_INJECT "
                 "region (ui.c:%d-%d) - the shipping default compiles it out" % (start + 1, end + 1))
    else:
        bad("R5", "the inject action exists outside the #if HM_TEST_INJECT guard, so it "
                  "reaches shipping builds even with the default off",
            "; ".join("line %d: %s" % h for h in outside))

    # The handler gains the same idle guard the load handler has (ui.c:1791-1792).
    if re.search(r"STATE_IDLE", region) and re.search(r"not idle", region, re.I):
        ok("R5", "the inject handler refuses when the machine is not idle, like the load "
                 "handler (ui.c:1791-1792)")
    else:
        bad("R5", "the inject handler (main/ui.c:%d-%d) has NO idle check: it builds and "
                  "completes a map at any machine state, mid-job included - it must refuse "
                  "with the same state_get() != STATE_IDLE / \"machine not idle\" guard the "
                  "load handler uses (ui.c:1791-1792, RB_plan.md §3)" % (start + 1, end + 1))

# ============================== R6 ===========================================
# R6 - resume must not mix geometries. The plugin's resume block (heightmap_plugin.c
# :700-714) validates only n/count, while the traverse uses the CURRENT hm_area
# (:635-648, :837) and heightmap_resume_begin() (heightmap.c:79-87) keeps the STORED
# geometry. The pinned fix refuses a differing area through the seam
# heightmap_resume_begin_ex()/heightmap_geometry_matches() (RB_plan.md §4).

hmc = read("main/heightmap_plugin.c")
if "heightmap_resume_begin_ex" in hmc:
    ok("R6", "the plugin calls the geometry-checked seam heightmap_resume_begin_ex()")
else:
    bad("R6", "the plugin never calls the geometry-checked seam: heightmap_plugin.c:700-714 "
              "still validates only live->n == n && count>0 && count<n*n and calls "
              "heightmap_resume_begin(), while the traverse uses the CURRENT hm_area "
              "(main/heightmap_plugin.c:635-648, :837) and the stored geometry is kept "
              "(main/heightmap.c:79-87) - two geometries can mix in one map. The fix must "
              "call heightmap_resume_begin_ex(x0, y0, stepx, stepy) and branch on "
              "Heightmap_Resume_Geometry (RB_plan.md §4)")

if "Heightmap_Resume_Geometry" in hmc:
    ok("R6", "the plugin branches on the refusal result Heightmap_Resume_Geometry")
else:
    bad("R6", "the plugin never references Heightmap_Resume_Geometry - a geometry-checked "
              "resume that ignores its refusal result still mixes geometries "
              "(RB_plan.md §4)")

m = re.search(r"heightmap_resume_begin_ex\s*\(", hmc)
if m:
    call_line = line_no(hmc, m.start())
    lines = hmc.split("\n")
    lo, hi = max(0, call_line - 31), min(len(lines), call_line + 30)
    window = "\n".join(lines[lo:hi])
    has_msg = re.search(r"hm_report_msg|report_message|LG_[EWID]\s*\(", window) is not None
    has_reason = (re.search(r"resum", window, re.I) is not None
                  and re.search(r"refus|differ|chang|geometry", window, re.I) is not None)
    if has_msg and has_reason:
        ok("R6", "the resume refusal is explained to the operator with a message naming "
                 "the resume (near main/heightmap_plugin.c:%d)" % call_line)
    else:
        bad("R6", "the resume refusal gives the operator no clear reason: within 30 lines of "
                  "the heightmap_resume_begin_ex() call (main/heightmap_plugin.c:%d) there is "
                  "no operator message naming the resume and the refusal/changed area "
                  "(RB_plan.md §4 pins \"refuses with a clear reason\")" % call_line)
else:
    bad("R6", "the resume refusal gives the operator no clear reason: there is no "
              "heightmap_resume_begin_ex() call site in main/heightmap_plugin.c to report "
              "from (RB_plan.md §4)")

# ============================== R7 ===========================================
# R7 - compensation failures visible, not silent. hm_mc_line (heightmap_plugin.c
# :495-507) fails open on NaN/implausible offsets with no counter, and the verdict
# (ui.c:269-282) reports only applied moves. The pinned fix extracts the decision
# (hm_comp_decide) and counts skips per job (heightmap_skip_note/count/reset),
# reported in the JOB verdict (RB_plan.md §5).

if "hm_comp_decide" in hmc:
    ok("R7", "the compensation hook decides through the pure seam hm_comp_decide()")
else:
    bad("R7", "main/heightmap_plugin.c:495-507 hm_mc_line still decides inline and fails "
              "SILENTLY: on a failed lookup, a NaN offset or |offset| >= 5 it runs the move "
              "uncorrected (line 507) with no counter - the fix must consult hm_comp_decide() "
              "and count every fail-open skip (RB_plan.md §5)")

if "heightmap_skip_note" in hmc:
    ok("R7", "the compensation hook records fail-open moves with heightmap_skip_note()")
else:
    bad("R7", "no fail-open move is ever counted: main/heightmap_plugin.c never calls "
              "heightmap_skip_note(), so skipped compensation stays invisible (RB_plan.md §5)")

comp_reset, comp_reset_line = function_body(hmc, r"void\s+heightmap_comp_reset\s*\(\s*void\s*\)",
                                            "heightmap_comp_reset")
if comp_reset and "heightmap_skip_reset" in comp_reset:
    ok("R7", "heightmap_comp_reset() zeroes the skip counter - skips are counted per job")
else:
    bad("R7", "heightmap_comp_reset() (main/heightmap_plugin.c%s) does not call "
              "heightmap_skip_reset(): the skip count would accumulate across jobs instead of "
              "being per job (RB_plan.md §5)" % (":%d" % comp_reset_line if comp_reset_line else ""))

uic = read("main/ui.c")
verdict, verdict_line = function_body(uic, r"static\s+void\s+ui_job_finished\s*\(\s*void\s*\)",
                                      "ui_job_finished")
if verdict and "heightmap_skip_count" in verdict and re.search(r"skip", verdict, re.I):
    ok("R7", "the job verdict (ui_job_finished) reports the skip count")
else:
    bad("R7", "the job verdict never mentions skipped moves: ui_job_finished() "
              "(main/ui.c%s) reports only heightmap_comp_count() applied moves + range - a "
              "job whose every offset was rejected reads \"no compensation applied\" with no "
              "hint that a map WAS in effect. The fix extends the JOB message with the skip "
              "count via heightmap_skip_count() (RB_plan.md §5)"
        % (":%d" % verdict_line if verdict_line else " not found"))

# ============================== R8 ===========================================
# R8 - (latent) arcs bypass compensation. mc_arc (motion_control.c:229) calls the
# DIRECT mc_line at :375/:381, bypassing the grbl.mc_line hook the plugin installs
# (heightmap_plugin.c:510-515), while G0/G1 go through grbl.mc_line (gcode.c
# :4781/:4796) and ARE compensated. Pinned fix (RB_plan.md §6, option A): the arc's
# internal line calls route through the hookable grbl.mc_line pointer.

moc = read("main/grbl/motion_control.c")
arc_body, arc_line = function_body(moc, r"status_code_t\s+mc_arc\s*\(", "mc_arc")
if arc_body is None:
    bad("R8", "mc_arc not found in main/grbl/motion_control.c - cannot check the arc routing "
              "contract (RB_plan.md §6)")
else:
    if "grbl.mc_line" in arc_body:
        ok("R8", "mc_arc routes its segments through the hookable grbl.mc_line pointer")
    else:
        bad("R8", "mc_arc (main/grbl/motion_control.c:%d) calls the DIRECT mc_line for its "
                  "segments, bypassing the grbl.mc_line hook installed by "
                  "main/heightmap_plugin.c:510-515 - G2/G3 runs uncorrected while G0/G1 are "
                  "compensated. The pinned fix (option A, RB_plan.md §6): both internal line "
                  "calls dispatch through grbl.mc_line" % (arc_line or 0))

    bare = []
    for m in re.finditer(r"(?<![.\w])mc_line\s*\(", arc_body):
        ln = arc_line + arc_body[:m.start()].count("\n")
        text = moc.split("\n")[ln - 1]
        if "grbl.mc_line" not in text:
            bare.append((ln, text.strip()[:90]))
    if not bare:
        ok("R8", "no unguarded bare mc_line() call remains inside mc_arc (guarded fallbacks "
                 "on a grbl.mc_line line are allowed)")
    else:
        bad("R8", "mc_arc still calls the bare mc_line() for its segments - those moves skip "
                  "the compensation hook entirely (RB_plan.md §6)",
            "; ".join("main/grbl/motion_control.c:%d: %s" % h for h in bare))

gcode = read("main/grbl/gcode.c")
n_arc = len(re.findall(r"grbl\.mc_arc\s*\(", gcode))
n_line = len(re.findall(r"grbl\.mc_line\s*\(", gcode))
if n_arc >= 1 and n_line >= 2:
    ok("R8", "G2/G3 still enter through grbl.mc_arc (%d hit) and G0/G1 through grbl.mc_line "
             "(%d hits) in main/grbl/gcode.c - the compensated entry points are intact"
        % (n_arc, n_line))
else:
    bad("R8", "the gcode dispatch changed: grbl.mc_arc hits %d (want >= 1, gcode.c:4814) and "
              "grbl.mc_line hits %d (want >= 2, gcode.c:4781/4796) - the arc/line entry points "
              "must stay on the hookable layer" % (n_arc, n_line))

print()
if fails:
    print("source checks: %d FAILED" % fails)
    sys.exit(1)
print("source checks: all passed")
PY
if [ $? -ne 0 ]; then FAILS=1; fi

echo
echo "== rb_gate part 2: host seam tests (R6 resume geometry, R7 comp decision) + the R5 default compile check =="

# ---- R5: the shipping default compiles the bench inject out -------------------
# With no external -D, my_machine.h must leave HM_TEST_INJECT evaluating to 0, so the
# #if HM_TEST_INJECT branch (the inject handler, ui.c:1805-1839) is not compiled and
# the action is not registered in shipping builds (RB_plan.md §3).
cat > "$TMPD/rb_inject_default.c" <<'RB_INJECT_EOF'
/* rb_gate R5: with the shipping default (no -D flags) the bench inject hook must be
   compiled out: HM_TEST_INJECT evaluates to 0 after including my_machine.h. */
#include "my_machine.h"
#if HM_TEST_INJECT
#error "RBCHECK: HM_TEST_INJECT is not 0 by default - the bench inject hook would ship"
#endif
int main(void) { return 0; }
RB_INJECT_EOF
if cc -std=c99 -Wall -Wextra -Werror -I "$ROOT/main" "$TMPD/rb_inject_default.c" \
        -o "$TMPD/rb_inject_default" > "$TMPD/rb_inject_default.log" 2>&1; then
    echo "PASS  [R5] the shipping default (no -D) compiles with HM_TEST_INJECT == 0 - the "
    echo "      inject branch is compiled out of shipping builds"
else
    if grep -q "RBCHECK" "$TMPD/rb_inject_default.log"; then
        FAILS=1
        echo "FAIL  [R5] main/my_machine.h:94 - HM_TEST_INJECT defaults to 1, so the bench "
        echo "      inject handler (main/ui.c:1805-1839, no idle check) is compiled into "
        echo "      shipping builds; the shipping default must be 0 (RB_plan.md §3)"
    else
        echo "GATE ERROR: the R5 default check failed to compile for an unexpected reason:"
        sed 's/^/      /' "$TMPD/rb_inject_default.log"
        exit 2
    fi
fi

# ---- R6/R7: the seam host tests -----------------------------------------------
# run_seam <tag> <test source> <binary> <defect text> <expected missing symbol>...
# A compile failure is the EXPECTED pre-fix failure only when the compiler names every
# expected missing symbol (the E0432/E0433-class discipline, RB_plan.md); anything
# else is a gate error, never a requirement failure.
run_seam () {
    tag=$1; src=$2; bin=$3; defect=$4; shift 4
    if ! cc -std=c99 -Wall -Wextra -Werror -I "$ROOT/main" "$ROOT/tests/$src" \
            "$ROOT/main/heightmap.c" "$ROOT/main/heightmap_math.c" -lm \
            -o "$TMPD/$bin" > "$TMPD/$bin.log" 2>&1; then
        unexplained=""
        for sym in "$@"; do
            grep -q -- "$sym" "$TMPD/$bin.log" || unexplained="$unexplained $sym"
        done
        if [ -n "$unexplained" ]; then
            echo "GATE ERROR: tests/$src failed to compile, but not for the expected "
            echo "      missing-symbol reason (symbols never named: $unexplained):"
            sed 's/^/      /' "$TMPD/$bin.log" | head -15
            exit 2
        fi
        FAILS=1
        echo "FAIL  [$tag] $defect"
        echo "      (tests/$src fails to compile because the seam does not exist yet - the"
        echo "       compiler names the missing symbols $*. That is the expected pre-fix"
        echo "       failure; card tb implements the seam per tests/plan/RB_plan.md.)"
    else
        if "$TMPD/$bin" > "$TMPD/$bin.out" 2>&1; then
            echo "PASS  [$tag] tests/$src compiles against main/heightmap.c +"
            echo "      main/heightmap_math.c and every assertion passes"
        else
            FAILS=1
            echo "FAIL  [$tag] tests/$src compiled but an assertion failed:"
            grep "FAIL" "$TMPD/$bin.out" | sed 's/^/      /'
        fi
    fi
}

r6_defect="R6: resume can mix geometries - main/heightmap.c:79-87 heightmap_resume_begin() keeps the STORED geometry while the plugin's traverse uses the CURRENT hm_area (main/heightmap_plugin.c:635-648, :837) and the resume block (:700-714) validates only n/count; the pinned geometry-checked seam (heightmap_geometry_matches / heightmap_resume_begin_ex, RB_plan.md §4) does not exist"
run_seam R6 test_rb_resume.c rb_resume "$r6_defect" \
    heightmap_geometry_matches heightmap_resume_begin_ex

r7_defect="R7: compensation failures are silent - main/heightmap_plugin.c:495-507 hm_mc_line runs moves uncorrected on a NaN/implausible offset with no counter, and the job verdict (main/ui.c:269-282) reports only applied moves; the pinned decision seam (hm_comp_decide / heightmap_skip_note/count/reset, RB_plan.md §5) does not exist"
run_seam R7 test_rb_comp.c rb_comp "$r7_defect" \
    hm_comp_decide heightmap_skip_note heightmap_skip_count heightmap_skip_reset

echo
echo "== rb_gate part 3: browser checks (R4 run-page note, mocked page) =="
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
cat > "$TMPD/rb_runnote.mjs" <<'RB_BROWSER_EOF'
#!/usr/bin/env node
/*
  rb_runnote.mjs - Phase B run-page note gate, browser half (card pb, R4).

  Serves main/index.html offline with /api/* mocked (the pattern of
  scripts/test_wizard_flow.mjs) and checks the run-page heightmap note shows the
  REAL values from /api/heightmap: the grid size from n, the spread from the finite
  z[] values - never the phantom "5x5 / spread 0.00" the buggy hmRunNote renders.

  usage: node rb_runnote.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (set by rb_gate.sh)

  Exit 0 = every check passed. Exit 1 = at least one FAIL line printed.
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const ROOT = process.argv[2];
if (!ROOT) { console.error('usage: rb_runnote.mjs <repo-root>'); process.exit(2); }
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));

let failures = 0;
const say = (ok, tag, what, detail) => {
  if (ok) { console.log(`PASS  [${tag}] ${what}`); return true; }
  failures++;
  console.log(`FAIL  [${tag}] ${what}${detail ? ' - ' + detail : ''}`);
  return false;
};

// ---- the mock controller ----------------------------------------------------
// The ready map is a 3x3 grid whose z spread is 12.34 mm (max 12.34, min 0): a note
// showing "5x5" or "0.00" is the phantom-field bug, and the real fix must show the
// map's own n and spread. The no-map payload is what /api/heightmap really answers
// with no map (ui.c:1736-1740): {"ok":true,"state":"empty"}.
const HM_READY_3x3 = { ok: true, state: 'ready', n: 3, count: 9, x0: 0, y0: 0, dx: 10, dy: 10,
                       wco_z: -90, ref_z: -90.5, z: [0, 1, 2, 3, 4, 5, 6, 7, 12.34] };
const HM_EMPTY = { ok: true, state: 'empty' };
const HM_PROBING = { ok: true, state: 'probing', n: 3, count: 2, x0: 0, y0: 0, dx: 10, dy: 10,
                     wco_z: -90, ref_z: 0, z: [0.1, 0.2, null, null, null, null, null, null, null] };
let hmMock = HM_READY_3x3;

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
        return json(res, { ok: true, state: 'Idle', homed: 7, x: 0, y: 0, z: 0, mx: -2, my: -2,
          mz: -90.958, wco_x: -215, wco_y: -120, wco_z: -90.958,
          job: { state: 'idle', line: 0, total: 0, percent: 0 },
          seq: { name: 'idle', step: 0, total: 0, state: 'done', ok: 1 },
          probe_ok: 1, out: '', limits: 0, alarm: 0, last_alarm: 0, uptime: 1, tool: 0,
          tc_flags: 1, tc_mode: 1, fr: 100, rr: 100, zc: 0, zcn: 0, clearance_mm: 2,
          door: false, estop: false, spindle: false });
      case '/api/info':
        return json(res, { version: 'mock', commit: 'mock', branch: 'mock', built: 'mock',
          board: 'mock', slot: 'mock', ota_state: 2, free_heap: 1, uptime: 1 });
      case '/api/heightmap':
        return json(res, hmMock);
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

// Runs the page's own hmRunNote() into a #runhmnote element and returns what it wrote.
const runNote = () => page.evaluate(async () => {
  let el = document.getElementById('runhmnote');
  if (!el) { el = document.createElement('div'); el.id = 'runhmnote'; document.body.appendChild(el); }
  el.textContent = '';
  await hmRunNote();
  return el.textContent;
});

try {
  await page.goto(BASE, { waitUntil: 'load' });
  await page.waitForTimeout(700);          // let the boot polls settle
  say(pageErrors.length === 0, 'R4', 'the page boots without script errors on the mocked controller',
      pageErrors.join(' | '));

  // ---- case 1 (R4-2): a READY map with a known n and a known nonzero spread ----
  hmMock = HM_READY_3x3;
  const note = await runNote();
  say(/3\s*[xX×]\s*3/.test(note), 'R4',
      'run-page note: the grid size comes from the API field n (3x3)',
      `note reads: ${JSON.stringify(note)} - it must show the map's real 3x3 grid, never a fallback`);
  say(note.includes('12.34'), 'R4',
      'run-page note: the spread is the real max(z)-min(z) over the finite z[] values (12.34)',
      `note reads: ${JSON.stringify(note)} - the spread must be the mocked map's own z spread, never 0.00`);
  say(!/5\s*[xX×]\s*5/.test(note), 'R4',
      'run-page note: no phantom 5x5 fallback', `note reads: ${JSON.stringify(note)}`);
  say(!note.includes('0.00'), 'R4',
      'run-page note: a map with a nonzero spread never reads spread 0.00',
      `note reads: ${JSON.stringify(note)}`);
  say(!/no map/i.test(note), 'R4',
      'run-page note: a ready map is not reported as off', `note reads: ${JSON.stringify(note)}`);

  // ---- case 2 (R4-3): the real no-map payload -> the off line ----------------
  hmMock = HM_EMPTY;
  const note2 = await runNote();
  say(/\boff\b/.test(note2) && /no map/i.test(note2), 'R4',
      'run-page note: state "empty" (the API no-map answer) shows the off line',
      `note reads: ${JSON.stringify(note2)}`);

  // ---- case 3 (R4-4): probing (state != ready) -> the off line ---------------
  hmMock = HM_PROBING;
  const note3 = await runNote();
  say(/\boff\b/.test(note3) && /no map/i.test(note3), 'R4',
      'run-page note: state "probing" (not ready) shows the off line',
      `note reads: ${JSON.stringify(note3)}`);
} finally {
  await browser.close();
  server.close();
}

if (failures) { console.log(`\n${failures} browser check(s) FAILED`); process.exit(1); }
console.log('\nall browser checks passed');
RB_BROWSER_EOF
node "$TMPD/rb_runnote.mjs" "$ROOT" || FAILS=1

echo
echo "== rb_gate part 4: the host regression suite must stay green =="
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
    echo "RB GATE: FAILED - the assertions above name the defect to fix (see tests/plan/RB_plan.md)"
    exit 1
fi
echo "RB GATE: PASSED - R4..R8 hold on the current code"
exit 0