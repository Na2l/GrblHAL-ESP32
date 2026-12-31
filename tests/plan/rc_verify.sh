#!/bin/sh
# rc_verify.sh - card `vc` gate: independent verification of Phase C
# (machine coordinate frame & limits, requirement R9 - the final card of the flow).
#
#   bash tests/plan/rc_verify.sh
#
# Runs, in order, and exits 0 only if EVERY step is green:
#   1. tests/plan/rc_gate.sh           the plan's own gate (source + browser + suite)
#   2. tests/run_host_tests.sh         host regression suite ("GUARD 33 ok, 0 failed")
#   3. tests/test_source_invariants.sh source guards          ("GUARD 33 ok, 0 failed")
#   4. scripts/test_wizard_flow.mjs    the page walkthrough: 168/172 with ONLY the 4 known
#                                      pre-existing failures (baseline recorded in
#                                      tests/plan/RC_report.md; the 4 predate Phase C)
#   5. tests/plan/rc_spot.mjs          the tester's INDEPENDENT re-derivation (own host
#                                      C TU through the real driver.h macro chain, own
#                                      mocked page, own SVG measurement, own command
#                                      captures, own source pins) for R9
#   6. tests/plan/RC_report.md         exists, has a PASS verdict per case
#                                      (R9-1..R9-18, R9-B1..R9-B3), states the device
#                                      checklist status (PENDING-OPERATOR until the
#                                      operator runs RC_device.md after the reflash) and
#                                      the walkthrough baseline.
#
# The walkthrough exits 1 while those 4 failures exist, so step 4 judges the summary line
# and the failure list, not the exit code - and it fails on any failure that is not one of
# the 4 named ones.
#
# Sets the Playwright environment itself (both paths live under /workspace/.tools).
# Writes nothing outside a scratch dir it removes on exit. No network, no machine: the
# walkthrough and the spot harness run against mocked controllers only.

set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT" || exit 1

export PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
export PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs

FAILS=0
step_fail () { echo "STEP FAILED: $*"; FAILS=$((FAILS + 1)); }

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/rc_verify.XXXXXX") || exit 2
trap 'rm -rf "$TMPD"' EXIT INT TERM

# ---- environment pre-check: fail loudly, never with a missing tool --------
if ! command -v node >/dev/null 2>&1; then
    echo "rc_verify: node not found - cannot run the browser halves" >&2; exit 2
fi
if ! command -v cc >/dev/null 2>&1; then
    echo "rc_verify: cc not found - cannot compile the spot harness's macro TU" >&2; exit 2
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "rc_verify: python3 not found - the gate's source half cannot run" >&2; exit 2
fi
if [ ! -f "$PLAYWRIGHT_MODULE" ]; then
    echo "rc_verify: playwright module missing at $PLAYWRIGHT_MODULE" >&2; exit 2
fi
if [ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]; then
    echo "rc_verify: browsers missing at $PLAYWRIGHT_BROWSERS_PATH" >&2; exit 2
fi

echo "################ 1/6  tests/plan/rc_gate.sh ################"
if bash tests/plan/rc_gate.sh >"$TMPD/gate.log" 2>&1; then
    tail -3 "$TMPD/gate.log"
    echo "PASS  step 1: rc_gate.sh exit 0"
else
    rc=$?
    tail -30 "$TMPD/gate.log"
    step_fail "rc_gate.sh exit $rc (see the FAIL lines above)"
fi

echo
echo "################ 2/6  tests/run_host_tests.sh ################"
if sh tests/run_host_tests.sh >"$TMPD/host.log" 2>&1; then
    if grep -q 'GUARD 33 ok, 0 failed' "$TMPD/host.log"; then
        tail -1 "$TMPD/host.log"
        echo "PASS  step 2: host tests exit 0, all 33 guards ok"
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
# The 4 failures that predate Phase C. Anything else is a regression.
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
echo "################ 5/6  tests/plan/rc_spot.mjs (independent re-derivation) ################"
if node tests/plan/rc_spot.mjs "$ROOT" >"$TMPD/spot.log" 2>&1; then
    grep -E '^(PASS|FAIL) +\[R9' "$TMPD/spot.log" | tail -3
    N=$(grep -c '^PASS' "$TMPD/spot.log")
    echo "PASS  step 5: the independent spot-checks all held ($N observations)"
else
    rc=$?
    grep -E '^FAIL' "$TMPD/spot.log" | head -20
    step_fail "rc_spot.mjs exit $rc (an independent observation contradicts the plan)"
fi

echo
echo "################ 6/6  tests/plan/RC_report.md ################"
REPORT=tests/plan/RC_report.md
if [ ! -f "$REPORT" ]; then
    step_fail "$REPORT is missing - the card's verdict document was not written"
else
    # one PASS verdict per case in RC_plan.md section 4 (R9-1..R9-18 + the B checks)
    MISSING=""
    for c in R9-1 R9-2 R9-3 R9-4 R9-5 R9-6 R9-7 R9-8 R9-9 R9-10 \
             R9-11 R9-12 R9-13 R9-14 R9-15 R9-16 R9-17 R9-18 \
             R9-B1 R9-B2 R9-B3; do
        grep -Eq "^\|[[:space:]]*$c[[:space:]]*\|[^|]*PASS" "$REPORT" || MISSING="$MISSING $c"
    done
    if [ -n "$MISSING" ]; then
        step_fail "RC_report.md has no PASS verdict line for:$MISSING"
    else
        echo "PASS  RC_report.md: a PASS verdict for all 21 cases (R9-1..R9-18, R9-B1..B3)"
    fi
    grep -q '168/172' "$REPORT" ||
        step_fail "RC_report.md does not state the walkthrough baseline 168/172"
    grep -q 'PENDING-OPERATOR' "$REPORT" ||
        step_fail "RC_report.md does not record the device-checklist status (PENDING-OPERATOR)"
    grep -Eqi 'reflash|rebuild.*flash|flash.*reflash' "$REPORT" ||
        step_fail "RC_report.md does not state the reflash prerequisite"
    [ -z "$MISSING" ] && grep -q '168/172' "$REPORT" && grep -q 'PENDING-OPERATOR' "$REPORT" &&
        echo "PASS  RC_report.md: verdict per case, the 168/172 baseline, the device status and the reflash prerequisite are recorded"
fi

echo
if [ "$FAILS" -ne 0 ]; then
    echo "RC VERIFY: FAILED - $FAILS step(s) not green (see the STEP FAILED lines above)"
    exit 1
fi
echo "RC VERIFY: PASSED - rc_gate green, host + source guards green (33/33 each),"
echo "            walkthrough 168/172 with only the 4 known failures, independent"
echo "            spot-checks held, and RC_report.md carries a verdict per case."
echo "            Device acceptance (tests/plan/RC_device.md) remains PENDING-OPERATOR:"
echo "            the my_machine.h overrides take effect only after rebuilding + flashing."
exit 0