#!/bin/sh
# rb_verify.sh - card `vb` gate: independent verification of Phase B
# (heightmap correctness & safety, requirements R4-R8).
#
#   bash tests/plan/rb_verify.sh
#
# Runs, in order, and exits 0 only if EVERY step is green:
#   1. tests/plan/rb_gate.sh           the plan's own gate (source + seam + browser + suite)
#   2. tests/run_host_tests.sh         host regression suite ("GUARD 33 ok, 0 failed"),
#                                      now including tests/test_rb_resume.c + test_rb_comp.c
#   3. tests/test_source_invariants.sh source guards          ("GUARD 33 ok, 0 failed")
#   4. scripts/test_wizard_flow.mjs    the page walkthrough: 168/172 with ONLY the 4 known
#                                      pre-existing failures (they predate Phase B; the new
#                                      baseline recorded in tests/plan/RB_report.md)
#   5. tests/plan/rb_spot.mjs          the tester's INDEPENDENT re-derivation (own mock,
#                                      own C harnesses, own source pins) for R4-R8
#   6. tests/plan/RB_report.md         exists, has a PASS verdict per case
#                                      (R4-1..R4-4, R5-1..R5-4, R6-1..R6-7, R7-1..R7-7,
#                                      R8-1..R8-3) and states the walkthrough baseline.
#
# The walkthrough exits 1 while those 4 failures exist, so step 4 judges the summary line
# and the failure list, not the exit code - and it fails on any failure that is not one of
# the 4 named ones.
#
# Sets the Playwright environment itself (both paths live under /workspace/.tools).
# Writes nothing outside a scratch dir it removes on exit. No network.

set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT" || exit 1

export PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
export PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs

FAILS=0
step_fail () { echo "STEP FAILED: $*"; FAILS=$((FAILS + 1)); }

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/rb_verify.XXXXXX") || exit 2
trap 'rm -rf "$TMPD"' EXIT INT TERM

# ---- environment pre-check: fail loudly, never with a missing tool --------
if ! command -v node >/dev/null 2>&1; then
    echo "rb_verify: node not found - cannot run the browser halves" >&2; exit 2
fi
if ! command -v cc >/dev/null 2>&1; then
    echo "rb_verify: cc not found - cannot compile the seam/spot harnesses" >&2; exit 2
fi
if [ ! -f "$PLAYWRIGHT_MODULE" ]; then
    echo "rb_verify: playwright module missing at $PLAYWRIGHT_MODULE" >&2; exit 2
fi
if [ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]; then
    echo "rb_verify: browsers missing at $PLAYWRIGHT_BROWSERS_PATH" >&2; exit 2
fi

echo "################ 1/6  tests/plan/rb_gate.sh ################"
if bash tests/plan/rb_gate.sh >"$TMPD/gate.log" 2>&1; then
    tail -3 "$TMPD/gate.log"
    echo "PASS  step 1: rb_gate.sh exit 0"
else
    rc=$?
    tail -30 "$TMPD/gate.log"
    step_fail "rb_gate.sh exit $rc (see the FAIL lines above)"
fi

echo
echo "################ 2/6  tests/run_host_tests.sh ################"
if sh tests/run_host_tests.sh >"$TMPD/host.log" 2>&1; then
    if grep -q 'GUARD 33 ok, 0 failed' "$TMPD/host.log"; then
        tail -1 "$TMPD/host.log"
        # the two Phase B seam tests must have actually run inside the suite
        if grep -q 'resume with the SAME geometry is allowed' "$TMPD/host.log" &&
           grep -q 'decision: a failed surface lookup skips' "$TMPD/host.log"; then
            echo "PASS  step 2: host tests exit 0, all 33 guards ok, and the R6/R7 seam tests ran"
        else
            step_fail "host tests exit 0 but the R6/R7 seam tests (test_rb_resume / test_rb_comp) did not run"
        fi
    else
        tail -5 "$TMPD/host.log"
        step_fail "host tests exit 0 but the 'GUARD 33 ok, 0 failed' summary is missing"
    fi
else
    rc=$?
    tail -30 "$TMPD/host.log"
    step_fail "run_host_tests.sh exit $rc"
fi

echo
echo "################ 3/6  tests/test_source_invariants.sh ################"
if sh tests/test_source_invariants.sh >"$TMPD/inv.log" 2>&1; then
    if grep -q 'GUARD 33 ok, 0 failed' "$TMPD/inv.log"; then
        tail -1 "$TMPD/inv.log"
        echo "PASS  step 3: source invariants exit 0 and all 33 guards ok"
    else
        tail -5 "$TMPD/inv.log"
        step_fail "source invariants exit 0 but the 'GUARD 33 ok, 0 failed' summary is missing"
    fi
else
    rc=$?
    grep 'GUARD FAIL' "$TMPD/inv.log" | head -20
    step_fail "test_source_invariants.sh exit $rc"
fi

echo
echo "################ 4/6  scripts/test_wizard_flow.mjs (walkthrough) ################"
# The 4 failures that predate Phase B. Anything else is a regression.
cat >"$TMPD/failed.expected" <<'EOF'
change bit shows the diameter the CAM assumed
the halt dialog is anchored at the bottom so it cannot hide the canvas
heightmap: probe carries centre and size
heightmap: area comes from the copper layer and fits inside it
EOF
sort -o "$TMPD/failed.expected" "$TMPD/failed.expected"

node scripts/test_wizard_flow.mjs >"$TMPD/wiz.log" 2>&1
WIZ_RC=$?
SUMMARY=$(grep -E '^[0-9]+/[0-9]+ page checks passed$' "$TMPD/wiz.log" | tail -1)
echo "walkthrough exit $WIZ_RC, summary: ${SUMMARY:-'(no summary line - the run died)'}"
if [ -z "$SUMMARY" ]; then
    tail -20 "$TMPD/wiz.log"
    step_fail "the walkthrough printed no summary line (crash or early exit)"
else
    if [ "$SUMMARY" != "168/172 page checks passed" ]; then
        grep -E '^FAIL' "$TMPD/wiz.log" | head -10
        step_fail "walkthrough summary is '$SUMMARY', expected '168/172 page checks passed'"
    else
        echo "PASS  walkthrough: 168/172 page checks passed"
    fi
    # the failure list must be exactly the 4 known ones - no more, no less
    sed -n 's/^failed: //p' "$TMPD/wiz.log" | tail -1 | tr ',' '\n' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' |
        sed '/^$/d' | sort >"$TMPD/failed.actual"
    if diff -u "$TMPD/failed.expected" "$TMPD/failed.actual" >"$TMPD/failed.diff" 2>&1; then
        echo "PASS  walkthrough: the only failures are the 4 known pre-existing ones"
        sed 's/^/        - /' "$TMPD/failed.expected"
    else
        echo "--- expected failures (-) vs what the walkthrough reported (+)"
        cat "$TMPD/failed.diff"
        step_fail "the walkthrough failure list is not the 4 known pre-existing failures"
    fi
fi

echo
echo "################ 5/6  tests/plan/rb_spot.mjs (independent re-derivation) ################"
if node tests/plan/rb_spot.mjs "$ROOT" >"$TMPD/spot.log" 2>&1; then
    grep -E '^(PASS|FAIL) +\[R[4-8]\]' "$TMPD/spot.log" | tail -3
    N=$(grep -c '^PASS' "$TMPD/spot.log")
    echo "PASS  step 5: the independent spot-checks all held ($N observations)"
else
    rc=$?
    grep -E '^FAIL' "$TMPD/spot.log" | head -20
    step_fail "rb_spot.mjs exit $rc (an independent observation contradicts the plan)"
fi

echo
echo "################ 6/6  tests/plan/RB_report.md ################"
REPORT=tests/plan/RB_report.md
if [ ! -f "$REPORT" ]; then
    step_fail "$REPORT is missing - the card's verdict document was not written"
else
    # one PASS verdict per case in RB_plan.md sections 2-6
    MISSING=""
    for c in R4-1 R4-2 R4-3 R4-4 \
             R5-1 R5-2 R5-3 R5-4 \
             R6-1 R6-2 R6-3 R6-4 R6-5 R6-6 R6-7 \
             R7-1 R7-2 R7-3 R7-4 R7-5 R7-6 R7-7 \
             R8-1 R8-2 R8-3; do
        grep -Eq "^\|[[:space:]]*$c[[:space:]]*\|[^|]*PASS" "$REPORT" || MISSING="$MISSING $c"
    done
    if [ -n "$MISSING" ]; then
        step_fail "RB_report.md has no PASS verdict line for:$MISSING"
    else
        echo "PASS  RB_report.md: a PASS verdict for all 25 cases (R4-1..R8-3)"
    fi
    for req in R4 R5 R6 R7 R8; do
        grep -Eq "^\|[[:space:]]*$req-[0-9]+[[:space:]]*\|[^|]*PASS" "$REPORT" ||
            step_fail "RB_report.md has no verdict line for requirement $req"
    done
    grep -q '168/172' "$REPORT" ||
        step_fail "RB_report.md does not state the walkthrough baseline 168/172"
    [ -z "$MISSING" ] && grep -q '168/172' "$REPORT" &&
        echo "PASS  RB_report.md: verdict per requirement and the 168/172 baseline are recorded"
fi

echo
if [ "$FAILS" -ne 0 ]; then
    echo "RB VERIFY: FAILED - $FAILS step(s) not green (see the STEP FAILED lines above)"
    exit 1
fi
echo "RB VERIFY: PASSED - rb_gate green, host + source guards green (33/33 each),"
echo "            walkthrough 168/172 with only the 4 known failures, independent"
echo "            spot-checks held, and RB_report.md carries a verdict per case."
exit 0