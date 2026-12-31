#!/bin/sh
# ra_verify.sh - card `va` gate: independent verification of Phase A
# (orientation & work zero, requirements R1-R3).
#
#   bash tests/plan/ra_verify.sh
#
# Runs, in order, and exits 0 only if EVERY step is green:
#   1. tests/plan/ra_gate.sh           the plan's own gate (source + browser)
#   2. tests/run_host_tests.sh         host regression suite ("GUARD 33 ok")
#   3. tests/test_source_invariants.sh source guards          ("GUARD 33 ok")
#   4. scripts/test_wizard_flow.mjs    the page walkthrough: 168/172 with ONLY
#                                      the 4 known pre-existing failures (they
#                                      predate Phase A; RA_plan.md §1)
#   5. tests/plan/ra_spot.mjs          the tester's INDEPENDENT re-derivation
#                                      (own mock, own pixel measurements)
#   6. tests/plan/RA_report.md         exists, has a PASS verdict per case
#                                      (R1-1..R1-9, R2-1..R2-6, R3-1..R3-7)
#                                      and states the walkthrough baseline.
#
# The walkthrough exits 1 while those 4 failures exist, so step 4 judges the
# summary line and the failure list, not the exit code - and it fails on any
# failure that is not one of the 4 named ones.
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

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/ra_verify.XXXXXX") || exit 2
trap 'rm -rf "$TMPD"' EXIT INT TERM

# ---- environment pre-check: fail loudly, never with a missing tool --------
if ! command -v node >/dev/null 2>&1; then
    echo "ra_verify: node not found - cannot run the browser halves" >&2; exit 2
fi
if [ ! -f "$PLAYWRIGHT_MODULE" ]; then
    echo "ra_verify: playwright module missing at $PLAYWRIGHT_MODULE" >&2; exit 2
fi
if [ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]; then
    echo "ra_verify: browsers missing at $PLAYWRIGHT_BROWSERS_PATH" >&2; exit 2
fi

echo "################ 1/6  tests/plan/ra_gate.sh ################"
if bash tests/plan/ra_gate.sh >"$TMPD/gate.log" 2>&1; then
    tail -3 "$TMPD/gate.log"
    echo "PASS  step 1: ra_gate.sh exit 0"
else
    rc=$?
    tail -30 "$TMPD/gate.log"
    step_fail "ra_gate.sh exit $rc (see the FAIL lines above)"
fi

echo
echo "################ 2/6  tests/run_host_tests.sh ################"
if sh tests/run_host_tests.sh >"$TMPD/host.log" 2>&1; then
    if grep -q 'GUARD 33 ok, 0 failed' "$TMPD/host.log"; then
        tail -1 "$TMPD/host.log"
        echo "PASS  step 2: host tests exit 0 and all 33 guards ok"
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
# The 4 failures that predate Phase A (RA_plan.md §1). Anything else is a regression.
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
echo "################ 5/6  tests/plan/ra_spot.mjs (independent re-derivation) ################"
if node tests/plan/ra_spot.mjs "$ROOT" >"$TMPD/spot.log" 2>&1; then
    grep -E '^(PASS|FAIL) +\[R[123]\]' "$TMPD/spot.log" | tail -3
    echo "PASS  step 5: the independent spot-checks all held"
else
    rc=$?
    grep -E '^FAIL' "$TMPD/spot.log" | head -20
    step_fail "ra_spot.mjs exit $rc (an independent observation contradicts the plan)"
fi

echo
echo "################ 6/6  tests/plan/RA_report.md ################"
REPORT=tests/plan/RA_report.md
if [ ! -f "$REPORT" ]; then
    step_fail "$REPORT is missing - the card's verdict document was not written"
else
    # one PASS verdict per case in RA_plan.md §3-§5
    MISSING=""
    for c in R1-1 R1-2 R1-3 R1-4 R1-5 R1-6 R1-7 R1-8 R1-9 \
             R2-1 R2-2 R2-3 R2-4 R2-5 R2-6 \
             R3-1 R3-2 R3-3 R3-4 R3-5 R3-6 R3-7; do
        grep -Eq "^\|[[:space:]]*$c[[:space:]]*\|[^|]*PASS" "$REPORT" || MISSING="$MISSING $c"
    done
    if [ -n "$MISSING" ]; then
        step_fail "RA_report.md has no PASS verdict line for:$MISSING"
    else
        echo "PASS  RA_report.md: a PASS verdict for all 22 cases (R1-1..9, R2-1..6, R3-1..7)"
    fi
    for req in R1 R2 R3; do
        grep -Eq "^\|[[:space:]]*$req-[0-9]+[[:space:]]*\|[^|]*PASS" "$REPORT" ||
            step_fail "RA_report.md has no verdict line for requirement $req"
    done
    grep -q '168/172' "$REPORT" ||
        step_fail "RA_report.md does not state the walkthrough baseline 168/172"
    [ -z "$MISSING" ] && grep -q '168/172' "$REPORT" &&
        echo "PASS  RA_report.md: verdict per requirement and the 168/172 baseline are recorded"
fi

echo
if [ "$FAILS" -ne 0 ]; then
    echo "RA VERIFY: FAILED - $FAILS step(s) not green (see the STEP FAILED lines above)"
    exit 1
fi
echo "RA VERIFY: PASSED - ra_gate green, host + source guards green (33/33 each),"
echo "            walkthrough 168/172 with only the 4 known failures, independent"
echo "            spot-checks held, and RA_report.md carries a verdict per case."
exit 0
