#!/usr/bin/env node
/*
  rb_spot.mjs - INDEPENDENT re-derivation of Phase B (card `vb`), requirements R4-R8.

  This is the tester's own harness. It does NOT call tests/plan/rb_gate.sh and does
  not reuse its harness or its numbers: it brings its own mocked controller (a
  different grid size and a different z spread than the gate's), its own host C
  harnesses compiled against main/heightmap.c + main/heightmap_math.c with DIFFERENT
  seed geometry/plane than tests/test_rb_*.c, and its own source pins. Numbers are
  printed, not just PASS lines, because they are quoted in tests/plan/RB_report.md.

  What it re-derives
    R4  run-page note: with /api/heightmap mocked to a READY n=4 map whose z spread is
        7.35 (and a second READY n=2 map, spread 3.50), the note hmRunNote() renders must
        show exactly that grid size and that spread - never the phantom 5x5 / 0.00. The
        no-map payload and a probing (not ready) payload must show the off line. A ready
        reply with no finite z must not crash (defensive).
    R5  bench inject: with the shipping default (no -D) a host TU that #errors on
        HM_TEST_INJECT must COMPILE (default is 0, so the inject branch is compiled out);
        main/ui.c must not redefine HM_TEST_INJECT; the "inject" action must sit only
        inside the #if HM_TEST_INJECT region; and that region must carry the
        state_get() != STATE_IDLE / "machine not idle" refusal.
    R6  resume geometry: my own 3x3 plane (z = 10 + 0.3*ix - 0.1*iy, geometry 2/3/4/4).
        A differing-area resume is refused (state + points + geometry untouched); a
        matching resume proceeds and the completed map interpolates to my hand-derived
        bilinear values; the 1e-3 mm tolerance holds; no-map answers NoMap.
    R7  comp decision: hm_comp_decide's table (lookup fail / NaN / +-inf -> Skip_NaN;
        |off| >= 5 -> Skip_Large; plausible -> Apply) and the per-job skip counter
        (only skips count, reset zeroes it, heightmap_init zeroes it).
    R8  arc routing: the mc_arc body dispatches BOTH internal line calls through
        grbl.mc_line and no bare mc_line( remains; gcode.c still enters arcs through
        grbl.mc_arc and lines through grbl.mc_line.

  usage: node tests/plan/rb_spot.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (rb_verify.sh sets both)

  Exit 0 = every spot-check held. Exit 1 = a contradicting observation.
*/

import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';

const ROOT = process.argv[2] || path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');

let fails = 0;
const say = (ok, tag, what, detail) => {
  console.log(`${ok ? 'PASS' : 'FAIL'}  [${tag}] ${what}${detail ? '  -> ' + detail : ''}`);
  if (!ok) fails++;
  return ok;
};
const obs = (s) => console.log('      ' + s);

const readSrc = (rel) => fs.readFileSync(path.join(ROOT, rel), 'utf8');
const TMPD = fs.mkdtempSync(path.join(os.tmpdir(), 'rb_spot.'));

/* Brace-match a function body (skipping strings, char literals and comments) given a
   signature regex; returns the body from its opening "{" or null. My own extractor, so
   the wiring pins below do not borrow the gate's. */
function funcBody(src, sigRe) {
  const idx = src.search(sigRe);
  if (idx < 0) return null;
  const start = src.indexOf('{', idx);
  if (start < 0) return null;
  let i = start, depth = 0, inStr = false, inChr = false;
  while (i < src.length) {
    const c = src[i];
    if (inStr) { if (c === '\\') i += 2; else { if (c === '"') inStr = false; i++; } continue; }
    if (inChr) { if (c === '\\') i += 2; else { if (c === "'") inChr = false; i++; } continue; }
    if (c === '"') { inStr = true; i++; continue; }
    if (c === "'") { inChr = true; i++; continue; }
    if (c === '/' && src[i + 1] === '/') { while (i < src.length && src[i] !== '\n') i++; continue; }
    if (c === '/' && src[i + 1] === '*') { const j = src.indexOf('*/', i + 2); i = j < 0 ? src.length : j + 2; continue; }
    if (c === '{') depth++;
    else if (c === '}') { depth--; if (depth === 0) return src.slice(start, i + 1); }
    i++;
  }
  return null;
}

/* Compile+run one host C harness against main/heightmap.c + main/heightmap_math.c.
   Emits one say() per PASS/FAIL line the harness prints, plus a section verdict. */
function runC(tag, name, csrc) {
  const cfile = path.join(TMPD, name + '.c');
  const bin = path.join(TMPD, name);
  fs.writeFileSync(cfile, csrc);
  const cp = spawnSync('cc',
    ['-std=c99', '-Wall', '-Wextra', '-Werror', '-I', path.join(ROOT, 'main'),
     cfile, path.join(ROOT, 'main', 'heightmap.c'), path.join(ROOT, 'main', 'heightmap_math.c'),
     '-lm', '-o', bin],
    { encoding: 'utf8' });
  if (cp.status !== 0) {
    say(false, tag, `${name}: harness compiles against main/heightmap.c + main/heightmap_math.c`,
        (cp.stderr || cp.stdout || '').split('\n').slice(0, 6).join(' | '));
    return;
  }
  const run = spawnSync(bin, { encoding: 'utf8' });
  const out = (run.stdout || '') + (run.stderr || '');
  let sawFail = false;
  for (const line of out.split('\n')) {
    const m = line.match(/^(PASS|FAIL)\s\s+(.*)$/);
    if (!m) continue;
    if (m[1] === 'FAIL') sawFail = true;
    say(m[1] === 'PASS', tag, m[2]);
  }
  if (run.status !== 0 && !sawFail)
    say(false, tag, `${name}: harness ran clean`, `exit ${run.status}: ${out.split('\n').slice(-3).join(' | ')}`);
}

/* ================================================================= R4 (browser) ==== */
// My own READY map: n=4, 16 finite z, min 0.15 / max 7.50 -> spread 7.35 (never 0.00).
const HM_A = { ok: true, state: 'ready', n: 4, count: 16, x0: 0, y0: 0, dx: 5, dy: 5,
  wco_z: -90, ref_z: -90.4,
  z: [0.15, 1.00, 2.00, 3.00, 4.00, 5.00, 6.00, 7.00,
      0.25, 1.25, 2.25, 3.25, 4.25, 5.25, 6.25, 7.50] };
// A second READY map with a DIFFERENT n, to prove the grid size tracks n and is not fixed.
const HM_B = { ok: true, state: 'ready', n: 2, count: 4, x0: 0, y0: 0, dx: 10, dy: 10,
  wco_z: -90, ref_z: 0, z: [0.5, 4.0] };
const HM_EMPTY = { ok: true, state: 'empty' };                       // the real no-map answer
const HM_PROBING = { ok: true, state: 'probing', n: 3, count: 2, x0: 0, y0: 0, dx: 10, dy: 10,
  wco_z: -90, ref_z: 0, z: [0.1, 0.2, null, null, null, null, null, null, null] };
const HM_NOFINITE = { ok: true, state: 'ready', n: 3, count: 9, x0: 0, y0: 0, dx: 10, dy: 10,
  wco_z: -90, ref_z: 0, z: [null, null, null, null, null, null, null, null, null] };

let hmMock = HM_A;
const json = (res, o, code = 200) => { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };
const PAGE = readSrc('main/index.html');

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
        return json(res, { ok: true, state: 'Idle', homed: 7, x: 0, y: 0, z: 0, mx: -2, my: -2, mz: -90.958,
          wco_x: -215, wco_y: -120, wco_z: -90.958,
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

let browser = null;
try {
  const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
  browser = await chromium.launch({ args: ['--no-sandbox'] });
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

  await page.goto(BASE, { waitUntil: 'load' });
  await page.waitForTimeout(700);
  say(pageErrors.length === 0, 'R4', 'the page boots without script errors on the mocked controller',
      pageErrors.join(' | '));

  // ---- case A (R4-2): READY n=4, spread 7.35 -> real grid + real spread ----
  hmMock = HM_A;
  const noteA = await runNote();
  obs(`READY n=4 (spread 7.35) renders: ${JSON.stringify(noteA)}`);
  say(/4\s*[xX\u00d7]\s*4/.test(noteA), 'R4', 'run-page note: the grid size is the API field n (4x4)',
      `note: ${JSON.stringify(noteA)}`);
  say(noteA.includes('7.35'), 'R4', 'run-page note: the spread is the real max(z)-min(z) (7.35)',
      `note: ${JSON.stringify(noteA)}`);
  say(!/5\s*[xX\u00d7]\s*5/.test(noteA), 'R4', 'run-page note: no phantom 5x5 fallback', `note: ${JSON.stringify(noteA)}`);
  say(!noteA.includes('0.00'), 'R4', 'run-page note: a nonzero spread never reads 0.00', `note: ${JSON.stringify(noteA)}`);
  say(!/no map/i.test(noteA), 'R4', 'run-page note: a ready map is not reported as off', `note: ${JSON.stringify(noteA)}`);

  // ---- case B: a DIFFERENT n (2) -> grid tracks n, not a constant ----
  hmMock = HM_B;
  const noteB = await runNote();
  obs(`READY n=2 (spread 3.50) renders: ${JSON.stringify(noteB)}`);
  say(/2\s*[xX\u00d7]\s*2/.test(noteB) && noteB.includes('3.50'), 'R4',
      'run-page note: a second map (n=2, spread 3.50) shows 2x2 and 3.50 - the grid size tracks n',
      `note: ${JSON.stringify(noteB)}`);

  // ---- case C (R4-3): the real no-map payload -> off line ----
  hmMock = HM_EMPTY;
  const noteC = await runNote();
  obs(`no-map {"state":"empty"} renders: ${JSON.stringify(noteC)}`);
  say(/\boff\b/.test(noteC) && /no map/i.test(noteC), 'R4',
      'run-page note: state "empty" (the API no-map answer) shows the off line', `note: ${JSON.stringify(noteC)}`);

  // ---- case D (R4-4): probing (state != ready) -> off line ----
  hmMock = HM_PROBING;
  const noteD = await runNote();
  obs(`probing (partial z) renders: ${JSON.stringify(noteD)}`);
  say(/\boff\b/.test(noteD) && /no map/i.test(noteD), 'R4',
      'run-page note: state "probing" (not ready) shows the off line', `note: ${JSON.stringify(noteD)}`);

  // ---- case E (defensive, not gate-asserted): ready with no finite z must not crash ----
  hmMock = HM_NOFINITE;
  let noteE = null, crashedE = false;
  try { noteE = await runNote(); } catch (e) { crashedE = true; }
  obs(`ready with all-null z renders: ${crashedE ? '(threw)' : JSON.stringify(noteE)}`);
  say(!crashedE, 'R4', 'run-page note: a ready reply with no finite z does not crash the note',
      crashedE ? 'hmRunNote() threw' : `note: ${JSON.stringify(noteE)}`);

  say(pageErrors.length === 0, 'R4', 'no page errors accumulated during the whole R4 run',
      pageErrors.join(' | '));
} catch (e) {
  say(false, 'R4', 'the browser half ran', String(e && e.message || e));
} finally {
  if (browser) await browser.close();
  server.close();
}

/* ================================================================= R5 (compile + source) ==== */
{
  // The shipping default (no -D) must leave HM_TEST_INJECT at 0, so the inject branch is
  // compiled out. A TU that #errors on HM_TEST_INJECT must therefore COMPILE.
  const tu = path.join(TMPD, 'r5_default.c');
  fs.writeFileSync(tu, [
    '#include "my_machine.h"',
    '#if HM_TEST_INJECT',
    '#error "RBCHECK: HM_TEST_INJECT is not 0 by default - the bench inject hook would ship"',
    '#endif',
    'int main(void) { return 0; }',
    ''
  ].join('\n'));
  const cp = spawnSync('cc', ['-std=c99', '-Wall', '-Wextra', '-Werror', '-I', path.join(ROOT, 'main'), tu, '-o', path.join(TMPD, 'r5_default')],
    { encoding: 'utf8' });
  if (cp.status === 0 && !/RBCHECK/.test(cp.stderr || '')) {
    say(true, 'R5', 'the shipping default (no -D) compiles with HM_TEST_INJECT == 0 - the inject branch is compiled out');
  } else if (/RBCHECK/.test(cp.stderr || '')) {
    say(false, 'R5', 'the shipping default (no -D) compiles with HM_TEST_INJECT == 0',
        'HM_TEST_INJECT is not 0 by default - the inject hook would ship');
  } else {
    say(false, 'R5', 'the shipping default (no -D) compiles', (cp.stderr || '').split('\n').slice(0, 5).join(' | '));
  }

  // my_machine.h must leave HM_TEST_INJECT at 0 and ui.c must not redefine it.
  const mm = readSrc('main/my_machine.h');
  const defines = [];
  mm.split('\n').forEach((ln, i) => {
    const m = ln.match(/^\s*#\s*define\s+HM_TEST_INJECT\s+(\S+)/);
    if (m) defines.push([i + 1, m[1]]);
  });
  const nonzero = defines.filter(d => d[1] !== '0' && d[1] !== '(0)');
  say(nonzero.length === 0 && defines.length >= 1, 'R5',
      'my_machine.h leaves HM_TEST_INJECT at 0 by default',
      `defines: ${defines.map(d => `:${d[0]}=${d[1]}`).join(', ') || '(none)'}`);
  const ui = readSrc('main/ui.c');
  const uiOv = ui.split('\n').map((ln, i) => [i + 1, ln]).filter(([, ln]) => /#\s*(define|undef)\s+HM_TEST_INJECT\b/.test(ln));
  say(uiOv.length === 0, 'R5', 'ui.c does not redefine/undefine HM_TEST_INJECT (the default comes from the header only)',
      uiOv.map(([n, ln]) => `:${n}`).join(',') || 'none');

  // The "inject" action must sit only inside the #if HM_TEST_INJECT region, and that region
  // must carry the STATE_IDLE refusal.
  const uiLines = ui.split('\n');
  let start = -1;
  for (let i = 0; i < uiLines.length; i++) if (/^\s*#\s*if\s+HM_TEST_INJECT\b/.test(uiLines[i])) { start = i; break; }
  if (start < 0) {
    say(false, 'R5', 'the #if HM_TEST_INJECT region exists in ui.c');
  } else {
    let depth = 0, end = start;
    for (let i = start; i < uiLines.length; i++) {
      if (/^\s*#\s*(if|ifdef|ifndef)\b/.test(uiLines[i])) depth++;
      else if (/^\s*#\s*endif\b/.test(uiLines[i])) { depth--; if (depth === 0) { end = i; break; } }
    }
    const outside = uiLines.map((ln, i) => [i, ln])
      .filter(([i, ln]) => (i < start || i > end) && ln.includes('"inject"'));
    say(outside.length === 0, 'R5',
        `the "inject" action appears only inside the #if HM_TEST_INJECT region (ui.c:${start + 1}-${end + 1})`,
        outside.map(([i]) => `:${i + 1}`).join(',') || 'none outside');
    const region = uiLines.slice(start, end + 1).join('\n');
    const hasIdle = /STATE_IDLE/.test(region) && /not idle/i.test(region);
    say(hasIdle, 'R5', 'the inject handler refuses when the machine is not idle (state_get() != STATE_IDLE / "machine not idle")',
        hasIdle ? '' : 'no idle guard found in the region');
  }
}

/* ================================================================= R6 (host harness) ==== */
// My own plane and geometry (NOT the seam tests' -90 plane / 10/20/5/5):
//   n=3, x0=2, y0=3, dx=dy=4, z = 10.0 + 0.3*ix - 0.1*iy.  ref_z = centre z[1][1] = 10.2.
//   hand-derived offsets: (2,3)=-0.2, (6,7)=0.0, (10,11)=+0.2, cell midpoint (4,5)=-0.1.
runC('R6', 'rb_spot_resume', `
#include <math.h>
#include <stdio.h>
#include "heightmap.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\\n"); fails++; } \\
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\\n"); } } while(0)

static void seed (void)
{
    heightmap_init();
    heightmap_begin(3, 2.0f, 3.0f, 4.0f, 4.0f);
    heightmap_add_point(0, 0, 10.0f);
    heightmap_add_point(0, 1,  9.9f);
    heightmap_add_point(0, 2,  9.8f);
    heightmap_add_point(1, 0, 10.3f);
    heightmap_add_point(1, 1, 10.2f);
    heightmap_fail();                     /* Invalid, five points kept */
}

int main (void)
{
    const struct { float x0, y0, dx, dy; const char *what; } diffs[] = {
        {  9.0f, 3.0f, 4.0f, 4.0f, "x0" },
        {  2.0f, 8.0f, 4.0f, 4.0f, "y0" },
        {  2.0f, 3.0f, 5.0f, 4.0f, "dx" },
        {  2.0f, 3.0f, 4.0f, 3.0f, "dy" },
    };
    for(unsigned i = 0; i < 4; i++) {
        seed();
        CHECK(heightmap_resume_begin_ex(diffs[i].x0, diffs[i].y0, diffs[i].dx, diffs[i].dy)
                  == Heightmap_Resume_Geometry,
              "R6 a resume with a different %s is refused (Heightmap_Resume_Geometry)", diffs[i].what);
        CHECK(heightmap_get_state() == Heightmap_Invalid,
              "R6 the %s refusal leaves the state Invalid (never Probing)", diffs[i].what);
        const heightmap_t *hm = heightmap_get_live();
        CHECK(hm && hm->count == 5 && hm->x0 == 2.0f && hm->y0 == 3.0f && hm->dx == 4.0f && hm->dy == 4.0f,
              "R6 the %s refusal keeps the five points and the stored geometry 2/3/4/4", diffs[i].what);
    }

    seed();
    CHECK(heightmap_resume_begin_ex(2.0f, 3.0f, 4.0f, 4.0f) == Heightmap_Resume_Ok,
          "R6 a resume with the SAME geometry proceeds (Heightmap_Resume_Ok)");
    CHECK(heightmap_get_state() == Heightmap_Probing,
          "R6 the matching resume re-opens the run (state Probing)");

    heightmap_add_point(1, 2, 10.1f);
    heightmap_add_point(2, 0, 10.6f);
    heightmap_add_point(2, 1, 10.5f);
    heightmap_add_point(2, 2, 10.4f);
    CHECK(heightmap_complete(), "R6 the resumed grid completes");

    float off = 1e9f;
    CHECK(heightmap_offset(2.0f, 3.0f, 0.0f, &off) && fabsf(off - (-0.2f)) < 1e-3f,
          "R6 my plane interpolates: offset(2,3) = -0.200 (got %.3f)", (double)off);
    off = 1e9f;
    CHECK(heightmap_offset(6.0f, 7.0f, 0.0f, &off) && fabsf(off - 0.0f) < 1e-3f,
          "R6 my plane interpolates: offset at the centre (6,7) = 0.000 (got %.3f)", (double)off);
    off = 1e9f;
    CHECK(heightmap_offset(10.0f, 11.0f, 0.0f, &off) && fabsf(off - 0.2f) < 1e-3f,
          "R6 my plane interpolates: offset(10,11) = +0.200 (got %.3f)", (double)off);
    off = 1e9f;
    CHECK(heightmap_offset(4.0f, 5.0f, 0.0f, &off) && fabsf(off - (-0.1f)) < 1e-3f,
          "R6 my plane interpolates: offset at the cell midpoint (4,5) = -0.100 (got %.3f)", (double)off);

    seed();
    const heightmap_t *hm = heightmap_get_live();
    CHECK(heightmap_geometry_matches(hm, 2.0f, 3.0f, 4.0f, 4.0f),
          "R6 tolerance: the exact stored geometry matches");
    CHECK(heightmap_geometry_matches(hm, 2.0005f, 3.0f, 4.0f, 4.0f),
          "R6 tolerance: a 0.5 um difference is within 1e-3 mm - same geometry");
    CHECK(!heightmap_geometry_matches(hm, 2.002f, 3.0f, 4.0f, 4.0f),
          "R6 tolerance: a 2 um difference is outside the tolerance - no match");
    CHECK(!heightmap_geometry_matches(NULL, 0.0f, 0.0f, 1.0f, 1.0f),
          "R6 tolerance: a NULL map never matches");

    seed();
    CHECK(heightmap_resume_begin_ex(2.0005f, 3.0f, 4.0f, 4.0f) == Heightmap_Resume_Ok,
          "R6 a within-tolerance resume (x0 0.5 um off) proceeds (Ok)");
    CHECK(heightmap_get_state() == Heightmap_Probing,
          "R6 the within-tolerance resume re-opens the run (state Probing)");

    heightmap_init();
    CHECK(heightmap_resume_begin_ex(2.0f, 3.0f, 4.0f, 4.0f) == Heightmap_Resume_NoMap,
          "R6 with no map at all there is nothing to resume (NoMap)");
    CHECK(heightmap_get_state() == Heightmap_Empty,
          "R6 the NoMap answer leaves the module Empty");
    heightmap_begin(3, 2.0f, 3.0f, 4.0f, 4.0f);
    CHECK(heightmap_resume_begin_ex(2.0f, 3.0f, 4.0f, 4.0f) == Heightmap_Resume_NoMap,
          "R6 a fresh run with no measured points cannot be resumed (NoMap)");

    printf("\\n%s (%d failure%s)\\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
`);

/* ================================================================= R7 (host harness) ==== */
runC('R7', 'rb_spot_comp', `
#include <math.h>
#include <stdio.h>
#include "heightmap.h"
#include "heightmap_math.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\\n"); fails++; } \\
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\\n"); } } while(0)

int main (void)
{
    CHECK(HM_COMP_LIMIT_MM == 5.0f, "R7 the implausibility limit is 5.0 mm");
    CHECK(hm_comp_decide(false, 0.0f) == Hm_Comp_Skip_NaN,
          "R7 a failed surface lookup skips (Skip_NaN)");
    CHECK(hm_comp_decide(true, NAN) == Hm_Comp_Skip_NaN, "R7 a NaN offset skips (Skip_NaN)");
    CHECK(hm_comp_decide(true, INFINITY) == Hm_Comp_Skip_NaN, "R7 a +inf offset skips (Skip_NaN)");
    CHECK(hm_comp_decide(true, -INFINITY) == Hm_Comp_Skip_NaN, "R7 a -inf offset skips (Skip_NaN)");
    CHECK(hm_comp_decide(true, HM_COMP_LIMIT_MM) == Hm_Comp_Skip_Large,
          "R7 |offset| == the limit skips (Skip_Large, boundary >=)");
    CHECK(hm_comp_decide(true, -HM_COMP_LIMIT_MM) == Hm_Comp_Skip_Large,
          "R7 -|offset| == the limit skips (Skip_Large)");
    CHECK(hm_comp_decide(true, HM_COMP_LIMIT_MM + 0.001f) == Hm_Comp_Skip_Large,
          "R7 just past the limit skips (Skip_Large)");
    CHECK(hm_comp_decide(true, HM_COMP_LIMIT_MM - 0.001f) == Hm_Comp_Apply,
          "R7 just under the limit applies (Apply)");
    CHECK(hm_comp_decide(true, 4.99f) == Hm_Comp_Apply, "R7 a plausible 4.99 applies (Apply)");
    CHECK(hm_comp_decide(true, -4.99f) == Hm_Comp_Apply, "R7 a plausible -4.99 applies (Apply)");
    CHECK(hm_comp_decide(true, 0.0f) == Hm_Comp_Apply, "R7 a zero offset applies (Apply)");
    CHECK(hm_comp_decide(true, 0.123f) == Hm_Comp_Apply, "R7 a typical 0.123 applies (Apply)");

    heightmap_skip_reset();
    CHECK(heightmap_skip_count() == 0u, "R7 the skip counter starts at zero");
    heightmap_skip_note(Hm_Comp_Skip_NaN);
    heightmap_skip_note(Hm_Comp_Skip_Large);
    heightmap_skip_note(Hm_Comp_Apply);          /* an applied move is never a skip */
    CHECK(heightmap_skip_count() == 2u, "R7 only the two skip decisions count (got %u)", (unsigned)heightmap_skip_count());
    heightmap_skip_note(Hm_Comp_Apply);
    heightmap_skip_note(Hm_Comp_Apply);
    CHECK(heightmap_skip_count() == 2u, "R7 Apply never counts as a skip (got %u)", (unsigned)heightmap_skip_count());
    heightmap_skip_note(Hm_Comp_Skip_NaN);
    heightmap_skip_note(Hm_Comp_Skip_NaN);
    CHECK(heightmap_skip_count() == 4u, "R7 repeated skips accumulate (got %u)", (unsigned)heightmap_skip_count());
    heightmap_skip_reset();
    CHECK(heightmap_skip_count() == 0u, "R7 the reset zeroes the counter - skips are per job (got %u)", (unsigned)heightmap_skip_count());
    heightmap_skip_note(Hm_Comp_Skip_Large);
    heightmap_skip_note(Hm_Comp_Skip_Large);
    heightmap_init();
    CHECK(heightmap_skip_count() == 0u, "R7 heightmap_init() also zeroes the counter (got %u)", (unsigned)heightmap_skip_count());

    printf("\\n%s (%d failure%s)\\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
`);

/* ================================================================= R8 (source pin) ==== */
{
  const moc = readSrc('main/grbl/motion_control.c');

  // Brace-match the mc_arc body (skipping strings, char literals and comments).
  const defIdx = moc.search(/status_code_t\s+mc_arc\s*\(/);
  let body = null, defLine = 0;
  if (defIdx >= 0) {
    const lineNo = (pos) => (moc.slice(0, pos).match(/\n/g) || []).length + 1;
    let i = moc.indexOf('{', defIdx);
    let depth = 0, inStr = false, inChr = false;
    defLine = lineNo(defIdx);
    while (i < moc.length) {
      const c = moc[i];
      if (inStr) { if (c === '\\') i += 2; else { if (c === '"') inStr = false; i++; } continue; }
      if (inChr) { if (c === '\\') i += 2; else { if (c === "'") inChr = false; i++; } continue; }
      if (c === '"') { inStr = true; i++; continue; }
      if (c === "'") { inChr = true; i++; continue; }
      if (c === '/' && moc[i + 1] === '/') { while (i < moc.length && moc[i] !== '\n') i++; continue; }
      if (c === '/' && moc[i + 1] === '*') { const j = moc.indexOf('*/', i + 2); i = j < 0 ? moc.length : j + 2; continue; }
      if (c === '{') depth++;
      else if (c === '}') { depth--; if (depth === 0) { body = moc.slice(defIdx, i + 1); break; } }
      i++;
    }
  }
  if (!body) {
    say(false, 'R8', 'the mc_arc body can be extracted from main/grbl/motion_control.c');
  } else {
    const hookRefs = (body.match(/grbl\.mc_line/g) || []).length;
    say(hookRefs >= 2, 'R8',
        'mc_arc routes its internal line calls through the hookable grbl.mc_line pointer',
        `${hookRefs} grbl.mc_line reference(s) in the mc_arc body`);
    const segCall = /grbl\.mc_line\s*\(\s*position/.test(body);
    const tgtCall = /grbl\.mc_line\s*\(\s*target/.test(body);
    say(segCall && tgtCall, 'R8',
        'both mc_arc line calls dispatch through the hook: the per-segment call (position) and the final-target call (target)',
        `segment=${segCall}, target=${tgtCall}`);

    // No bare mc_line( call: every match NOT preceded by '.' or a word char must sit on a
    // line that also contains grbl.mc_line (a guarded fallback).
    const mocLines = moc.split('\n');
    const bare = [];
    const re = /(?<![.\w])mc_line\s*\(/g;
    let mm;
    while ((mm = re.exec(body)) !== null) {
      const ln = defLine + body.slice(0, mm.index).split('\n').length - 1;
      const text = mocLines[ln - 1] || '';
      if (!text.includes('grbl.mc_line')) bare.push(ln);
    }
    say(bare.length === 0, 'R8', 'no unguarded bare mc_line() call remains inside mc_arc',
        bare.length ? `bare calls at lines ${bare.join(', ')}` : 'none');

    const gcode = readSrc('main/grbl/gcode.c');
    const nArc = (gcode.match(/grbl\.mc_arc\s*\(/g) || []).length;
    const nLine = (gcode.match(/grbl\.mc_line\s*\(/g) || []).length;
    say(nArc >= 1 && nLine >= 2, 'R8',
        'gcode.c still dispatches arcs through grbl.mc_arc and lines through grbl.mc_line (entry points intact)',
        `grbl.mc_arc=${nArc}, grbl.mc_line=${nLine}`);
  }
}

/* ==== independent source pins for the wiring (R4-1, R6-7, R7-6, R7-7) ====
   These re-derive the plugin/UI wiring pins myself (own brace matcher above), so the
   wiring is not taken on the gate's word either. */
{
  // R4-1: no EXECUTABLE read of the phantom fields hm.nx / hm.ny / hm.spread in index.html.
  // A mention inside a comment is fine (it names the retired bug); a code read is not.
  const idx = readSrc('main/index.html');
  const phantomCode = [];
  idx.split('\n').forEach((ln, i) => {
    if (!/hm\.nx|hm\.ny|hm\.spread/.test(ln)) return;
    const t = ln.trim();
    const isComment = t.startsWith('//') || t.startsWith('*') || t.startsWith('/*');
    if (!isComment) phantomCode.push(i + 1);
  });
  say(phantomCode.length === 0, 'R4',
      'index.html has no executable read of the phantom fields hm.nx/hm.ny/hm.spread (only the explanatory comment)',
      phantomCode.length ? `code reads at lines ${phantomCode.join(', ')}` : 'only comment mentions');

  // R6-7: the plugin calls heightmap_resume_begin_ex, branches on Heightmap_Resume_Geometry,
  // and reports an operator message naming the resume refusal near the call.
  const hmc = readSrc('main/heightmap_plugin.c');
  const hasEx = /heightmap_resume_begin_ex\s*\(/.test(hmc);
  const hasBranch = /Heightmap_Resume_Geometry/.test(hmc);
  const callIdx = hmc.search(/heightmap_resume_begin_ex\s*\(/);
  let nearMsg = false;
  if (callIdx >= 0) {
    const win = hmc.slice(Math.max(0, callIdx - 400), callIdx + 900);
    nearMsg = /hm_report_msg|report_message/.test(win) && /resum/i.test(win) && /refus|differ|chang|geometry/i.test(win);
  }
  say(hasEx && hasBranch && nearMsg, 'R6',
      'the plugin calls heightmap_resume_begin_ex, branches on Heightmap_Resume_Geometry, and names the resume refusal to the operator',
      `begin_ex=${hasEx}, branch=${hasBranch}, message=${nearMsg}`);

  // R7-6: the plugin decides through hm_comp_decide, counts skips with heightmap_skip_note,
  // and heightmap_comp_reset() zeroes the counter (so skips are per job).
  const decide = /hm_comp_decide\s*\(/.test(hmc);
  const note = /heightmap_skip_note\s*\(/.test(hmc);
  const resetBody = funcBody(hmc, /void\s+heightmap_comp_reset\s*\(\s*void\s*\)/);
  const resetZeroes = resetBody ? /heightmap_skip_reset/.test(resetBody) : false;
  say(decide && note && resetZeroes, 'R7',
      'the plugin decides through hm_comp_decide, counts skips with heightmap_skip_note, and heightmap_comp_reset() zeroes the counter (per job)',
      `decide=${decide}, note=${note}, comp_reset_zeroes=${resetZeroes}`);

  // R7-7: the job verdict (ui_job_finished) reports the skip count and says skip/uncorrected.
  const uic = readSrc('main/ui.c');
  const verdictBody = funcBody(uic, /static\s+void\s+ui_job_finished\s*\(\s*void\s*\)/);
  const verdictHas = verdictBody ? /heightmap_skip_count/.test(verdictBody) && /skip|uncorrected/i.test(verdictBody) : false;
  say(verdictHas, 'R7',
      'the job verdict (ui_job_finished) reports the skip count (heightmap_skip_count + "skip"/"uncorrected")',
      verdictBody ? (verdictHas ? '' : 'verdict does not report skips') : 'ui_job_finished not found');
}

fs.rmSync(TMPD, { recursive: true, force: true });
console.log(fails ? `\nrb_spot: ${fails} spot-check(s) FAILED` : '\nrb_spot: every spot-check held');
process.exit(fails ? 1 : 0);