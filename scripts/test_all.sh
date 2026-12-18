#!/bin/sh
# Every test, in one go. Run this before committing anything.
#   scripts/test_all.sh
set -eu
cd "$(dirname "$0")/.."

echo "== host tests (C) =="
tests/run_host_tests.sh

echo
echo "== CAM helper tests =="
( cd pcb-toolpath-helper && python3 test_helper.py | tail -2 )

echo
echo "== wizard walkthrough (real browser, mocked controller) =="
export PLAYWRIGHT_MODULE="${PLAYWRIGHT_MODULE:-/tmp/pw.mjs}"
export PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
node scripts/test_wizard_flow.mjs > /tmp/walkthrough.log 2>&1 || { tail -20 /tmp/walkthrough.log; echo "WALKTHROUGH FAILED"; exit 1; }
tail -2 /tmp/walkthrough.log

echo
echo "== page sweep: every page, every control, UI command -> G-code map =="
node scripts/test_all_pages.mjs > /tmp/pagesweep.log 2>&1 || { tail -12 /tmp/pagesweep.log; echo "PAGE SWEEP FAILED"; exit 1; }
tail -2 /tmp/pagesweep.log

echo
echo "ALL TESTS PASSED"
