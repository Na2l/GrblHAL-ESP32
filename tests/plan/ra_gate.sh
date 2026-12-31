#!/bin/sh
# ra_gate.sh - gate for kanban card `pa`: Phase A "orientation & work zero"
# (requirements R1-R3; the test plan with inputs/expected results is
# tests/plan/RA_plan.md).
#
#   bash tests/plan/ra_gate.sh
#
# Two halves, both offline, no network:
#   1. deterministic source checks - the R1 stale-convention removal, the R2
#      flip axis vs CAM/docs, the R3 non-regression pins (python3 only).
#   2. browser check on the mocked page - the R1/R3 four-view agreement:
#      origin map, board view (both renderers, real pcb-test-gen board),
#      jog pad and heightmap matrix/canvas must all use ONE convention:
#      X right, +Y away, far row at the top, origin near-left. Playwright
#      is driven through the two env vars below; the page is served with
#      /api/* mocked, the pattern of scripts/test_wizard_flow.mjs.
#
# Current code (pre-fix): exits 1 - every failing assertion names the
# requirement and the defect found (line numbers included), for the right
# reason, never via a crash. After the developer's fix (card ta): exits 0.
#
# The gate writes nothing outside a scratch dir under tests/plan that it
# removes on exit. Run `sh tests/run_host_tests.sh` alongside this gate: it
# must stay green (host regression suite, independent of this card).

set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
PLAN_DIR="$ROOT/tests/plan"
FAILS=0

# Browser environment (fixed locations inside /workspace).
export PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
export PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs

echo "== ra_gate part 1: source checks (R1/R2 textual orientation, R3 pins) =="
python3 - "$ROOT" <<'PY'
#!/usr/bin/env python3
"""ra_gate source half - deterministic orientation checks for card pa (R1/R2/R3).

Usage: python3 ra_gate_src.py <repo-root>
Prints one PASS/FAIL line per assertion; exit 1 if any FAIL. No production
code is read for anything but assertions: main/index.html, the CAM helper,
the wizard contract doc and the pcb-test-gen reference board.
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


idx = read("main/index.html")
lines = idx.split("\n")


def lineno(pos):
    return idx.count("\n", 0, pos) + 1


def hits(pattern, flags=0, limit=6):
    out = []
    for m in re.finditer(pattern, idx, flags):
        n = lineno(m.start())
        out.append((n, lines[n - 1].strip()[:90]))
        if len(out) >= limit:
            break
    return out


def region(name):
    """Top-level function body: from 'function <name>' to the next top-level function."""
    m = re.search(r"^(?:async )?function " + re.escape(name) + r"\b", idx, re.M)
    if not m:
        return None
    m2 = re.search(r"^(?:async )?function ", idx[m.end():], re.M)
    end = m.end() + m2.start() if m2 else len(idx)
    return idx[m.start():end]


def strings_of(code):
    """The human-facing text of a code region: its string literals joined."""
    parts = re.findall(r"'((?:[^'\\]|\\.)*)'", code)
    parts += re.findall(r'"((?:[^"\\]|\\.)*)"', code)
    parts += re.findall(r'`((?:[^`\\]|\\.)*)`', code, re.S)
    return " ".join(parts)


# ============================== R1 ===========================================
# R1 - zero at the front-left (bottom-left) corner, +Y away.

# R1-S1: the stale "back-left / farthest" convention is gone, everywhere
# (Set-WCS text, origin-map comment and caption).
seen = {}
for n, t in hits(r"back[-\u2013 ]left|farthest", re.I, limit=12):
    seen.setdefault(n, t)
stale = list(seen.items())
if not stale:
    ok("R1", "index.html no longer says back-left / farthest anywhere")
else:
    bad("R1", "index.html still carries the stale back-left/farthest convention "
              "(the zero is at the FAR corner, not the near one)",
        "; ".join("line %d: %s" % h for h in stale))

# R1-S2: the Set-WCS step text puts the corner at the front/near-left.
xy = region("wizXYStep")
if xy is None:
    bad("R1", "wizXYStep (the Set-WCS step) not found in index.html")
elif re.search(r"(front|near)[\s\u2013-]*left", xy, re.I):
    ok("R1", "Set-WCS step text puts the zero at the front-left (near) corner")
else:
    xyt = strings_of(xy)
    sent = next((s.strip() for s in re.split(r"(?<=[.])\s+", xyt) if "corner" in s.lower()), "")
    bad("R1", "Set-WCS step text does not put the zero at the front-left (near) corner "
              "- it must be the corner nearest the operator, on the left", sent[:120])

# R1-S3: +X right / +Y away survives in the same step text (no regression).
if xy and re.search(r"\+X[^.;]{0,40}right", xy) and re.search(r"\+Y[^.;]{0,40}away", xy):
    ok("R1", "Set-WCS step text keeps +X right / +Y away")
else:
    bad("R1", "Set-WCS step text lost the +X right / +Y away statement")

# R1-S4: the jog pad convention up=+Y, right=+X (index.html ~:3316).
jt = region("jogTemplateHTML") or ""
pad = {}
for m in re.finditer(r'<button[^>]*data-jogp="\$\{pfx\}\|([xy])\|(-?\d+)"[^>]*>(.{0,240}?)</button>',
                     jt, re.S):
    inner = m.group(3)
    arrow = next((a for a in ("\u2191", "\u2192", "\u2193", "\u2190") if a in inner), "?")
    letter = next((l for l in ("X", "Y") if ">" + l + "<" in inner), "?")
    pad[arrow + letter] = (m.group(1), m.group(2))
missing = [f"{a}={ax}{d}" for a, ax, d in
           [("\u2191", "y", "-1"), ("\u2192", "x", "1"),
            ("\u2193", "y", "1"), ("\u2190", "x", "-1")]
           if pad.get(a + ax.upper()) != (ax, d)]
if not missing:
    ok("R1", "jog pad: up=-Y (table away on the moving bed), right=+X, down=+Y, left=-X")
else:
    bad("R1", "jog pad lost the table-direction Y convention (up=-Y table away, down=+Y, right=+X, left=-X)",
        "missing: " + ", ".join(missing))

# R1-S5: the reference G-code: pcb-test-gen/top.nc is all-positive Y in
# 1.1534..61.4066 mm, and the copper fits inside the machine travel when
# zeroed at the corner.
top = read("pcb-test-gen/top.nc")
ys = []
xs = []
for ln in top.split("\n"):
    if not ln.strip() or ln.startswith("("):
        continue
    xs += [float(v) for v in re.findall(r"X(-?\d+(?:\.\d+)?)", ln)]
    ys += [float(v) for v in re.findall(r"Y(-?\d+(?:\.\d+)?)", ln)]
if len(ys) < 1000:
    bad("R1", "pcb-test-gen/top.nc could not be read as expected (no G-code XY found)")
elif min(ys) <= 0:
    bad("R1", "pcb-test-gen/top.nc has non-positive Y - the all-positive-Y reference changed",
        "min Y = %.4f" % min(ys))
elif abs(min(ys) - 1.1534) > 0.001 or abs(max(ys) - 61.4066) > 0.001:
    bad("R1", "pcb-test-gen/top.nc Y range drifted from the recorded 1.1534..61.4066 mm",
        "now %.4f..%.4f" % (min(ys), max(ys)))
elif max(xs) > 250 or max(ys) > 150:
    bad("R1", "pcb-test-gen/top.nc copper no longer fits the machine travel from the corner",
        "X..%.1f Y..%.1f" % (max(xs), max(ys)))
else:
    ok("R1", "pcb-test-gen/top.nc: all Y positive, %.4f..%.4f mm; copper inside travel" % (min(ys), max(ys)))

# R1-S6: the board-view overlays no longer anchor the origin at the
# "far-left corner" (the stale comment AND the maxy-anchored shift).
stale = hits(r"far[- ]left", re.I)
anchor = hits(r"marks\.board\.maxy - marks\.wcs\.y")
if not stale and not anchor:
    ok("R1", "board-view overlays no longer anchor the origin at the far-left corner")
else:
    d = "; ".join("line %d: %s" % h for h in stale[:3])
    if anchor:
        d += ("; " if d else "") + "origin still shifted to board.maxy: " + \
             "; ".join("line %d: %s" % h for h in anchor[:2])
    bad("R1", "board-view overlays still use the far-left corner convention", d)

# ============================== R2 ===========================================
# R2 - flip guidance names the real mirror axis (CAM: mirror bottom -axis X).

fg = read(os.path.join("pcb-toolpath-helper", "flatcam_gen.py"))
if "mirror bottom -axis X" in fg and re.search(r"flipped about X", fg):
    ok("R2", "CAM reference: flatcam_gen.py mirrors the bottom about X ('flipped about X')")
else:
    bad("R2", "CAM reference changed: flatcam_gen.py no longer mirrors the bottom about X")

doc = read(os.path.join("docs", "pcb-wizard.md"))
if "(mirrored in X)" in doc:
    ok("R2", "docs reference: pcb-wizard.md says bottom.nc is mirrored in X")
else:
    bad("R2", "docs reference changed: pcb-wizard.md no longer says bottom.nc is mirrored in X")

fl = region("wizFlipStep")
if fl is None:
    bad("R2", "wizFlipStep (the flip step) not found in index.html")
else:
    # R2-S3: no Y-mirror claim (the current text says "mirrored in Y ...
    # opposite side in Y"; CAM mirrors about X and flips Y about the outline).
    forbidden = ["mirrored in Y", "mirrored about Y", "flipped about Y",
                 "opposite side in Y", "-axis Y"]
    fltext = strings_of(fl)
    found = [p for p in forbidden if p.lower() in fltext.lower()]
    if not found:
        ok("R2", "flip step no longer claims a Y mirror axis")
    else:
        where = []
        for p_ in found:
            for n, _t in hits(re.escape(p_), 0, 2):
                where.append("%s (line %d)" % (p_, n))
        bad("R2", "flip step names the wrong mirror axis - CAM says 'mirror bottom -axis X' "
                  "(flatcam_gen.py:128, 'flipped about X') and docs/pcb-wizard.md:30 says "
                  "'mirrored in X'", "still claims: " + ", ".join(where))

    # R2-S4: the X mirror axis IS named, in CAM's or the docs' naming.
    if (re.search(r"mirror\w*[^.;]{0,40}?\bX\b", fltext, re.I)
            or re.search(r"\bX[- ]mirror", fltext, re.I)
            or re.search(r"-axis X", fltext)):
        ok("R2", "flip step names the real mirror axis (X)")
    else:
        bad("R2", "flip step does not name the mirror axis X that CAM and the docs use "
                  "('mirror bottom -axis X' / 'mirrored in X')")

    # R2-S5: the corner sentence exists, and is about the actual mirror axis
    # (an X-axis mirror flips Y or keeps the corner - it never moves it
    # sideways). Checked against the CAM output generated below.
    corner = next((s.strip() for s in re.split(r"(?<=[.])\s+", fltext) if "corner" in s.lower()), "")
    if not corner:
        bad("R2", "flip step gives the operator no corner instruction")
    elif re.search(r"side in X|left becomes right|right becomes left|opposite side in X",
                   corner, re.I):
        bad("R2", "flip corner sentence claims movement across X - the mirror is about the "
                  "X axis, which never moves the corner sideways", corner[:120])
    elif not re.search(r"\bY\b|same|front-left|near-left|does not move|stays", corner, re.I):
        bad("R2", "flip corner sentence is not derived from the mirror axis: it must say what "
                  "an X-axis mirror (Y flipped about the outline) does to the zero corner",
            corner[:120])
    else:
        ok("R2", "flip corner sentence agrees with an X-axis mirror")

# R2-S6: the CAM OUTPUT itself (generated, not prose): a two-sided project
# with an outline mirrors the bottom about X.
sys.path.insert(0, os.path.join(ROOT, "pcb-toolpath-helper"))
try:
    import types
    import flatcam_gen
    opts = types.SimpleNamespace(
        isotool=0.1, passes=1, overlap=0.1, isodia=0.1536, zcut=-0.1, zmove=0.8,
        feed=400, feedz=90, drillz=-1.7, dpp=0.5, travelz=5, toolchangez=10,
        rpm=10000, cutdia=0.8, margin=0, gapsize=2, cutz=-0.2,
        mirror_bottom=True, mirror_drills=False, single_used=False, copper_used="top",
        src="top")
    script = flatcam_gen.tcl_script(
        {"top": "top.gbr", "bottom": "bottom.gbr", "drill": "drills.xlr",
         "outline": "profile.gbr"}, "out", opts)
    m = re.search(r"mirror bottom -axis (\w+)", script)
    if m and m.group(1) == "X":
        ok("R2", "CAM output check: generated FlatCAM script mirrors the bottom about X "
                 "(the flip text must name this same axis)")
    else:
        bad("R2", "CAM output check: generated FlatCAM script does not mirror the bottom "
                  "about X", m.group(0) if m else "no mirror line at all")
except Exception as e:  # a broken gate must not crash: report it as a failure
    bad("R2", "CAM output check could not run", repr(e))

# ============================== R3 ===========================================
# R3 - one orientation convention everywhere; the existing orientation fixes
# at index.html:4321 (probe canvas) and :5880 (matrix stride) must not regress.

if re.search(r"n - 1 - iy", idx):
    ok("R3", "heightmap canvas still maps the far row to the top (n - 1 - iy)")
else:
    bad("R3", "heightmap canvas lost the far-row-at-top mapping (index.html:4321 fix regressed)")

if re.search(r"ix \* hm\.n \+ iy", idx):
    ok("R3", "heightmap matrix still reads z[ix * n + iy] (index.html:5880 fix kept)")
else:
    bad("R3", "heightmap matrix lost the ix*n+iy stride (index.html:5880 fix regressed)")

# The four-view agreement itself is the browser half of this gate
# (tests/plan/ra_gate.sh part 2), on the mocked page with the real
# pcb-test-gen board.

print()
if fails:
    print("source checks: %d FAILED" % fails)
    sys.exit(1)
print("source checks: all passed")
PY
if [ $? -ne 0 ]; then FAILS=1; fi

echo
echo "== ra_gate part 2: browser checks (R1/R3 four-view agreement, mocked page) =="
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
TMPD=$(mktemp -d "$PLAN_DIR/.ra_gate.XXXXXX") || {
    echo "GATE ERROR: cannot create a scratch dir under $PLAN_DIR"
    exit 2
}
trap 'rm -rf "$TMPD"' EXIT INT TERM
cat > "$TMPD/ra_browser.mjs" <<'RA_BROWSER_EOF'
#!/usr/bin/env node
/*
  ra_browser.mjs - Phase A orientation gate, browser half (card pa).

  Serves main/index.html offline with /api/* mocked (the pattern of
  scripts/test_wizard_flow.mjs) and checks the four views agree on ONE
  orientation convention: X right, +Y away, far row at the top, origin
  near-left (R1/R3), plus the jog-pad wiring end to end.

  usage: node ra_browser.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (set by ra_gate.sh)

  Exit 0 = every check passed. Exit 1 = at least one FAIL line printed.
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const ROOT = process.argv[2];
if (!ROOT) { console.error('usage: ra_browser.mjs <repo-root>'); process.exit(2); }
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));
const TOP_NC = fs.readFileSync(path.join(ROOT, 'pcb-test-gen', 'top.nc'));
const PROFILE_NC = fs.readFileSync(path.join(ROOT, 'pcb-test-gen', 'profile.nc'));

let failures = 0;
const say = (ok, tag, what, detail) => {
  if (ok) { console.log(`PASS  [${tag}] ${what}`); return true; }
  failures++;
  console.log(`FAIL  [${tag}] ${what}${detail ? ' - ' + detail : ''}`);
  return false;
};

// ---- the mock controller ----------------------------------------------------
// The asymmetric test map for the heightmap checks: z[ix*n+iy], n=2.
// ix=X (column), iy=Y (row): (ix0,iy0)=near-left ... (ix1,iy1)=far-right.
// Colours are spread so a flipped/transposed map cannot pass by luck:
//   0 -> blue (60,90,235)   55 -> teal (122,183,183)
//   110 -> yellow-green (183,183,122)   165 -> red (245,90,60)
const HM_TEST = { ok: true, state: 'ready', n: 2, count: 4,
                  z: [0, 55, 110, 165], x0: 0, y0: 0, dx: 10, dy: 10, wco_z: -90 };
const jogLog = [];

const json = (res, o, code = 200) => {
  res.writeHead(code, { 'content-type': 'application/json' });
  res.end(JSON.stringify(o));
};

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://localhost');
  const q = url.searchParams;
  if (url.pathname === '/' || url.pathname === '/index.html') {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    return res.end(PAGE);
  }
  let body = '';
  req.on('data', c => { body += c; });
  req.on('end', () => {
    switch (url.pathname) {
      case '/api/poll':
        return json(res, { ok: true, state: 'Idle', homed: 7,
          x: 0, y: 0, z: 0, mx: -2, my: -2, mz: -90.958,
          wco_x: -215, wco_y: -120, wco_z: -90.958,
          job: { state: 'idle', line: 0, total: 0, percent: 0 },
          seq: { name: 'idle', step: 0, total: 0, state: 'done', ok: 1 },
          probe_ok: 1, out: '', limits: 0, alarm: 0, last_alarm: 0,
          uptime: 1, tool: 0, tc_flags: 1, tc_mode: 1, fr: 100, rr: 100,
          zc: 0, zcn: 0, clearance_mm: 2, door: false, estop: false, spindle: false });
      case '/api/info':
        return json(res, { version: 'mock', commit: 'mock', branch: 'mock', built: 'mock',
          board: 'mock', slot: 'mock', ota_state: 2, free_heap: 1, uptime: 1 });
      case '/api/settings':
        return json(res, { ok: true, axes: [
          { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 1 },
          { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 1 },
          { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 1 } ],
          limits: { invert: 15, hard: 1, soft: 0, homing: 1 } });
      case '/api/heightmap':
        return json(res, HM_TEST);
      case '/api/axes':
        return json(res, { ok: true, mask: 7, letters: 'XYZ' });
      case '/api/files': {
        const d = q.get('path') || '/';
        if (d === '/relay4')
          return json(res, { ok: true, path: d, files: [
            { n: 'top.nc', s: TOP_NC.length, d: false },
            { n: 'profile.nc', s: PROFILE_NC.length, d: false },
            { n: 'bottom.nc', s: 64, d: false },
            { n: 'drills.nc', s: 64, d: false } ] });
        return json(res, { ok: true, path: d, files: [] });
      }
      case '/api/file': {
        const fp = q.get('path') || '';
        if (/\/top\.nc$/i.test(fp)) { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end(TOP_NC); }
        if (/\/profile\.nc$/i.test(fp)) { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end(PROFILE_NC); }
        if (/\/bottom\.nc$/i.test(fp)) { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end('G21\nG90\nG0 X0 Y0\nG1 X10 Y0\nG1 X10 Y10\nG1 X0 Y10\nG1 X0 Y0\n'); }
        if (/\/drills\.nc$/i.test(fp)) { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end('(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 1)\nG21\nG90\nG0 X1 Y1\nG1 Z-1.7\nG0 Z5\n'); }
        return json(res, { ok: false, msg: 'not found' }, 404);
      }
      case '/api/jog':
        jogLog.push(q.toString());
        return json(res, { ok: true });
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
  say(pageErrors.length === 0, 'R3', 'page boots without script errors',
      pageErrors.length ? pageErrors.join(' | ') : '');

  // ---- 1. origin map (R1 + R3): crosshair near-left, +Y away -------------
  const om = await page.evaluate(() => {
    const svg = originMapSVG();
    const doc = new DOMParser().parseFromString(svg, 'image/svg+xml');
    // a paint attribute may sit on the element or on an ancestor <g>
    const attrUp = (el, name) => {
      for (let e = el; e && e.nodeType === 1; e = e.parentNode) {
        const v = e.getAttribute(name);
        if (v) return v.toLowerCase();
      }
      return null;
    };
    // the PCB rectangle: the only #16324d rect
    const board = Array.from(doc.querySelectorAll('rect'))
      .find(r => attrUp(r, 'fill') === '#16324d');
    // the WCS crosshair: the only circle stroked green (#3ddc84)
    const cross = Array.from(doc.querySelectorAll('circle'))
      .find(c => attrUp(c, 'stroke') === '#3ddc84');
    // the operator figure: the yellow (#ffd166) circle
    const you = Array.from(doc.querySelectorAll('circle'))
      .find(c => attrUp(c, 'fill') === '#ffd166');
    const texts = Array.from(doc.querySelectorAll('text')).map(t => t.textContent.trim());
    return {
      board: board ? { x: +board.getAttribute('x'), y: +board.getAttribute('y'),
                       w: +board.getAttribute('width'), h: +board.getAttribute('height') } : null,
      cross: cross ? { cx: +cross.getAttribute('cx'), cy: +cross.getAttribute('cy') } : null,
      you: you ? { cy: +you.getAttribute('cy') } : null,
      texts,
    };
  });
  say(!!om.board, 'R1', 'origin map: the board rectangle is found');
  say(!!om.cross, 'R1', 'origin map: the WCS crosshair (green circle) is found');
  say(!!om.you, 'R1', 'origin map: the operator figure is found');
  if (om.board && om.you)
    say(om.you.cy > om.board.y + om.board.h, 'R1',
        'origin map: the operator is drawn on the NEAR side (below the board)',
        `you cy=${om.you.cy}, board bottom=${om.board.y + om.board.h}`);
  if (om.board && om.cross) {
    const nearLeft = om.cross.cx >= om.board.x - 2 && om.cross.cx <= om.board.x + om.board.w * 0.35
                  && om.cross.cy >= om.board.y + om.board.h * 0.65 && om.cross.cy <= om.board.y + om.board.h + 2;
    say(nearLeft, 'R1',
        'R1: origin map puts the crosshair at the NEAR-LEFT corner of the board',
        `crosshair at (${om.cross.cx},${om.cross.cy}), board rect ${om.board.x},${om.board.y} ${om.board.w}x${om.board.h} - it must sit at the corner closest to the operator, on the left`);
  }
  say(om.texts.some(t => t.includes('+Y')), 'R1',
      'origin map: an axis is labelled +Y (away from the operator)',
      `labels: ${om.texts.filter(t => /[XY]/.test(t)).join(',') || '(none)'}`);
  say(!om.texts.some(t => /−\s*Y|-\s*Y/.test(t)), 'R1',
      'origin map: no -Y label (the old drawing showed -Y toward the operator)',
      `labels: ${om.texts.join(',')}`);
  say(om.texts.some(t => t.includes('+X')), 'R1', 'origin map: an axis is labelled +X');

  // ---- 2. jog pad template (R1 + R3): up=-Y (table away on the moving bed), right=+X
  const jog = await page.evaluate(() => jogTemplateHTML('t', 'xy'));
  const arrows = {};
  for (const m of jog.matchAll(/data-jogp="t\|([xy])\|(-?\d+)"><span>([^<]+)<\/span><small[^>]*>([XY])</g))
    arrows[m[3] + m[4]] = { axis: m[1], dir: +m[2] };   // key by arrow char + letter
  const up = Object.entries(arrows).find(([, v]) => v.axis === 'y' && v.dir === -1);
  const right = Object.entries(arrows).find(([, v]) => v.axis === 'x' && v.dir === 1);
  const down = Object.entries(arrows).find(([, v]) => v.axis === 'y' && v.dir === 1);
  const left = Object.entries(arrows).find(([, v]) => v.axis === 'x' && v.dir === -1);
  say(!!up, 'R1', 'jog pad: the up arrow jogs -Y (table away on the moving bed)');
  say(!!right, 'R1', 'jog pad: the right arrow jogs +X');
  say(!!down && !!left, 'R1', 'jog pad: down (+Y, table toward) and left (-X) exist');
  const upKey = up && up[0], rightKey = right && right[0];
  say(!!upKey && upKey.startsWith('↑') && !!rightKey && rightKey.startsWith('→'), 'R1',
      'jog pad: -Y (table away) rides the up arrow and +X the right arrow',
      `-Y on ${upKey || '?'}, +X on ${rightKey || '?'}`);

  // ---- 3. jog pad end to end: clicking sends the right axis/direction -----
  jogLog.length = 0;
  await page.evaluate(() => { location.hash = '#/move'; });
  await page.waitForTimeout(400);
  await page.click('[data-jogp="mv|y|-1"]');
  await page.click('[data-jogp="mv|x|1"]');
  await page.waitForTimeout(200);
  const upHit = jogLog.some(s => /(^|&)axis=y(&|$)/.test(s) && /[&?]d=-1\.000/.test(s));
  const rightHit = jogLog.some(s => /(^|&)axis=x(&|$)/.test(s) && /[&?]d=1\.000/.test(s));
  say(upHit, 'R1', 'jog pad: clicking the up button sends a -Y jog (table away) to the controller',
      `jog calls: ${jogLog.join(' ; ') || '(none)'}`);
  say(rightHit, 'R1', 'jog pad: clicking the right button sends a +X jog to the controller',
      `jog calls: ${jogLog.join(' ; ') || '(none)'}`);

  // ---- 4. board view (R1 + R3): the real pcb-test board, both renderers --
  // Marks mirror the real wizard preview (wizPreviewLayers): work origin
  // zeroed at the corner, no bed, no traced box. The copper of pcb-test-gen
  // (x 3.65..76.15, y 1.15..61.41, all positive) must render with the origin
  // at the NEAR-LEFT: copper up (away) and right of the green crosshair,
  // which itself sits in the bottom-left of the view.
  for (const mode of ['new', 'old']) {
    const bv = await page.evaluate(({ gcodeText, m }) => {
      const tp0 = parseToolpath(gcodeText);
      if (!tp0) return { error: 'parseToolpath returned null on pcb-test-gen/top.nc' };
      const c = document.createElement('canvas');
      c.width = 560; c.height = 320;
      if (m === 'new') c.__paintNew = true;
      const tp = Object.assign({}, tp0, { color: '#4f9cf9', name: 'top' });
      repaintCanvas(c, [tp], { wcs: { x: 0, y: 0 }, pos: { mx: 0, my: 0, x: 0, y: 0 },
                                board: null, noBoardRect: true });
      const W = c.width, H = c.height;
      const d = c.getContext('2d').getImageData(0, 0, W, H).data;
      const isGreen = i => d[i + 1] > 140 && d[i + 1] - d[i] > 50 && d[i + 1] - d[i + 2] > 30;
      // the crosshair's 24 px horizontal bar: the longest green run in a row
      let best = { run: 0, x: 0, y: 0 };
      for (let y = 0; y < H; y++) {
        let run = 0, start = 0;
        for (let x = 0; x <= W; x++) {
          const on = x < W && isGreen((y * W + x) * 4);
          if (on) { if (run === 0) start = x; run++; }
          if (!on && run > best.run) best = { run, x: start + (run - 1) / 2, y };
          if (!on) run = 0;
        }
      }
      // copper centroid (blue #4f9cf9 cuts; rapids are grey, excluded)
      let n = 0, sx = 0, sy = 0;
      for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
        const i = (y * W + x) * 4;
        if (d[i + 2] > 150 && d[i + 2] - d[i] > 60 && d[i + 2] - d[i + 1] > 30) { n++; sx += x; sy += y; }
      }
      return { cross: best.run >= 15 ? best : null, copper: n > 500 ? { cx: sx / n, cy: sy / n, n } : null,
               W, H };
    }, { gcodeText: TOP_NC.toString(), m: mode });
    const tag = 'R1+R3';
    if (bv.error) { say(false, tag, `board view (${mode} renderer): the page parses pcb-test-gen/top.nc`, bv.error); continue; }
    say(!!bv.cross, tag, `board view (${mode} renderer): the green WCS crosshair is drawn`,
        bv.cross ? '' : 'no green cross found on the canvas');
    say(!!bv.copper, tag, `board view (${mode} renderer): the board copper is drawn`,
        bv.copper ? '' : 'no copper pixels found');
    if (bv.cross && bv.copper) {
      say(bv.copper.cx > bv.cross.x + 5, tag,
          `board view (${mode} renderer): copper extends to the RIGHT of the origin (+X)`,
          `copper cx=${bv.copper.cx.toFixed(1)}, crosshair x=${bv.cross.x.toFixed(1)}`);
      say(bv.copper.cy < bv.cross.y - 5, tag,
          `board view (${mode} renderer): copper extends AWAY from the origin (+Y up the screen)`,
          `copper cy=${bv.copper.cy.toFixed(1)}, crosshair y=${bv.cross.y.toFixed(1)} - the copper must sit on the far side of the origin, not between the origin and the operator`);
      say(bv.cross.y > bv.H * 0.55, tag,
          `board view (${mode} renderer): the origin sits at the NEAR side (bottom) of the view`,
          `crosshair y=${bv.cross.y.toFixed(1)} of ${bv.H} - the near-left corner must be at the bottom of the screen`);
      say(bv.cross.x < bv.W * 0.45, tag,
          `board view (${mode} renderer): the origin sits on the LEFT of the view`,
          `crosshair x=${bv.cross.x.toFixed(1)} of ${bv.W}`);
    }
  }

  // ---- 5. heightmap matrix (R3, no regression of the :5880 fix) ----------
  const cells = await page.evaluate(() => {
    HM = { ok: true, state: 'ready', n: 3, count: 9,
           z: [0, 1, 2, 10, 11, 12, 20, 21, 22] };   // z[ix*n+iy], ix=X col, iy=Y row
    hmRender();
    const g = document.getElementById('hmmatrix');
    return g ? Array.from(g.children).map(c => c.textContent) : null;
  });
  say(Array.isArray(cells) && cells.length === 9, 'R3', 'heightmap matrix: 3x3 grid rendered');
  if (Array.isArray(cells) && cells.length === 9) {
    // z[ix*n+iy]: far-left=(ix0,iy2)=2, far-right=(ix2,iy2)=22,
    //             near-left=(ix0,iy0)=0, near-right=(ix2,iy0)=20.
    // Far row at the top: row 0 of the DOM must be the FAR side.
    say(cells[0] === '+2.00', 'R3',
        'heightmap matrix: top-left cell is the FAR-LEFT point (iy=n-1, ix=0)',
        `got ${cells[0]}, expected +2.00`);
    say(cells[2] === '+22.00', 'R3',
        'heightmap matrix: top-right cell is the FAR-RIGHT point',
        `got ${cells[2]}, expected +22.00`);
    say(cells[6] === '+0.00', 'R3',
        'heightmap matrix: bottom-left cell is the NEAR-LEFT point (origin side)',
        `got ${cells[6]}, expected +0.00`);
    say(cells[8] === '+20.00', 'R3',
        'heightmap matrix: bottom-right cell is the NEAR-RIGHT point',
        `got ${cells[8]}, expected +20.00`);
  }

  // ---- 6. heightmap probe canvas (R3, no regression of the :4321 fix) ----
  const hmPix = await page.evaluate(async () => {
    let c = document.getElementById('wizhm');
    if (!c) { c = document.createElement('canvas'); c.id = 'wizhm'; c.width = 300; c.height = 300;
              document.body.appendChild(c); }
    await wizHmPaint('wizhm', 'no-info-id', 'no-live-id');
    const d = c.getContext('2d').getImageData(0, 0, 300, 300).data;
    const sample = (x, y) => { let r = 0, g = 0, b = 0, n = 0;
      for (let dy = -3; dy <= 3; dy++) for (let dx = -3; dx <= 3; dx++) {
        const i = ((y + dy) * 300 + (x + dx)) * 4; r += d[i]; g += d[i + 1]; b += d[i + 2]; n++; }
      return [r / n, g / n, b / n]; };
    // n=2, pad=16, cell=134: cell centres (83,83) (217,83) (83,217) (217,217)
    return { tl: sample(83, 83), tr: sample(217, 83), bl: sample(83, 217), br: sample(217, 217) };
  });
  // z=[0,55,110,165], z[ix*2+iy]: far row (iy=1) must be at the TOP:
  //   top-left = z[0*2+1] = 55 teal (122,183,183), top-right = z[1*2+1] = 165 red,
  //   bottom-left = z[0] = 0 blue (60,90,235), bottom-right = z[2] = 110 yellow-green.
  say(hmPix.tl[1] > 150 && hmPix.tl[2] > 150 && hmPix.tl[0] > 80 && hmPix.tl[0] < 170, 'R3',
      'heightmap canvas: the FAR-LEFT point (z=55, teal) is drawn top-left',
      `rgb(${hmPix.tl.map(v => v.toFixed(0)).join(',')})`);
  say(hmPix.tr[0] > 190 && hmPix.tr[1] < 140 && hmPix.tr[2] < 120, 'R3',
      'heightmap canvas: the FAR-RIGHT point (highest, z=165) is drawn top-right (red)',
      `rgb(${hmPix.tr.map(v => v.toFixed(0)).join(',')})`);
  say(hmPix.bl[2] > 170 && hmPix.bl[0] < 110 && hmPix.bl[1] < 150, 'R3',
      'heightmap canvas: the NEAR-LEFT point (z=0, blue) is drawn bottom-left',
      `rgb(${hmPix.bl.map(v => v.toFixed(0)).join(',')})`);
  say(hmPix.br[0] > 150 && hmPix.br[1] > 150 && hmPix.br[2] < 160, 'R3',
      'heightmap canvas: the NEAR-RIGHT point is drawn bottom-right (yellow-green)',
      `rgb(${hmPix.br.map(v => v.toFixed(0)).join(',')})`);
} finally {
  await browser.close();
  server.close();
}

if (failures) { console.log(`\n${failures} browser check(s) FAILED`); process.exit(1); }
console.log('\nall browser checks passed');
RA_BROWSER_EOF
node "$TMPD/ra_browser.mjs" "$ROOT" || FAILS=1

echo
if [ "$FAILS" -ne 0 ]; then
    echo "RA GATE: FAILED - the assertions above name the defect to fix (see tests/plan/RA_plan.md)"
    exit 1
fi
echo "RA GATE: PASSED - R1/R2/R3 hold on the current code"
exit 0
