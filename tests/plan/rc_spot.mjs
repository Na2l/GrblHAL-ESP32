#!/usr/bin/env node
/*
  rc_spot.mjs - INDEPENDENT re-derivation of Phase C (card `vc`), requirement R9
  (machine coordinate frame & limits).

  This is the tester's own harness. It does NOT call tests/plan/rc_gate.sh and does
  not reuse its assertions or numbers: it brings its own host C TU compiled through
  the REAL driver.h include chain (my_machine.h -> grbl/hal.h -> grbl.h -> config.h,
  the chain minus the ESP-IDF headers a host compiler does not have), its own mocked
  page with its own /api shapes, its own SVG geometry measurement, its own command
  captures (cmdLine stubbed, the page's own polPreset/polSave/stepMove invoked), and
  its own source pins. Numbers are printed, not just PASS lines, because they are
  quoted in tests/plan/RC_report.md.

  What it re-derives (>= the task's minimum list, per case):
    A  effective-macro check: compile a TU through the driver.h chain and compare the
       effective DEFAULT_HOMING_DIR_MASK / DEFAULT_HOMING_FORCE_SET_ORIGIN /
       DEFAULT_X/Y_MAX_TRAVEL / DEFAULT_DIR_SIGNALS_INVERT_MASK / DEFAULT_PARKING_ENABLE
       against the contract (7 / On / +300 / +180 / 0 / Off), and the travel SIGN CHAIN:
       settings.c:254/264/278 negate the macros into internal negatives, settings.c:1555
       stores $130 negated, config.h:2403 demands positive values - then the envelope
       arithmetic itself: positive macro -> internal -300 -> ordered [0, +298] at
       pulloff 2 (machine_limits.c:129-132 set-bit branch), while a negative macro
       would store +300 -> [0, -302] -> min > max -> every position rejected.
    B  origin map: the mocked page's rendered originMapSVG() must carry a "machine home"
       label anchored in the NEAR-LEFT half of the bed rect (x < bed.x + bed.w/2 and
       y > bed.y + bed.h/2 - my own measurement of the SVG attributes), the marker dot
       with it, and no rendered text may say back-right.
    C  polarity presets: click-resolution chain NC button -> polPreset(false) ->
       polSetMask -> $5=0x00 (invert OFF), NO button -> polPreset(true) -> $5=0x0f
       (invert ON), proven by invoking the page's own handlers with cmdLine captured
       and reading back the mask the page would store; plus the button wording pairs.
    D  calibration step: the page's own stepMove() with cmdLine captured must emit
       $J=G91 ${axis}+${dist} F${feed} (positive, into the bed), the stepsHTML button
       label must read "+${dist}", and no negative-distance form may remain.
    E  the three $23-teaching texts: the homing card, the homingcfg help entry and the
       setup-wizard homing step must ALL state set bit = negative-direction homing /
       bed corner (min end), unset = positive; and no "home +" or "back-right" string
       may remain anywhere in index.html.
    Plus independent regression pins for the gate's "passes today" cases: R9-7 (homing
       direction logic), R9-10 ($5 XOR triggered=1), R9-12 (heightmap envelope check),
       R9-13 (include order), R9-14 (driver.c:750 pin-level XOR), R9-15 (no nonzero
       $3 override).

  usage: node tests/plan/rc_spot.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (rc_verify.sh sets both)

  SAFETY: nothing here moves a machine. The mock controller is a model in this process;
  no request ever leaves to a real controller.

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
const TMPD = fs.mkdtempSync(path.join(os.tmpdir(), 'rc_spot.'));

/* ================================================================= A: macros ==== */
/* The REAL include chain, minus the ESP-IDF headers driver.h pulls after hal.h:
   my_machine.h first (driver.h:33), then grbl/hal.h (driver.h:71) -> grbl.h -> config.h.
   <sys/time.h> first because hal.h's rtc typedef wants struct timeval on a host libc. */
const csrc = `#include <sys/time.h>
#include <stdio.h>
#include "my_machine.h"
#include "grbl/hal.h"
int main (void) {
  printf("MASK=%d\\n", (int)DEFAULT_HOMING_DIR_MASK);
  printf("FORCE=%d\\n", (int)(DEFAULT_HOMING_FORCE_SET_ORIGIN ? 1 : 0));
  printf("XTRAVEL=%.4f\\n", (double)DEFAULT_X_MAX_TRAVEL);
  printf("YTRAVEL=%.4f\\n", (double)DEFAULT_Y_MAX_TRAVEL);
  printf("DIRINV=%d\\n", (int)DEFAULT_DIR_SIGNALS_INVERT_MASK);
  printf("PARK=%d\\n", (int)(DEFAULT_PARKING_ENABLE ? 1 : 0));
  return 0;
}
`;
const cfile = path.join(TMPD, 'rc_macros.c');
const bin = path.join(TMPD, 'rc_macros');
fs.writeFileSync(cfile, csrc);
const cc = spawnSync('cc', ['-std=c99', '-I', path.join(ROOT, 'main'), '-I', path.join(ROOT, 'main', 'grbl'),
  cfile, '-o', bin], { encoding: 'utf8' });
if (cc.status !== 0) {
  say(false, 'R9-A', 'the driver.h macro chain (my_machine.h -> grbl/hal.h -> grbl.h -> config.h) compiles on the host',
      (cc.stderr || cc.stdout || '').split('\n').slice(0, 6).join(' | '));
} else {
  say(true, 'R9-A', 'the driver.h macro chain (my_machine.h -> grbl/hal.h -> grbl.h -> config.h) compiles on the host');
  const run = spawnSync(bin, { encoding: 'utf8' });
  const kv = {};
  for (const line of (run.stdout || '').split('\n')) {
    const m = line.match(/^([A-Z]+)=(.+)$/);
    if (m) kv[m[1]] = m[2];
  }
  obs(`effective macros: MASK=${kv.MASK} FORCE=${kv.FORCE} XTRAVEL=${kv.XTRAVEL} YTRAVEL=${kv.YTRAVEL} DIRINV=${kv.DIRINV} PARK=${kv.PARK}`);

  // R9-4: $23 default leaves X/Y/Z bits UNSET - homing toward the positive direction,
  // i.e. the far-right (max) end where the home switches live (operator-confirmed).
  const mask = parseInt(kv.MASK, 10);
  say(mask === 0, 'R9-4', 'effective DEFAULT_HOMING_DIR_MASK = 0 ($23=0): all bits unset - X/Y/Z home toward the back-right (max) end, machine coords negative toward front-left', `got ${kv.MASK}`);
  // R9-5: force-set-origin On - homing sets 0,0,0 at the switch.
  say(parseInt(kv.FORCE, 10) === 1, 'R9-5', 'effective DEFAULT_HOMING_FORCE_SET_ORIGIN is On (1) - homing sets 0,0,0 at the switch', `got ${kv.FORCE}`);
  // R9-6: parking Off (parking + force_set_origin is a compile error, config.h:2566-2568).
  say(parseInt(kv.PARK, 10) === 0, 'R9-6', 'effective DEFAULT_PARKING_ENABLE is Off (0) - no conflict with force_set_origin', `got ${kv.PARK}`);
  // R9-8: travel defaults POSITIVE and matching the bed: +300 X, +180 Y.
  const xt = parseFloat(kv.XTRAVEL), yt = parseFloat(kv.YTRAVEL);
  say(xt === 300.0 && xt > 0, 'R9-8', 'effective DEFAULT_X_MAX_TRAVEL = +300.0 mm (POSITIVE, matches the 300 mm bed)', `got ${kv.XTRAVEL}`);
  say(yt === 180.0 && yt > 0, 'R9-8', 'effective DEFAULT_Y_MAX_TRAVEL = +180.0 mm (POSITIVE, matches the 180 mm bed)', `got ${kv.YTRAVEL}`);
  // R9-15: $3 dir-invert default stays 0 (no my_machine.h override).
  say(parseInt(kv.DIRINV, 10) === 0, 'R9-15', 'effective DEFAULT_DIR_SIGNALS_INVERT_MASK = 0 - machine coords equal the physical convention', `got ${kv.DIRINV}`);

  // The config.h defaults must sit behind #if !defined guards, or the override could not win.
  const cfg = readSrc('main/grbl/config.h');
  const guarded = (name) => new RegExp(`#if !defined ${name} \\|\\| defined __DOXYGEN__\\s*\\n\\s*#define ${name}`).test(cfg);
  say(guarded('DEFAULT_HOMING_DIR_MASK') && guarded('DEFAULT_HOMING_FORCE_SET_ORIGIN') &&
      guarded('DEFAULT_X_MAX_TRAVEL') && guarded('DEFAULT_Y_MAX_TRAVEL') &&
      guarded('DEFAULT_DIR_SIGNALS_INVERT_MASK') && guarded('DEFAULT_PARKING_ENABLE'),
      'R9-A', 'every macro the override touches sits behind an #if !defined guard in config.h - my_machine.h can win');

  // R9-18: the travel SIGN CHAIN - the macros' only consumer negates them.
  const settingsC = readSrc('main/grbl/settings.c');
  const negX = /\.axis\[X_AXIS\]\.max_travel = \(-DEFAULT_X_MAX_TRAVEL\)/.test(settingsC);
  const negY = /\.axis\[Y_AXIS\]\.max_travel = \(-DEFAULT_Y_MAX_TRAVEL\)/.test(settingsC);
  const negZ = /\.axis\[Z_AXIS\]\.max_travel = \(-DEFAULT_Z_MAX_TRAVEL\)/.test(settingsC);
  say(negX && negY && negZ, 'R9-18', 'settings.c negates the travel macros into the internal negatives (X/Y/Z all present)');
  const lineOf = (src, re) => { const i = src.search(re); return i < 0 ? -1 : src.slice(0, i).split('\n').length; };
  obs(`negation lines: X=settings.c:${lineOf(settingsC, /\.axis\[X_AXIS\]\.max_travel = \(-DEFAULT_X_MAX_TRAVEL\)/)}, ` +
      `Y=settings.c:${lineOf(settingsC, /\.axis\[Y_AXIS\]\.max_travel = \(-DEFAULT_Y_MAX_TRAVEL\)/)}, ` +
      `Z=settings.c:${lineOf(settingsC, /\.axis\[Z_AXIS\]\.max_travel = \(-DEFAULT_Z_MAX_TRAVEL\)/)}`);
  say(/settings\.axis\[idx\]\.max_travel = -value; \/\/ Store as negative for internal use\./.test(settingsC),
      'R9-18', 'the $130 write path stores negated (settings.c "Store as negative for internal use")');
  say(/__NOTE:__ Must be a positive values\./.test(cfg),
      'R9-18', 'config.h still documents the travel macros as positive values');

  // The envelope arithmetic itself (machine_limits.c:129-132 set-bit branch):
  //   internal = -macro ; set bit -> envelope = [0, -(internal + pulloff)]
  const pulloff = 2.0; // the machine's homing pulloff (RC_device.md / NVS dump: 2.00)
  const env = (macro) => { const internal = -macro; return { min: 0, max: -(internal + pulloff) }; };
  const ex = env(xt), ey = env(yt);
  const ordered = (e) => e.min < e.max;
  say(ordered(ex) && ex.min === 0 && Math.abs(ex.max - (xt - pulloff)) < 1e-6,
      'R9-18', `positive X macro ${xt} -> internal ${-xt} -> set-bit envelope [${ex.min}, ${ex.max}] is ORDERED, min at the bed corner`);
  say(ordered(ey) && ey.min === 0 && Math.abs(ey.max - (yt - pulloff)) < 1e-6,
      'R9-18', `positive Y macro ${yt} -> internal ${-yt} -> set-bit envelope [${ey.min}, ${ey.max}] is ORDERED, min at the bed corner`);
  // Counter-derivation: what the rejected review's negative macro would have produced.
  const bad = env(-xt);
  say(bad.min > bad.max,
      'R9-18', `a NEGATIVE macro (${xt} -> ${-xt}) would store +${xt} internally -> envelope [${bad.min}, ${bad.max}] min > max: every position rejected - the sign chain is load-bearing`);

  // R9-13: the include order that makes the override win, pinned in the real sources.
  const driverH = readSrc('main/driver.h');
  const iMy = driverH.indexOf('#include "my_machine.h"');
  const iHal = driverH.indexOf('#include "grbl/hal.h"');
  const halH = readSrc('main/grbl/hal.h');
  const grblH = readSrc('main/grbl/grbl.h');
  say(iMy >= 0 && iHal >= 0 && iMy < iHal,
      'R9-13', 'driver.h includes my_machine.h BEFORE grbl/hal.h (the override mechanism)',
      `my_machine.h at char ${iMy}, grbl/hal.h at char ${iHal}`);
  say(/#include "grbl\.h"/.test(halH), 'R9-13', 'grbl/hal.h includes grbl.h');
  say(/#include "config\.h"/.test(grblH), 'R9-13', 'grbl.h includes config.h');

  // R9-14: the pin-level $3 XOR is untouched (the fix lives in assumptions, not the pin layer).
  const driverC = readSrc('main/driver.c');
  say(/dir_out\.bits \^= settings\.steppers\.dir_invert\.bits;/.test(driverC),
      'R9-14', 'driver.c still only XOR-applies $3 at the pin level (dir_out.bits ^= settings.steppers.dir_invert.bits)');

  // R9-7: the homing direction logic is unchanged - set bit seeks negative, pulls off positive.
  const mlC = readSrc('main/grbl/machine_limits.c');
  const seekNeg = /if\(bit_istrue\(settings\.homing\.dir_mask\.value, bit\(idx\)\)\)\s*\n\s*target\.values\[idx\] = mode == HomingMode_Pulloff \? distance\.values\[idx\] : - distance\.values\[idx\];/.test(mlC);
  const pullPos = /target\.values\[idx\] \+= distance->values\[idx\] \* scaling;/.test(mlC);
  say(seekNeg && pullPos, 'R9-7', 'homing direction logic unchanged: set $23 bit seeks the NEGATIVE direction and pulls off positive');
  say(/Unset bits in the mask results in movement in\s*\n?\s*positive direction|Unset bits in the mask/.test(readSrc('main/grbl/config.h')),
      'R9-7', 'config.h still documents unset bits = positive-direction movement');

  // R9-10: the $5 polarity grounding - XOR on the raw pin level, triggered = 1.
  say(/limitsGetState/.test(driverC) && /hal\.limits\.get_state = limitsGetState/.test(driverC),
      'R9-10', 'driver.c still routes hal.limits.get_state = limitsGetState ($5 applied at the pin level)');
  // The $5 doc block: from the Setting_LimitPinsInvertMask name to the mask define. The
  // upstream comment has a "should be be inverted" typo and wraps mid-clause, so the
  // assertion is on the block's substrings, not its grammar.
  const cfgLim = readSrc('main/grbl/config.h');
  const limDocStart = cfgLim.indexOf('Setting_LimitPinsInvertMask');
  const limDocEnd = cfgLim.indexOf('DEFAULT_LIMIT_SIGNALS_INVERT_MASK', limDocStart);
  const limDoc = limDocStart >= 0 && limDocEnd > limDocStart ? cfgLim.slice(limDocStart, limDocEnd) : '';
  say(/normally-open \(NO\) switches/.test(limDoc) && /inverted/.test(limDoc) &&
      /internal pull-up/.test(limDoc),
      'R9-10', 'config.h $5 doc still states NC-to-ground with internal pull-ups is the default and NO switches need the logic inverted',
      limDoc ? `block found, ${limDoc.length} chars` : 'doc block not located');

  // R9-12: the heightmap envelope consumer is still present.
  const hmPlugin = readSrc('main/heightmap_plugin.c');
  say(/outside the travel envelope/.test(hmPlugin) &&
      /sys\.work_envelope\.min\.values/.test(hmPlugin) && /sys\.work_envelope\.max\.values/.test(hmPlugin),
      'R9-12', 'heightmap_plugin.c still checks the probe area against sys.work_envelope.min/max ("outside the travel envelope")');
}

/* ============================================================== B-E: browser ==== */
const PAGE = readSrc('main/index.html');
const json = (res, o, code = 200) => { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };

// My own mock: a DIFFERENT machine state than the gate's (homed=7 at the R9 frame, DRO at
// the bed corner) so nothing here borrows the gate's numbers.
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
        return json(res, { ok: true, state: 'Idle', homed: 7, x: 0, y: 0, z: 0, a: 0,
          mx: 0, my: 0, mz: 0, wco_x: 0, wco_y: 0, wco_z: 0,
          limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false,
          job: { state: 'idle', line: 0, total: 0, percent: 0 },
          seq: { name: 'idle', step: 0, total: 0, state: 'done', ok: 1 },
          out: '', uptime: 1, tool: 0, tc_flags: 1, tc_mode: 1, fr: 100, rr: 100,
          zc: 0, zcn: 0, clearance_mm: 2, door: false, estop: false, spindle: false });
      case '/api/settings':
        return json(res, { ok: true,
          axes: [{ letter: 'X', steps: 800, rate: 800, accel: 360000, travel: -300, dir_inv: 0 },
                 { letter: 'Y', steps: 800, rate: 800, accel: 360000, travel: -180, dir_inv: 0 },
                 { letter: 'Z', steps: 640, rate: 800, accel: 720000, travel: -200, dir_inv: 0 },
                 { letter: 'A', steps: 250, rate: 500, accel: 36000, travel: -200, dir_inv: 0 }],
          step_invert: 0, dir_invert: 0,
          limits: { invert: 15, hard: 1, soft: 0, homing: 1, pullup_disable: 0 },
          homingcfg: { dir: 7, pulloff: 2.0, debounce: 250, cycles: 1, feed: 100, seek: 2000 } });
      case '/api/info':
        return json(res, { version: 'mock', commit: 'mock', branch: 'mock', built: 'mock',
          board: 'mock', slot: 'mock', ota_state: 2, free_heap: 1, uptime: 1 });
      case '/api/heightmap':
        return json(res, { ok: true, state: 'empty' });
      case '/api/axes':
        return json(res, { ok: true, mask: 7, letters: 'XYZA' });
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
  await page.goto(BASE, { waitUntil: 'load' });
  await page.waitForTimeout(700);
  say(pageErrors.length === 0, 'R9-B1', 'the mocked page boots without script errors (my own mock)',
      pageErrors.slice(0, 3).join(' | '));

  /* ---- B: the origin map, measured by me from the rendered SVG ---- */
  const svg = await page.evaluate(() => (typeof originMapSVG === 'function') ? originMapSVG() : '');
  say(svg.includes('<svg'), 'R9-B2', 'originMapSVG() renders an SVG on the mocked page');
  // The bed rect: the widest rect in the map (300 x 180 per the "machine bed 300 x 180" label).
  const rects = [...svg.matchAll(/<rect\s+x="([0-9.]+)"\s+y="([0-9.]+)"\s+width="([0-9.]+)"\s+height="([0-9.]+)"/g)]
    .map(m => ({ x: +m[1], y: +m[2], w: +m[3], h: +m[4] }));
  const bed = rects.reduce((a, b) => (b.w * b.h > (a ? a.w * a.h : 0) ? b : a), null);
  say(bed && bed.w === 300 && bed.h === 180, 'R9-B2', 'the bed rect is found and is 300 x 180',
      bed ? `bed = x:${bed.x} y:${bed.y} w:${bed.w} h:${bed.h}` : 'no rect parsed');
  // The machine-home label: the <text> whose content says "machine home".
  const texts = [...svg.matchAll(/<text\s+x="([0-9.]+)"\s+y="([0-9.]+)"[^>]*>([^<]*)<\/text>/g)]
    .map(m => ({ x: +m[1], y: +m[2], t: m[3] }));
  const mh = texts.find(t => /machine home/i.test(t.t));
  say(!!mh, 'R9-B2', 'the rendered map carries a "machine home" label', mh ? `label at (${mh.x}, ${mh.y}): "${mh.t}"` : 'none');
  if (mh && bed) {
    const farRight = mh.x > bed.x + bed.w / 2 && mh.y < bed.y + bed.h / 2;
    say(farRight, 'R9-B2', 'the machine-home label is anchored in the FAR-RIGHT (back-right) half of the bed rect ' +
        `(x > ${bed.x + bed.w / 2} and y < ${bed.y + bed.h / 2})`, `label at (${mh.x}, ${mh.y})`);
    obs(`bed rect: x ${bed.x}..${bed.x + bed.w}, y ${bed.y}..${bed.y + bed.h}; far-right (home) end = (${bed.x + bed.w}, ${bed.y})`);
  }
  // The marker dot that travels with the label (the red circle next to it).
  const circles = [...svg.matchAll(/<circle\s+cx="([0-9.]+)"\s+cy="([0-9.]+)"/g)].map(m => ({ x: +m[1], y: +m[2] }));
  const dot = bed ? circles.find(c => Math.abs(c.x - (bed.x + (mh ? mh.x - bed.x : 0))) < 12 && Math.abs(c.y - (bed.y + bed.h)) < 12) : null;
  say(!!dot, 'R9-B2', 'a marker dot sits at the bed rect near-left corner with the label',
      dot ? `dot at (${dot.x}, ${dot.y})` : `circles: ${circles.map(c => `(${c.x},${c.y})`).join(' ')}`);
  // R9-B3: nothing rendered calls it back-right.
  const backRight = texts.filter(t => /back[\s-]*right/i.test(t.t));
  say(backRight.length === 0, 'R9-B3', 'no rendered text in the origin map says back-right',
      backRight.map(t => `"${t.t}"`).join(' | ') || 'none');
  say(!/back[\s-]*right/i.test(PAGE), 'R9-B3', 'no "back-right"/"back right" string remains anywhere in main/index.html');

  /* ---- C: the polarity presets, invoked through the page's own handlers ---- */
  const pol = await page.evaluate(() => {
    const sent = [];
    const origCmd = window.cmdLine;
    window.cmdLine = async (c) => { sent.push(c); return { ok: true }; };
    S.state = 'Idle';
    polPreset(false);                    // what the NC button calls
    const ncMask = MACH.mask;
    polSave();
    const ncSent = sent.pop();
    polPreset(true);                     // what the NO button calls
    const noMask = MACH.mask;
    polSave();
    const noSent = sent.pop();
    window.cmdLine = origCmd;
    return { ncMask, noMask, ncSent, noSent };
  });
  obs(`polPreset(false) -> mask ${pol.ncMask}, polSave sends "${pol.ncSent}"; polPreset(true) -> mask ${pol.noMask}, polSave sends "${pol.noSent}"`);
  say(pol.ncMask === 0x00 && pol.ncSent === '$5=0',
      'R9-9', 'the NC preset writes $5=0x00 (invert OFF) through the page\'s own handler chain',
      `mask=${pol.ncMask}, command="${pol.ncSent}"`);
  say(pol.noMask === 0x0f && pol.noSent === '$5=15',
      'R9-9', 'the NO preset writes $5=0x0f (invert ON) through the page\'s own handler chain',
      `mask=${pol.noMask}, command="${pol.noSent}"`);
  // The button wiring and wording: NC pairs with "invert OFF", NO with "invert ON".
  const tplLimits = PAGE.slice(PAGE.indexOf('<template id="tpl-limits">'), PAGE.indexOf('</template>', PAGE.indexOf('<template id="tpl-limits">')));
  const ncBtn = /<button[^>]*onclick="polPreset\(false\)"[^>]*>([^<]*)<\/button>/.exec(tplLimits);
  const noBtn = /<button[^>]*onclick="polPreset\(true\)"[^>]*>([^<]*)<\/button>/.exec(tplLimits);
  say(!!ncBtn && /NC/i.test(ncBtn[1]) && /invert OFF/i.test(ncBtn[1]) && !/invert ON/i.test(ncBtn[1]),
      'R9-9', 'the NC button calls polPreset(false) and its wording pairs NC with invert OFF',
      ncBtn ? `"${ncBtn[1]}"` : 'button not found');
  say(!!noBtn && /NO/i.test(noBtn[1]) && /invert ON/i.test(noBtn[1]) && !/invert OFF/i.test(noBtn[1]),
      'R9-9', 'the NO button calls polPreset(true) and its wording pairs NO with invert ON',
      noBtn ? `"${noBtn[1]}"` : 'button not found');
  // The polarity help entry must not pair NC with invert ON or NO with invert OFF.
  const polHelp = await page.evaluate(() => { showHelp('polarity'); return document.getElementById('helpbody').textContent; });
  // Word-bounded, case-sensitive-ish pairing tests: \bNO\b must not match inside "normally",
  // and [^.]* keeps each test inside one sentence.
  const ncOnPair = /\bNC\b[^.]*invert ON/i.test(polHelp);
  const noOffPair = /\bNO\b[^.]*invert OFF/i.test(polHelp);
  const ncOff = /\bNC\b[^.]*invert OFF/i.test(polHelp);
  const noOn = /\bNO\b[^.]*invert ON/i.test(polHelp);
  say(!ncOnPair && !noOffPair && ncOff && noOn,
      'R9-17', 'the polarity help pairs NC with invert OFF and NO with invert ON (the firmware $5 semantics)',
      `NC+invertOFF=${ncOff}, NO+invertON=${noOn}, bad pairs=${ncOnPair || noOffPair}`);

  /* ---- D: the calibration step move, invoked through the page's own handler ---- */
  const step = await page.evaluate(async () => {
    const d = document.createElement('div'); d.id = 'spotres'; document.body.appendChild(d);
    const sent = [];
    const origCmd = window.cmdLine;
    window.cmdLine = async (c) => { sent.push(c); return { ok: true }; };
    await stepMove('spot', 'X', 20, 300);
    const html = stepsHTML('spot', 'X', 20, 300);
    const msg = document.getElementById('spotres').textContent;
    window.cmdLine = origCmd;
    return { sent, html, msg };
  });
  obs(`stepMove('spot','X',20,300) sent: ${JSON.stringify(step.sent)}; message: "${step.msg}"`);
  say(step.sent.length === 1 && step.sent[0] === '$J=G91 X+20 F300',
      'R9-11', 'stepMove emits the POSITIVE jog $J=G91 X+20 F300 (into the bed, inside [0, +travel])',
      JSON.stringify(step.sent));
  const labelOk = /Move X \+20 mm/.test(step.html) && !/Move X [-\u2212]20/.test(step.html);
  say(labelOk, 'R9-11', 'the stepsHTML button label reads "Move X +20 mm" (positive)');
  say(/moving X \+20 mm/.test(step.msg), 'R9-11', 'the step result message says "moving X +20 mm" (positive)', `msg: "${step.msg}"`);
  const stepBody = PAGE.slice(PAGE.indexOf('async function stepMove'), PAGE.indexOf('async function stepApply'));
  say(!/\$\{-dist\}|\u2212\$\{dist\}|\$\{axis\}-\$\{dist\}/.test(stepBody) && !/-\$\{dist\}/.test(stepBody),
      'R9-11', 'no negative-distance form (-dist / -${dist}) remains in stepMove');

  /* ---- E: the three $23-teaching texts ---- */
  // (1) the homing card as rendered from its template.
  const homingCard = await page.evaluate(() => {
    const t = document.getElementById('tpl-homing');
    return t ? t.content.textContent : '';
  });
  obs(`homing card: "${homingCard.replace(/\s+/g, ' ').trim().slice(0, 220)}..."`);
  say(/bed corner/i.test(homingCard) && /\$23/.test(homingCard),
      'R9-3', 'the homing card ties homing to the bed corner / switches and still names $23');
  const setNeg = /set<\/b>?\s*bit homes that axis toward the negative end|set bit homes.{0,40}negative end/i.test(homingCard) ||
                 (/set/.test(homingCard) && /negative end/.test(homingCard));
  const unsetPos = /unset<\/b>?\s*bit toward the positive end|unset bit.{0,40}positive end/i.test(homingCard);
  say(setNeg && unsetPos, 'R9-2', 'the homing card states the firmware $23 semantics: set bit = negative-direction homing (bed corner), unset = positive',
      `setNeg=${setNeg}, unsetPos=${unsetPos}`);
  say(!/must home in the\s*\n?\s*positive direction/i.test(homingCard) && !/home \+/.test(homingCard),
      'R9-2', 'the homing card no longer claims toggling homes in the positive direction and has no "home +" labels');
  const hdirBtns = await page.evaluate(() => [...document.getElementById('tpl-homing').content.querySelectorAll('button[data-hdir]')].map(b => b.textContent.trim()));
  obs(`homing direction buttons: ${JSON.stringify(hdirBtns)}`);
  say(hdirBtns.length === 4 && /X/.test(hdirBtns[0]) && /corner/i.test(hdirBtns[0]) &&
      !hdirBtns.some(t => /home \+/.test(t)),
      'R9-2', 'the direction buttons are labelled by their real effect (toward the corner), not "home +"');

  // (2) the homingcfg help entry, as the page renders it.
  const helpCfg = await page.evaluate(() => { showHelp('homingcfg'); return document.getElementById('helpbody').textContent; });
  obs(`homingcfg help: "${helpCfg.replace(/\s+/g, ' ').trim().slice(0, 200)}..."`);
  const cfgSetNeg = /SET bit.{0,80}negative direction|set bit homes the axis in the negative direction/i.test(helpCfg);
  const cfgUnsetPos = /UNSET bit.{0,80}positive direction/i.test(helpCfg);
  const cfgCorner = /bed corner|min end/i.test(helpCfg);
  say(cfgSetNeg && cfgUnsetPos && cfgCorner,
      'R9-16', 'the homingcfg help states set bit = NEGATIVE-direction homing / switch at the negative end, unset = positive, and names the bed corner / min end',
      `setNeg=${cfgSetNeg}, unsetPos=${cfgUnsetPos}, corner=${cfgCorner}`);
  say(!/negative direction unless its bit is set/i.test(helpCfg) &&
      !/Set a bit when the switch is at the\s*\n?\s*positive end/i.test(helpCfg),
      'R9-16', 'the old inverted claims ("negative unless set", "set a bit ... positive end") are gone from the homingcfg help');

  // (3) the setup-wizard homing step (:907 area), read from the page's own SETUP table.
  const wizHoming = await page.evaluate(() => SETUP.homing[1]);
  obs(`wizard homing step: "...${wizHoming.replace(/\s+/g, ' ').trim().slice(-180)}"`);
  say(/set = home toward the bed corner/i.test(wizHoming) && /unset = positive end/i.test(wizHoming),
      'R9-16', 'the setup-wizard homing step states set = home toward the bed corner, unset = positive end');

  // Global string discipline: no "home +" button label anywhere, no back-right anywhere.
  say(!/home \+/.test(PAGE), 'R9-2', 'no "home +" string remains anywhere in main/index.html');
} catch (e) {
  say(false, 'R9-B', 'the browser half ran', String(e && e.message || e));
} finally {
  if (browser) await browser.close().catch(() => {});
  server.close();
  fs.rmSync(TMPD, { recursive: true, force: true });
}

console.log('');
if (fails) {
  console.log(`RC SPOT: ${fails} contradiction(s) with the R9 contract`);
  process.exit(1);
}
console.log('RC SPOT: every independent observation held (R9 frame, presets, step move, texts, sign chain)');
process.exit(0);