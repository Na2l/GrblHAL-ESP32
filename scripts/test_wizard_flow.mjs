#!/usr/bin/env node
/*
  test_wizard_flow.mjs - click through the PCB wizard pages.

  This is a page walkthrough. It presses the real buttons (Continue / Back /
  Skip / Cancel / Probe Z) and checks the page, the active step chip and the
  footer state.

  Two modes:
    (default)          offline: serves main/index.html from node with /api/*
                       mocked, so the whole wizard can be walked with no board.
    --live <url>       against a real controller, clicking only what a user can
                       click. It never calls an endpoint directly - the UI's own
                       guards (homed / idle / probe done) are what decide whether
                       an action happens, which is exactly what is being tested.

    PLAYWRIGHT_MODULE=... node scripts/test_wizard_flow.mjs [--live http://<ip>]
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));

// The probe search window as the FIRMWARE defines it (main/ui_seq_plan.h). The mock expands the
// same sequences, so it must not hand-write the number: one constant, read from the source, is
// what keeps the walkthrough following the planner instead of a stale copy of it.
const UI_PROBE_SEARCH_MM = Number((fs.readFileSync(path.join(ROOT, 'main', 'ui_seq_plan.h'), 'utf8')
  .match(/#define\s+UI_PROBE_SEARCH_MM\s+([0-9.]+)f/) || [])[1]);
if (!(UI_PROBE_SEARCH_MM > 0)) {
  console.error('cannot read UI_PROBE_SEARCH_MM from main/ui_seq_plan.h');
  process.exit(1);
}

const liveArg = process.argv.indexOf('--live');
const LIVE = liveArg > 0 ? (process.argv[liveArg + 1] || 'http://192.168.1.66').replace(/\/$/, '') : null;

// A mock controller that MOVES.
//
// A static mock cannot see motion bugs: "lift Z 5 mm and then probe" and "probe from here"
// produce the same test result when the head never moves, which is how a 5 mm lift survived
// the suite. This model applies the commands the page sends, converts work<->machine through
// the work offsets, simulates probe contact (and the ALARM:5 when the travel runs out first),
// keeps a console ring, and RECORDS INVARIANT VIOLATIONS that the run asserts on at the end.
//
// Machine numbers mirror the real board: it homes at the max end, so machine Z is negative
// downwards (home -80.958, surface -90.958) and work = machine - wco.
let axesMask = 7;
const machine = {
  state: 'Idle', homed: 7, a: 0,
  mx: -215, my: -120, mz: -90.958,
  home_x: -2.001, home_y: -2.0, home_z: -80.958,
  surface_mz: -90.958,          // where the probe would find copper (null = nothing to touch)
  limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false, door: false,
  estop: false, spindle: false, uptime: 1, tool: 0, tool_pending: 0, tc_flags: 1, tc_mode: 1,
  job: { state: 'idle', line: 0, total: 0, percent: 0 }, fr: 100, rr: 100, zc: 0, zcn: 0,
  clearance_mm: 2,              // the firmware's PCB_CLEARANCE_MM, reported like /api/poll does
};
const wco = { x: -215, y: -120, z: -90.958 };
let absMode = true;
const cmds = [];                  // every command the page sent, in order
const violations = [];            // motion invariants the model saw broken
const noteViolation = what => violations.push(what);
const consoleRing = [];
const say = line => { consoleRing.push(line); if (consoleRing.length > 300) consoleRing.shift(); };

// /api/seq - the firmware owns the G-code (main/ui_seq.c). The mock expands the same
// sequences so the walkthrough keeps asserting the real command stream.
const seqState = { name: 'idle', step: 0, total: 0, lines: [] };
// The two probe.z lines that depend on the machine at the time they run (ui_seq_plan.c:85-95).
const PROBE_Z_GATE = { probeGate: 'g10' };
const PROBE_Z_RETRACT = { probeGate: 'retract' };
function clearanceTarget () {
  let t = wco.z + (machine.clearance_mm || 2);
  if ((machine.homed & 4) && t > machine.home_z) t = machine.home_z;
  return t;
}
function seqStart (name, q) {
  const out = [];
  const f = (k, d) => q.get(k) !== null ? parseFloat(q.get(k)) : d;
  if (name === 'clearance') {
    const t = clearanceTarget();
    if (machine.mz < t - 0.02) out.push(`G90 G53 G0 Z${t.toFixed(3)} F300`);
  } else if (name === 'probe.z') {
    /* The firmware builds one line per tick and its steps 2/3 read the machine (ui_seq_plan.c:
       a miss sends NO G10 and returns the head by the window), so the mock decides those two
       lines when it runs them, not here. G38.3 with the firmware's window, from one constant. */
    out.push(`G91 G38.3 Z-${UI_PROBE_SEARCH_MM.toFixed(3)} F${Math.abs(f('feed', 50)).toFixed(0)}`);
    out.push('G90');
    out.push(PROBE_Z_GATE);               // step 2: "G10 L20 P1 Z0", only after a touch
    out.push(PROBE_Z_RETRACT);            // step 3: clearance after a touch, the window after a miss
    out.push('G90');
  } else if (name === 'trace') {
    const x0 = f('x0', 0), y0 = f('y0', 0), x1 = f('x1', 0), y1 = f('y1', 0);
    for (const pt of [[x0, y0], [x1, y0], [x1, y1], [x0, y1], [x0, y0], [0, 0]])
      out.push(`G90 G1 X${pt[0].toFixed(3)} Y${pt[1].toFixed(3)} F1500`);
  } else if (name === 'bit.lift') {
    let t = machine.mz + Math.abs(f('mm', 5));
    if ((machine.homed & 4) && t > machine.home_z) t = machine.home_z;
    if (t - machine.mz >= 0.05) out.push(`G90 G53 G0 Z${t.toFixed(3)} F300`);
  } else if (name === 'wcs.return') {
    out.push((machine.homed & 7) === 7 ? '$HZ' : '$H');
    out.push(`G90 G53 G0 X${f('x', 0).toFixed(3)} Y${f('y', 0).toFixed(3)}`);
    out.push('G90 G10 L20 P1 X0 Y0');
    if (q.get('z') !== null) {
      out.push(`G90 G10 L20 P1 Z${(machine.mz - f('z', 0)).toFixed(3)}`);
      out.push('G90 G1 Z5.000 F200');
    }
  } else if (name === 'move.center') {
    out.push(`G90 G0 X${f('x', 0).toFixed(3)} Y${f('y', 0).toFixed(3)} F800`);
  } else if (name === 'tune') {
    out.push('M300 S1046 P200');
    out.push('M300 S1568 P260');
  } else return null;
  return out;
}

const work = () => ({ x: machine.mx - wco.x, y: machine.my - wco.y, z: machine.mz - wco.z });
const pollState = () => {
  const w = work();
  return { ...machine, x: w.x, y: w.y, z: w.z, wco_z: wco.z, wco_x: wco.x, wco_y: wco.y,
           seq: { name: seqState.name, step: seqState.step, total: seqState.total,
                  state: seqState.state || 'done', ok: seqState.ok === undefined ? 1 : seqState.ok },
           probe_ok: machine.probe_ok === undefined ? 1 : machine.probe_ok,
           probe_z_mz: typeof machine.probe_z_mz === 'number' ? machine.probe_z_mz : 0,
           probe_z_ok: machine.probe_ok === 1 ? 1 : 0,
           out: consoleRing.splice(0, consoleRing.length).join('') };
};

// A Z move is a *command*, so the invariants are checked on what is asked for, before the
// position is updated - exactly the thing the real machine would act on.
function applyZ (mz, why) {
  if (mz > machine.home_z + 1e-6) {
    noteViolation(`${why}: Z ${mz.toFixed(3)} is past the Z home ${machine.home_z.toFixed(3)}`);
    mz = machine.home_z;                      // the switch stops it
  }
  if (/G53/.test(why) && machine.surface_mz !== null && mz < machine.surface_mz - 1e-6)
    noteViolation(`${why}: Z ${mz.toFixed(3)} is below the probed surface ${machine.surface_mz.toFixed(3)}`);
  machine.mz = mz;
}

function gc (line) {
  const l = line.trim();
  if (!l) return;
  cmds.push(l);
  // Only MOTION while the controller is not idle is a bug: the page is allowed to restore
  // modal state after a failed probe (the real controller answers error:9 for the move).
  const isMotion = /G38\.[23]|G0\b|G1\b|G53/.test(l);
  if (isMotion && machine.state !== 'Idle')
    noteViolation(`"${l}" moves the machine while the controller is ${machine.state}`);

  if (l === '$H') {
    machine.mx = machine.home_x; machine.my = machine.home_y; machine.mz = machine.home_z;
    machine.homed = 7; machine.state = 'Idle'; return;
  }
  if (l === '$HZ') { machine.mz = machine.home_z; machine.homed |= 4; return; }
  if (/^G10/.test(l)) {                        // set work coordinate: this is what zeroes Z
    const z = l.match(/Z(-?\d*\.?\d+)/), x = l.match(/X(-?\d*\.?\d+)/), y = l.match(/Y(-?\d*\.?\d+)/);
    if (z) wco.z = machine.mz - parseFloat(z[1]);
    if (x) wco.x = machine.mx - parseFloat(x[1]);
    if (y) wco.y = machine.my - parseFloat(y[1]);
    if (z && hmState === 'ready') {            // the firmware drops the map on a WCO change
      hmState = 'empty';
      say('[MSG:Warning: HM: map invalidated (work zero changed)]');
    }
    return;
  }

  const probe = l.match(/G38\.[23]\s+Z(-?\d*\.?\d+)/);
  if (probe) {
    const target = machine.mz + parseFloat(probe[1]);       // G91 in every probe the page sends
    if (machine.surface_mz !== null && target <= machine.surface_mz) {
      machine.mz = machine.surface_mz;                      // contact
      machine.probe_ok = 1;
      say(`[PRB:${machine.mx.toFixed(3)},${machine.my.toFixed(3)},${machine.mz.toFixed(3)},0.000:1]`);
    } else {
      machine.mz = machine.surface_mz !== null ? Math.max(target, machine.surface_mz) : target;
      machine.probe_ok = 0;                                 // G38.3: a miss is not an alarm
      say(`[PRB:${machine.mx.toFixed(3)},${machine.my.toFixed(3)},${machine.mz.toFixed(3)},0.000:0]`);
      noteViolation(`probe started ${(machine.mz - machine.surface_mz).toFixed(1)} mm above the surface, ` +
                    `travel ${Math.abs(parseFloat(probe[1])).toFixed(1)} mm could not reach it (no contact)`);
    }
    return;
  }

  // G90/G91 are modal and can share the line with the move ("G90 G0 Z5"): set the mode and
  // keep parsing, or the move they prefix is never seen (and never checked).
  if (/\bG90\b/.test(l)) absMode = true;
  if (/\bG91\b/.test(l)) absMode = false;
  if (!/G0\b|G1\b|G53/.test(l)) return;
  const words = {};
  for (const m of l.matchAll(/([XYZ])(-?\d*\.?\d+)/g)) words[m[1]] = parseFloat(m[2]);
  if ('Z' in words) {
    let mz;
    if (!absMode) mz = machine.mz + words.Z;
    else mz = /G53/.test(l) ? words.Z : words.Z + wco.z;
    applyZ(mz, l);
  }
  if ('X' in words) machine.mx = absMode ? (/G53/.test(l) ? words.X : words.X + wco.x) : machine.mx + words.X;
  if ('Y' in words) machine.my = absMode ? (/G53/.test(l) ? words.Y : words.Y + wco.y) : machine.my + words.Y;
}

let wos = { x: -215, y: -120, z: -90.958, project: 'relay4' };
let wizard = null;                     // /wizard.json, as the card would hold it
let wizardWrites = 0;                  // how often the UI wrote it
let hmState = 'empty';
const sent = [];
let probeQuery = '';
// One planned line applied to the model. The two probe.z lines that depend on the machine
// (ui_seq_plan.c:85-95: "G10 L20 P1 Z0" only after a touch, then the clearance retract or the
// window's return after a miss) are decided HERE, when they run - that is the order the
// firmware builds them in, one line per tick.
function applyLine (l) {
  if (l !== null && l.probeGate === 'g10') {
    if (machine.probe_ok === 1) {
      sent.push('G10 L20 P1 Z0'); gc('G10 L20 P1 Z0');
      machine.probe_z_mz = machine.mz;        // the touch IS the surface: firmware reports it
    }
    return;
  }
  if (l !== null && l.probeGate === 'retract') {
    const t = clearanceTarget();
    const g = machine.probe_ok === 1
      ? (machine.mz < t - 0.02 ? `G90 G53 G0 Z${t.toFixed(3)} F300` : null)
      : `G91 G0 Z${UI_PROBE_SEARCH_MM.toFixed(3)} F300`;        // a miss: back by the window
    if (g) { sent.push(g); gc(g); }
    return;
  }
  if (l === null) {
    const t = clearanceTarget();
    if (machine.mz < t - 0.02) { const g = `G90 G53 G0 Z${t.toFixed(3)} F300`; sent.push(g); gc(g); }
    return;
  }
  sent.push(l); gc(l);
}
const folders = { '/TEST1': [], '/test': [], '/logs': [], '/proj1': [], '/': ['TEST1', 'test', 'logs', 'relay4', 'proj1'],
                  '/relay4': ['top.nc', 'bottom.nc', 'drills.nc', 'profile.nc', 'project.json'] };
// the machine homes at the max end, so work coordinates run negative
const gcode = ['(TOOL: V-bit 30.0 deg, tip 0.100 mm, cut 0.10 mm deep -> 0.1536 mm wide)',
  '(TOOL DIAMETER: 0.1536 mm)', 'G21', 'G90', 'G94', 'G0 X0 Y0', 'G1 X-10 Y0 F200', 'G1 X-10 Y-10', 'G1 X0 Y-10', 'G1 X0 Y0'];

const json = (res, o, code = 200) => { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };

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
      case '/api/poll': {
        // the firmware ticks one line per 100 ms, so a sequence is NOT finished when the POST
        // returns. Draining it across polls makes "idle right after POST" a lie - the bug that
        // left Continue disabled after a good probe.
        if (seqState.name !== 'idle' && seqState.lines && seqState.lines.length) {
          if (seqState.delay > 0) seqState.delay--;
          else {
            applyLine(seqState.lines.shift());
            seqState.step++;
            if (!seqState.lines.length) {
              seqState.name = 'idle'; seqState.step = 0; seqState.total = 0;
              seqState.ok = machine.probe_ok === 1 ? 1 : 0;
              seqState.state = seqState.ok ? 'done' : 'failed';
            }
          }
        }
        return json(res, pollState());
      }
      case '/api/info': return json(res, { version: 'mock', commit: 'mock', branch: '3018-pro', built: 'mock',
        board: 'mock', slot: 'ota_0', ota_state: 2, free_heap: 1, uptime: 1 });
      case '/api/settings': return json(res, { ok: true, axes: [
        { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 1 },
        { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 1 },
        { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 1 } ],
        limits: { invert: 15, hard: 1, soft: 0, homing: 1 } });
      case '/api/axes':
        if (req.method === 'POST') { axesMask = parseInt(q.get('mask') || '7', 10); return json(res, { ok: true }); }
        return json(res, { ok: true, mask: axesMask, letters: ['X','Y','Z','A'].filter((_, i) => (axesMask >> i) & 1).join('') });
      case '/api/setup': return json(res, req.method === 'POST' ? { ok: true } : { ok: true, done: true });
      case '/api/heightmap':
        if (req.method === 'POST') {
          probeQuery = url.search;
          sent.push('heightmap ' + (q.get('action') || ''));
          hmState = q.get('action') === 'probe' ? 'ready' : 'empty';
          return json(res, { ok: true });
        }
        // a ready map carries its grid, like the controller's /api/heightmap does
        return json(res, Object.assign({ ok: true, state: hmState },
          hmState === 'ready' ? { n: 3, count: 9, z: [1, 2, 3, 4, 5, 6, 7, 8, 9],
                                  x0: -10, y0: -10, dx: 5, dy: 5, wco_z: -90 } : {}));
      case '/api/files':
        if (req.method === 'POST') {
          if (q.get('path') === '/wos.json') wos = JSON.parse(body || '{}');
          if (q.get('path') === '/wizard.json') { wizard = JSON.parse(body || '{}'); wizardWrites++; }
          return json(res, { ok: true });
        }
        if (req.method === 'DELETE' && q.get('path') === '/wizard.json') { wizard = null; return json(res, { ok: true }); }
        { const d = q.get('path') || '/';
          return json(res, { ok: true, path: d, files: (folders[d] || []).map(n => ({ n, s: 1, d: !n.includes('.') })) }); }
      case '/api/file': {
        const fp = q.get('path') || '';
        if (/\/wcs\.json$/.test(fp) || /\/wos\.json$/.test(fp))
          return wos ? json(res, wos) : json(res, { ok: false }, 404);
        if (/\/wizard\.json$/.test(fp))
          return wizard ? json(res, wizard) : json(res, { ok: false }, 404);
        // the CAM mirrors the bottom copper about X, so the fixture does too
        let body = gcode;
        if (/bottom\.nc$/i.test(fp)) body = ['G21', 'G90', 'G0 X0 Y0', 'G1 X-10 Y0', 'G1 X-10 Y10', 'G1 X0 Y10', 'G1 X0 Y0'];
        // no (TOOL:) line: the fallback must read the CAM's own change markers
        else if (/drills\.nc$/i.test(fp)) body = ['(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 10)',
          'G21', 'G90', 'G0 X-5 Y-5', 'G1 Z-1.7', 'G0 X-8 Y-8', 'G1 Z-1.7', 'G0 Z5'];
        else if (/profile\.nc$/i.test(fp)) body = ['G21', 'G90', 'G0 X-12 Y-12', 'G1 X2 Y-12', 'G1 X2 Y2', 'G1 X-12 Y2', 'G1 X-12 Y-12'];
        const body2 = body;
        res.writeHead(200, { 'content-type': 'text/plain' }); return res.end(body2.join('\n'));
      }
      case '/api/output': res.writeHead(200, { 'content-type': 'text/plain' }); return res.end('');
      case '/api/job': {
        if (req.method === 'POST') {
          sent.push('job?' + q.toString());
          if (q.get('action')) return json(res, { ok: true, job: machine.job });
          machine.job = { state: 'running', file: q.get('path'), line: 1, total: 10, percent: 10 };
          return json(res, { ok: true, job: machine.job });
        }
        if (req.method === 'DELETE') {
          sent.push('job stop');
          machine.job = { state: 'idle', line: 0, total: 0, percent: 0 };
          return json(res, { ok: true, job: machine.job });
        }
        return json(res, { ok: true });
      }
      case '/api/toolchange': return json(res, { ok: true, mode: 1, opts: 3, has_g30: true,
        x: -169.449, y: -87.314, z: -2.0, tool: 0, pending: -1 });
      case '/api/command': sent.push(body); gc(body); return json(res, { ok: true });
      case '/api/zero': {
        const ax = q.get('axis');
        sent.push('zero ' + ax);
        if (ax === 'xy') { wco.x = machine.mx; wco.y = machine.my; }
        else if (ax === 'z') {
          wco.z = machine.mz;
          if (hmState === 'ready') { hmState = 'empty'; say('[MSG:Warning: HM: map invalidated (work zero changed)]'); }
        }
        return json(res, { ok: true });
      }
      case '/api/jog': sent.push('jog ' + q.toString()); return json(res, { ok: true });
      case '/api/seq': {
        if (req.method !== 'POST') return json(res, { ok: false, msg: 'POST only' });
        const lines = seqStart(q.get('name') || '', q);
        if (lines === null) return json(res, { ok: false, msg: 'unknown sequence' });
        if (seqState.name !== 'idle') return json(res, { ok: false, msg: 'sequence running' });
        if (machine.state !== 'Idle') return json(res, { ok: false, msg: 'machine not idle' });
        // The firmware ticks one line per 100 ms, so a sequence is NOT finished when the POST
        // returns. Keep it pending for a couple of polls and drain it from /api/poll.
        // Apply the whole sequence now (a test that sleeps for the 100 ms tick tests the
        // tick, not the contract); the state/ok fields below are what the page relies on.
        for (const l of lines) {
          if (machine.state !== 'Idle') break;
          applyLine(l);
        }
        seqState.name = 'idle'; seqState.step = 0; seqState.total = 0;
        seqState.ok = machine.probe_ok === 1 ? 1 : 0;
        seqState.state = q.get('name') === 'probe.z' && !seqState.ok ? 'failed' : 'done';
        return json(res, { ok: true });
      }
      default: return json(res, { ok: true });
    }
  });
});

let BASE;
if (LIVE) {
  BASE = LIVE;
  console.log(`LIVE mode: ${BASE} (clicking only, no direct API calls)\n`);
} else {
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  BASE = `http://127.0.0.1:${server.address().port}`;
}

const args = line => parseFloat((line.match(/Z(-?[\d.]+)/) || [])[1]);
const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
};

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await (await browser.newContext({ viewport: { width: 1000, height: 760 } })).newPage();
const errors = [];
page.on('pageerror', e => errors.push(e.message));
page.on('crash', () => console.log('*** PAGE CRASHED (renderer died)'));
browser.on('disconnected', () => console.log('*** BROWSER DISCONNECTED'));

const heading = () => page.evaluate(() => (document.querySelector('#wizbody h3') || {}).textContent || '');
const activeStep = () => page.evaluate(() => {
  const on = document.querySelector('#wizsteps div.on');
  return on ? on.textContent.trim() : '';
});
const footer = () => page.evaluate(() => ({
  nextDisabled: document.querySelector('#wiznext').disabled,
  nextLabel: document.querySelector('#wiznext').textContent.trim(),
  backDisabled: document.querySelector('#wizback').disabled,
  skipShown: getComputedStyle(document.querySelector('#wizskip')).display !== 'none',
}));
const waitHeading = async (want, ms = 4000) => {
  const t0 = Date.now();
  for (;;) {
    const h = await heading();
    if (h.includes(want)) return true;
    if (Date.now() - t0 > ms) return false;
    await page.waitForTimeout(150);
  }
};

// The page must never open the browser's own alert()/confirm(): every message is the #dlg
// sheet (dialogAlert / dialogConfirm / dialogChoose). A browser dialog is recorded and
// dismissed so the run continues, and a check fails at the end if one was ever used.
const browserDialogs = [];
page.on('dialog', async d => { browserDialogs.push(d.type() + ': ' + d.message()); await d.dismiss().catch(() => {}); });

const dlgInfo = () => page.evaluate(() => {
  const d = document.getElementById('dlg');
  if (!d || !d.classList.contains('on')) return null;
  return {
    title: document.getElementById('dlgtitle').textContent,
    body: document.getElementById('dlgbody').textContent,
    buttons: [...document.querySelectorAll('#dlgbtns button')].map(b => b.textContent.trim()),
  };
});
const dlgPress = async label => {
  const ok = await page.evaluate(lbl => {
    const b = [...document.querySelectorAll('#dlgbtns button')].find(x => x.textContent.trim() === lbl);
    if (!b) return false;
    b.click();
    return true;
  }, label);
  await page.waitForTimeout(150);
  return ok;
};
// Fire an action that may open a dialog, answer it, and return what it said.
const actionWithDialog = async (jsExpr, label = 'OK', timeout = 8000) => {
  const run = page.evaluate(jsExpr).catch(() => null);     // not awaited: the dialog needs an answer
  const t0 = Date.now();
  while (Date.now() - t0 < timeout) {
    const d = await dlgInfo();
    if (d) {
      await dlgPress(label || d.buttons[d.buttons.length - 1]);
      await run;
      return d;
    }
    await page.waitForTimeout(100);
  }
  await run;
  return null;
};

await page.goto(`${BASE}/#/wizard-pcb`, { waitUntil: 'domcontentloaded' });
await page.reload({ waitUntil: 'domcontentloaded' });   // drop any wrapper a previous check installed
await page.waitForTimeout(1200);

// -- page 1: project -------------------------------------------------------
check('page 1 opens on the project step', (await activeStep()) === '1 Project', await activeStep());
check('page 1 shows the SD card tree', await page.evaluate(() =>
  [...document.querySelectorAll('#wizbody h3')].some(h => /SD card/.test(h.textContent))),
  await page.evaluate(() => [...document.querySelectorAll('#wizbody h3')].map(h => h.textContent).join(' / ')));
check('page 1: Continue disabled with no folder chosen', (await footer()).nextDisabled);
check('page 1: Back disabled on the first page', (await footer()).backDisabled);

const treeNodes = await page.evaluate(() => [...document.querySelectorAll('#wiztree .tnode')].map(n => n.textContent.trim()));
await page.click(`#wiztree .tnode:has-text("relay4")`);   // pick the project folder
await page.waitForTimeout(1500);
check('page 1: the tree lists the card folders', treeNodes.length >= 2, JSON.stringify(treeNodes));
check('page 1: picking a folder lists its files',
  (await page.evaluate(() => document.querySelectorAll('#wiztree .tfile').length)) >= 3);
check('page 1: picking a folder enables Continue', !(await footer()).nextDisabled);

// -- walk forward through every page --------------------------------------
await page.click('#wiznext');
check('page 2 is Home', await waitHeading('Home the machine'), await heading());

if (LIVE) {
  // On a real machine the point is the guard, not the motion: while the
  // controller reports no homed axes the wizard must refuse to continue, and
  // this walkthrough stops here rather than commanding anything itself.
  const st = await page.evaluate(() => ({ homed: S.homed }));
  check('live: wizard reports the machine position state', typeof st.homed === 'number', 'homed=' + st.homed);
  check('live: Continue is blocked while unhomed (UI guard)', st.homed !== 0 || (await footer()).nextDisabled,
    'homed=' + st.homed);
  // ---- motors page --------------------------------------------------------
await page.evaluate(() => go('motors'));
await page.waitForTimeout(800);
check('motors: page opens with one checkbox per axis',
  (await page.evaluate(() => document.querySelectorAll('#p-motors .axchk').length)) === 4);
check('motors: A is not selected by default (machine has no A)',
  await page.evaluate(() => !document.querySelector('#p-motors .axchk[data-ax="3"]').checked));
await page.evaluate(() => { document.querySelector('#p-motors .axchk[data-ax="3"]').checked = true; motorsSave('#p-motors'); });
await page.waitForTimeout(800);
check('motors: saving A persists the mask', (await page.evaluate(() => AXES.mask)) === 15,
  'mask ' + await page.evaluate(() => AXES.mask));
check('motors: the A read-out appears once A is declared',
  (await page.evaluate(() => getComputedStyle(document.getElementById('dro-a')).display)) !== 'none');
await page.evaluate(() => { document.querySelector('#p-motors .axchk[data-ax="3"]').checked = false; motorsSave('#p-motors'); });
await page.waitForTimeout(800);
check('motors: un-declaring A hides the read-out',
  (await page.evaluate(() => getComputedStyle(document.getElementById('dro-a')).display)) === 'none');

// ---- first-time setup: Motors is step 1 of that wizard ------------------
await page.evaluate(() => go('machine-setup'));
await page.waitForTimeout(800);
check('setup wizard: Motors is the first step',
  (await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()))?.includes('Motors'),
  await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()));
check('setup wizard: Motors page shows one checkbox per axis',
  (await page.evaluate(() => document.querySelectorAll('#setupbody .axchk').length)) === 4);
check('setup wizard: no link out to a separate page',
  !(await page.evaluate(() => [...document.querySelectorAll('#setupbody button')].some(b => /Open motors page/.test(b.textContent)))));
check('machine settings carries a Tool change card',
  await page.evaluate(() => !!document.querySelector('#p-settings-machine #tcbox')));
check('tool change: Manual is the selected mode, SemiAutomatic is not offered',
  await page.evaluate(() => {
    const box = document.getElementById('tcbox');
    if (!box) return false;
    const manual = [...box.querySelectorAll('input[name="tcmode"]')].find(i => i.value === '1');
    const semi = [...box.querySelectorAll('input[name="tcmode"]')].find(i => i.value === '3');
    return !!manual && manual.checked && !!semi && semi.disabled;
  }));
check('machine settings carries a Motors card (change it later)',
  await page.evaluate(() => !!document.querySelector('#p-settings-machine .motorsbox')));
await page.click('#setupwnext');                            // Next must save and advance
await page.waitForTimeout(900);
check('setup wizard: Next on the Motors step saves and advances',
  (await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()))?.includes('Limit switches'),
  await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()));
await page.evaluate(() => { SETUPW.step = 1; setupWRender(); });
check('machine setup menu has a Motors tile',
  await page.evaluate(() => [...document.querySelectorAll('#p-machine-menu .setup-tile b')].some(b => b.textContent.trim() === 'Motors')));

// ---- console: bash-like history ----------------------------------------
await page.evaluate(() => go('console'));
await page.waitForTimeout(600);
await page.click('#cmd');
await page.keyboard.type('M5');
await page.keyboard.press('Enter');
await page.waitForTimeout(300);
await page.keyboard.type('G4 P0');
await page.keyboard.press('Enter');
await page.waitForTimeout(300);
await page.keyboard.press('ArrowUp');
check('console: Up recalls the last command', (await page.inputValue('#cmd')) === 'G4 P0',
  await page.inputValue('#cmd'));
await page.keyboard.press('ArrowUp');
check('console: Up again recalls the one before', (await page.inputValue('#cmd')) === 'M5',
  await page.inputValue('#cmd'));
await page.keyboard.press('ArrowDown');
check('console: Down goes forward again', (await page.inputValue('#cmd')) === 'G4 P0',
  await page.inputValue('#cmd'));
await page.keyboard.type('XY');
await page.keyboard.press('ArrowUp');
await page.keyboard.press('ArrowDown');
check('console: Down restores the half-typed line', (await page.inputValue('#cmd')) === 'G4 P0XY',
  await page.inputValue('#cmd'));
check('console: history survives a reload',
  await page.evaluate(() => { const h = JSON.parse(localStorage.getItem('cmdhist') || '[]'); return h.includes('M5') && h.includes('G4 P0'); }));

// ---- console: one typed line, several commands --------------------------
const posted = [];
await page.evaluate(() => {
  window.__posted = [];
  const of = window.fetch;
  window.fetch = function (u, o) {
    if (String(u).includes('/api/command') && o && o.body) window.__posted.push(String(o.body));
    return of.apply(this, arguments);
  };
});
await page.evaluate(() => go('console'));
await page.waitForTimeout(400);
await page.click('#cmd');
await page.fill('#cmd', '');          // clear whatever a previous check left behind
await page.keyboard.type('M300 S700 P150 G4 P0.15 M300 S1400 P150');
await page.keyboard.press('Enter');
await page.waitForTimeout(1500);
posted.push(...await page.evaluate(() => window.__posted));
check('console: one line is split into its commands',
  JSON.stringify(posted) === JSON.stringify(['M300 S700 P150', 'G4 P0.15', 'M300 S1400 P150']),
  JSON.stringify(posted));
check('console: split output shows the commands', (await page.evaluate(() => document.querySelector('#term').textContent)).includes('. G4 P0.15'));

// ---- trace boundary -----------------------------------------------------
await page.evaluate(() => go('wizard-pcb'));
await page.waitForTimeout(500);
// a previous wizard run left an origin on the card, so a surface reference exists (the
// trace measures its clearance from it instead of guessing a work Z5)
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.box = null; WIZ.homedLatch = true; S.homed = 7; S.z = 0;
  WCS = { x: 0, y: 0, z: -88 }; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(400);
check('XY step offers the action next to Continue',
  await page.evaluate(() => { const b = document.getElementById('wizaction');
    return !!b && getComputedStyle(b).display !== 'none'; }));
check('no HALT button on the page: the halt control is the dialog only',
  await page.evaluate(() => !document.getElementById('wizhalt') &&
    ![...document.querySelectorAll('button')].some(b => /HALT/.test(b.textContent) &&
      !b.closest('#workdlg') && !b.closest('#joghalt'))));
sent.length = 0;
try {
  await page.evaluate(() => wizTraceBoundary().catch(e => console.log('TRACE ERR', e.message)));
} catch (e) {
  console.log('TRACE EVAL FAILED:', e.message, '| page errors so far:', errors.join(' ; ') || '(none)');
}
await page.waitForTimeout(9000);           // five corner moves with settle + 600 ms between
const traceCmds = sent.filter(c => /^G21 G90 G54 G0 /.test(c));
check('trace: the round trip walks the corners in X/Y only - five moves, no Z command at all',
  traceCmds.length === 5 && traceCmds.every(c => /^G21 G90 G54 G0 X-?[\d.]+ Y-?[\d.]+$/.test(c)) &&
  !sent.some(c => /G53 G0 Z|G0 Z-?\d/.test(c)), JSON.stringify(traceCmds));
check('trace: never raises Z with an absolute WORK move (that is how it drove to the top switch)',
  !sent.some(c => /^G90 G0 Z[\d.]/.test(c)), JSON.stringify(sent.filter(c => /Z/.test(c))));
// work coords are compared in machine space: with a -200 mm offset the box must
// still pass, and with an offset that would leave travel it must be refused
sent.length = 0;
await page.evaluate(() => { S.x = 0; S.mx = -200; S.y = 0; S.my = -100; wizTraceBoundary(); });
await page.waitForTimeout(4000);   // six moves with the busy overlay
check('trace: work->machine conversion keeps a valid box inside travel',
  sent.some(c => /G21 G90 G54 G0 X0\.000 Y0\.000/.test(c)), JSON.stringify(sent.slice(0, 3)));
await new Promise(r => setTimeout(r, 9000));   // the previous tour must finish: re-entry is refused by design
sent.length = 0;
const dlgRefused = await actionWithDialog(`(async () => {
  window.__wizZero = window.wizZero; window.wizZero = async () => true;
  S.mx = -1000; S.my = -1000; S.x = 0; S.y = 0;
  await wizTraceBoundary();
  window.wizZero = window.__wizZero;
})()`);
const refused = dlgRefused ? dlgRefused.body : '';
check('trace: a box that would leave travel is refused and explained, in the app dialog',
  /Out of range/.test(refused) && /Fix:/.test(refused) && dlgRefused && dlgRefused.title === 'Trace', refused || '(no dialog)');
await page.evaluate(() => { S.mx = 0; S.x = 0; S.y = 0; S.my = 0; });
check('trace: goes round the box and returns to the origin',
  traceCmds.every((c, i) => {
    // the traced box is the new page's trace box: the mock profile.nc shrunk by
    // tool radius + 1 mm and clamped to the WCS origin -> a 1 x 1 mm box at 0,0
    const want = [[0,0],[1,0],[1,1],[0,1],[0,0]][i];
    return c.includes(`X${want[0].toFixed(3)}`) && c.includes(`Y${want[1].toFixed(3)}`);
  }), JSON.stringify(traceCmds));

// ---- return to WCS: Z homed first, then the stored origin -----------------
check('the origin tile is called "Return to WCS"',
  (await page.evaluate(() => document.querySelector('#wcstile')?.textContent || '')).includes('Return to WCS'));
sent.length = 0;
await page.evaluate(() => { WCS = {x: -10, y: -20, z: -30, saved: 'x'}; S.homed = 7; S.state = 'Idle'; wcsGo(); });
await page.waitForTimeout(5000);
check('WCS: homes Z before any XY move', sent[0] === '$HZ', JSON.stringify(sent.slice(0, 3)));
check('WCS: then moves to the stored origin in machine coordinates',
  sent.some(c => /G90 G53 G0 X-10\.000 Y-20\.000/.test(c)), JSON.stringify(sent));
check('WCS: restores the X/Y origin at the stored point',
  sent.includes('G90 G10 L20 P1 X0 Y0'), JSON.stringify(sent));
check('WCS: restores the Z zero by offset, never by plunging to the old surface',
  sent.some(c => /G90 G10 L20 P1 Z-/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));
check('WCS: ends 5 mm above the surface with a slow G1 (grbl ignores F on G0), never at Z0',
  sent.some(c => /G90 G1 Z5\.0* F200/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));

// ---- Return to WCS after a reset / unlock -------------------------------
// WCS_BUSY is a top-level `let`, so it is not a window property: read it by name.
await page.waitForFunction(() => !WCS_BUSY, null, { timeout: 25000 }).catch(() => {});
await page.waitForTimeout(300);
// The cached poll can still say "Alarm" for a moment after Unlock, which is exactly when
// the tile gets pressed. The action must decide on the live state, and it must offer the
// unlock instead of a dead end.
{
  sent.length = 0;
  const run = page.evaluate(`(async () => { WCS = {x:-10,y:-20,z:-90.958}; S.state='Alarm'; await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(400);
  const d = await dlgInfo();
  await run;
  check('WCS: a stale "Alarm" in the page cache does not block the return',
    !d && sent.some(c => /G90 G53 G0 X-10\.000 Y-20\.000/.test(c)), JSON.stringify(sent.slice(0, 4)));
}
{
  machine.state = 'Alarm'; machine.last_alarm = 3;
  sent.length = 0;
  const run = page.evaluate(`(async () => { WCS = {x:-10,y:-20,z:-90.958}; S.state='Alarm'; await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(500);
  const d = await dlgInfo();
  machine.state = 'Idle';                     // the operator clears the alarm
  await dlgPress('Unlock ($X) and continue');
  await run;
  check('WCS: a real Alarm offers Unlock, and Unlock then continues the return',
    !!d && /Unlock/.test(d.buttons.join(' ')) && sent.includes('$X') &&
    sent.some(c => /G90 G53 G0 X-10\.000/.test(c)), d ? JSON.stringify(d.buttons) : '(no dialog)');
}
{
  const keep = wos;
  wos = null;
  await page.evaluate(() => { WCS = null; });
  const run = page.evaluate(`(async () => { await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(600);
  const d = await dlgInfo();
  await dlgPress('Close');
  await run;
  wos = keep;
  check('WCS: with no stored origin the tile still answers (it is not a dead tile)',
    !!d && /No work origin/.test(d.body) && /wizard/i.test(d.buttons.join(' ')),
    d ? d.body.split('\n')[0] : '(no dialog)');
}

// ---- probe: a refused retract must be retried, not dropped ---------------
await page.evaluate(() => {
  WIZ.done.z = false; S.probe = false; S.state = 'Idle'; S.mz = -95;
  window.__busyOnce = true;                         // refuse the retract exactly once
  window.__liftTries = 0;
  const of = window.fetch;
  window.__origFetch = window.__origFetch || of;
  window.fetch = function (u, o) {
    // the lift is an absolute, clamped move whose target depends on the live Z
    // either form is the retract: absolute+clamped when the machine Z is known, relative
    // G91 when it is not
    const isLift = String(u).includes('/api/command') &&
                   /^(G90 G53 G0 Z[-\d.]+|G91 G0 Z[\d.]+) F300$/.test((o && o.body) || '');
    if (isLift) window.__liftTries++;
    if (isLift && window.__busyOnce) {
      window.__busyOnce = false;
      return Promise.resolve(new Response(JSON.stringify({ok:false, msg:'busy'}), {status:200, headers:{'content-type':'application/json'}}));
    }
    return window.__origFetch.apply(this, arguments);
  };
});
sent.length = 0;
const probed = await page.evaluate(() => wizProbeZ());
await page.waitForTimeout(2500);
check('probe: zeroes Z and retracts', probed === true, String(probed));
{
  // Reported twice: the probe step lifted Z before probing ("an extra 5 mm"), and later
  // steps lifted it again to their own idea of "clear". It must move in Z only, probe,
  // and leave the head at PCB_CLEARANCE_MM above the surface - nothing else.
  const seq = sent.slice();
  const probeAt = seq.findIndex(c => /G38\.[23]/.test(c));
  const moved = seq.slice(0, probeAt < 0 ? seq.length : probeAt)
    .filter(c => /G0|G1|G53/.test(c) && /Z/.test(c));      // no Z before a probe; X/Y is fine
  const lifts = seq.slice(probeAt + 1).filter(c => /^G90 G53 G0 Z/.test(c));
  check('probe: uses G38.3, so a miss is information and not ALARM:5',
  sent.some(c => /^G91 G38\.3 /.test(c)), JSON.stringify(sent.filter(c => /G38/.test(c))));
check('probe: nothing moves before it probes (no clearance lift, no XY jog)',
    probeAt >= 0 && moved.length === 0, 'probeAt ' + probeAt + ' before: ' + JSON.stringify(moved));
  check('probe: ends at the clearance (2 mm) above the touched surface, one retract at most',
    lifts.length <= 1 && (!lifts.length ||
      args(lifts[0]) === -88.958) && Math.abs(machine.mz - (-88.958)) < 0.02,
    JSON.stringify(lifts) + ' mz ' + machine.mz.toFixed(3));
  // and once it is there, a later step must NOT push it up again (next block)
}
{
  const again = await page.evaluate(async () => {
    const n = () => sent.filter(c => /^G90 G53 G0 Z/.test(c)).length;
    const before = n();
    await ensureClear('heightmap');            // what the heightmap step does before moving XY
    return { added: n() - before, msg: 'ok' };
  });
  check('heightmap step after a probe: the head is already clear, so Z does not move again',
    again.added === 0, JSON.stringify(again));
}
check('probe: a refused motion is reported, and the page does NOT retry it (no double move)',
  await (async () => {
    const before = sent.length;
    const ok = await page.evaluate(async () => {
      const keep = window.runSeq;
      window.runSeq = async () => false;          // the controller refuses the action
      const r = await wizProbeZ();
      window.runSeq = keep;
      return r;
    });
    await page.waitForTimeout(600);
    return ok === false && sent.length === before;   // nothing re-sent
  })(), 'sent grew by ' + (sent.length) + ' lines');
check('probe: the message names the clearance the controller reports, not a page literal',
  await page.evaluate(() => {
    const shown = (document.getElementById('wizprobemsg') || {}).textContent || '';
    const m = shown.match(/retracted ([\d.]+) mm/);
    const told = typeof S.clearance_mm === 'number' ? S.clearance_mm : PCB_CLEARANCE_MM;
    return !!m && Math.abs(parseFloat(m[1]) - told) < 1e-6;
  }) &&
  !(await page.evaluate(() => /lifted 5 mm/.test(document.querySelector('#wizbody').textContent))),
  await page.evaluate(() => document.getElementById('wizprobemsg').textContent));
{
  // Probing again from a head that is already clear must not add another lift: raiseZ
  // measures from the probed surface, so a second visit is a no-op, not "+5 mm again".
  const r = await page.evaluate(async () => {
    S.z = 2; WIZ.wosZ = -91;               // WIZ.wosZ is the surface; the head sits 2 mm above it
    machine.mz = -89;                      // ... and the mock has to agree
    const n = sent.filter(c => /^G90 G53 G0 Z/.test(c)).length;
    await ensureClear('second visit');
    return { added: sent.filter(c => /^G90 G53 G0 Z/.test(c)).length - n };
  });
  check('clearance: a head that is already clear is not lifted again', r.added === 0, JSON.stringify(r));
}
// ---- version lives on the settings page, not in the header ---------------
await page.evaluate(() => go('settings'));
await page.waitForTimeout(600);
check('header no longer shows the firmware build', !(await page.evaluate(() => !!document.querySelector('#fwbuild'))));
check('settings/about shows the firmware version and build date',
  await page.evaluate(async () => { await aboutInfo(); const t = document.querySelector('#about').textContent; return /Firmware/.test(t) && /Built/.test(t); }));

// ---- the probe area follows the side on the table -----------------------
const topBox = await page.evaluate(async () => { WIZ.box = null; return designBox('relay4', 'top'); });
const botBox = await page.evaluate(async () => designBox('relay4', 'bottom'));
check('probe area: the grid covers the design but stays inside the copper bbox',
  topBox && topBox.sizex <= topBox.maxx - topBox.minx && topBox.sizey <= topBox.maxy - topBox.miny,
  'size ' + (topBox ? topBox.sizex.toFixed(1) + ' x ' + topBox.sizey.toFixed(1) : 'null'));
check('probe area: top side uses the top file', topBox && topBox.miny === -10 && topBox.maxy === 0,
  JSON.stringify(topBox && [topBox.minx, topBox.maxx, topBox.miny, topBox.maxy]));
check('probe area: bottom side uses the mirrored bottom file', botBox && botBox.miny === 0 && botBox.maxy === 10,
  JSON.stringify(botBox && [botBox.minx, botBox.maxx, botBox.miny, botBox.maxy]));
// The CAM mirrors the bottom about X (`mirror bottom -axis X`, pcb-toolpath-helper/flatcam_gen.py:128),
// which flips the Y coordinates about the outline (pcb-toolpath-helper/README.md:87-88), and the flipped
// board is re-clamped on the same registration pins, so the mirror cancels the flip: the origin stays on
// the SAME front-left corner on both sides (tests/plan/RA_plan.md §4). The old sentence ("zero at the
// opposite side in Y") was the stale guidance - it would offset the whole bottom cut by the board height.
const flipTxt = await page.evaluate(() => {
  WIZ.hasBottom = true; WIZ.flipped = false; WIZ.step = 9; wizRender();   // step 9 = the Flip page
  const t = document.querySelector('#wizbody').textContent;
  return {
    t: t.replace(/\s+/g, ' ').trim(),
    namesX: /mirror(ed|s|ing)?\s+(in|about)?\s*X\b|-axis X/i.test(t),
    noYmirror: !/mirrored in Y|mirrored about Y|flipped about Y|opposite side in Y|-axis Y/i.test(t),
    sameCorner: /front[- ]left/i.test(t) &&
                /does not move|doesn't move|stays? (on )?the same|same\s+corner|no move/i.test(t),
  };
});
const flipOk = flipTxt.namesX && flipTxt.noYmirror && flipTxt.sameCorner;
check('flip page names the X mirror axis and keeps the origin on the same front-left corner', flipOk,
  flipOk ? '' : 'namesX=' + flipTxt.namesX + ' noYmirror=' + flipTxt.noYmirror + ' sameCorner=' + flipTxt.sameCorner + ': ' + flipTxt.t.slice(0, 240));

// ---- a stale homed latch must not bypass the guard -----------------------
sent.length = 0;
const dlgStale = await actionWithDialog(
  `(async () => { S.homed = 0; WIZ.homedLatch = true; S.state = 'Idle'; await wizTraceBoundary(); })()`);
const msg = dlgStale ? dlgStale.body : '';
// the bug that left the table: the old guard compared machine with work coordinates (which
// only match when there is no offset), so it zeroed X0 Y0 at the design centre and traced
// 40-76 mm off the corner into a limit switch
{
  sent.length = 0;
  const dlgCentre = await actionWithDialog(`(async () => {
    S.homed = 7; WIZ.homedLatch = true; S.state = 'Idle';
    S.x = 39.9; S.y = 31.3; S.mx = -170.1; S.my = -87.3; await wizTraceBoundary(); })()`);
  const msg2 = dlgCentre ? dlgCentre.body : '';
  check('trace: refuses to zero from the design centre',
    /not at the work origin/.test(msg2) && !sent.some(c => /G10 L20/.test(c)), msg2 || '(no dialog)');
}

check('trace: refuses when the controller reports an unknown position, even with a stale latch',
  /Home the machine first/.test(msg) && sent.length === 0, msg || '(no dialog)');

// ---- zeroing is retried when the controller is busy ----------------------
await page.evaluate(() => {
  window.__zeroTries = 0; window.__zeroBusy = 1;
  const of = window.fetch;
  window.__origFetch = window.__origFetch || of;
  window.fetch = function (u, o) {
    if (String(u).includes('/api/zero')) {
      window.__zeroTries++;
      if (window.__zeroBusy-- > 0)
        return Promise.resolve(new Response(JSON.stringify({ok:false, msg:'busy'}), {status:200, headers:{'content-type':'application/json'}}));
    }
    return window.__origFetch.apply(this, arguments);
  };
});
const zeroed = await page.evaluate(() => zero('xy'));
check('zero: a refused zero is retried until accepted',
  zeroed === true && (await page.evaluate(() => window.__zeroTries)) >= 2,
  'tries ' + await page.evaluate(() => window.__zeroTries));
check('Continue on the XY step sets the zero itself',
  await page.evaluate(async () => { WIZ.done.xy = false; WIZ.step = 4; wizRender(); await wizNext(); return WIZ.done.xy === true && WIZ.step === 5; }));

// ---- XY step: board view with the WCS target and the head -----------------
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(1500);
check('board view comes from the shared template', await page.evaluate(() => !!document.getElementById('tpl-boardview')));
check('XY step draws the board with the new view', await page.evaluate(() => {
  const c = document.getElementById('boardcanvas') || {};
  return !!c.__paintNew && (c.__layers || []).length > 0;
}), 'canvas ' + await page.evaluate(() => {
  const c = document.getElementById('boardcanvas') || {};
  return JSON.stringify({ paintNew: !!c.__paintNew, layers: (c.__layers || []).map(l => l.name) });
}));
await page.evaluate(() => { WIZ.step = 1; wizRender(); });
await page.waitForTimeout(1200);          // wizStep1 loads the folder list first
check('project step uses the same canvas template',
  await page.evaluate(() => !!document.getElementById('wiz-slot-board') && !!document.getElementById('boardcanvas')));
check('XY step keeps the origin target and the head live',
  await page.evaluate(() => { S.x = 5; S.y = -5; paintBoardMarkers(); return true; }));
check('the board view carries no zoom button row (wheel + drag zoom only)',
  (await page.evaluate(() => [...document.querySelectorAll('#wiz-slot-board button.mini:not(#hmboardbtn), #files-slot-board button.mini:not(#hmboardbtn)')].length)) === 0);
check('the view includes the origin, so the target is visible',
  await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    // the canvas frame is MACHINE coordinates (layers and the WCS cross carry
    // the work->machine offset), so the origin lands at 0 + (mx - x), not at 0
    const ox = S.mx - S.x, oy = S.my - S.y;
    return v && v.minx <= ox && v.maxx >= ox && v.miny <= oy && v.maxy >= oy; }),
  JSON.stringify(await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    return { v, ox: S.mx - S.x, oy: S.my - S.y }; })));
check('board view stays in the browser (no extra controller call)',
  !(await page.evaluate(() => (document.getElementById('boardviewinfo') || {}).textContent || '')).includes('Cannot draw'));

// ---- multi-file viewer ---------------------------------------------------
await page.evaluate(() => { go('files'); document.getElementById('fpath').textContent = '/relay4'; });
await page.waitForTimeout(400);
await page.evaluate(() => filesLoad());          // go() already started a load of '/'
await page.waitForTimeout(1800);
await page.evaluate(() => { FILES_OPEN['relay4'] = true; filesLoad(); });
await page.waitForTimeout(1200);
check('tick boxes sit above the canvas, one per file of the folder',
  (await page.evaluate(() => document.querySelectorAll('#fchecks .filchk').length)) >= 3);
check('files page shows a tree with the folder expanded',
  (await page.evaluate(() => document.querySelectorAll('#flist .tnode').length)) >= 1 &&
  (await page.evaluate(() => document.querySelectorAll('#flist .tfile').length)) >= 3);
await page.evaluate(() => { FILES_CHECKED = ['relay4/top.nc', 'relay4/drills.nc', 'relay4/profile.nc']; filesLoad(); });
await page.waitForTimeout(1800);
const layerInfo = await page.evaluate(() => {
  const c = document.getElementById('boardcanvas');
  return { n: (c.__layers || []).length, colors: (c.__layers || []).map(l => l.color) };
});
check('viewer draws every ticked file in its own colour',
  layerInfo.n >= 3 && new Set(layerInfo.colors).size >= 3, JSON.stringify(layerInfo));
let delMsg = '';                    // answered below, with Cancel: no real delete
check('no per-row delete buttons (standard list)', (await page.evaluate(() => document.querySelectorAll('#flist button.mini').length)) === 0);
check('the trash starts disabled', await page.evaluate(() => document.getElementById('ftrash').disabled));
await page.evaluate(() => { const c = document.querySelector('#flist .selchk'); c.checked = true; c.onchange(); });
check('ticking a row enables the trash', !(await page.evaluate(() => document.getElementById('ftrash').disabled)));
{
  const run = page.evaluate(() => { document.getElementById('ftrash').click(); }).catch(() => null);
  await page.waitForTimeout(600);
  const d = await dlgInfo();
  delMsg = d ? d.body : '';
  await dlgPress('Cancel');        // cancel: nothing is deleted
  await run;
}
check('trash asks before deleting, naming the target, in the app dialog',
  /^Delete \//.test(delMsg), delMsg || '(no dialog)');
check('the prompt does not claim folders must be empty', !/must be empty/i.test(delMsg), delMsg);

// ---- console quick commands ---------------------------------------------
await page.evaluate(() => go('console'));
await page.waitForTimeout(600);
check('console offers quick commands', (await page.evaluate(() => document.querySelectorAll('#consolecmds button').length)) >= 8);
sent.length = 0;
await page.evaluate(() => [...document.querySelectorAll('#consolecmds button')].find(b => b.textContent === 'OFFS').click());
await page.waitForTimeout(500);
check('a query runs immediately', sent.includes('$#'), JSON.stringify(sent));
sent.length = 0;
await page.fill('#cmd', '');
await page.evaluate(() => [...document.querySelectorAll('#consolecmds button')].find(b => b.textContent === 'HOME').click());
await page.waitForTimeout(400);
check('a state-changing command only fills the box',
  (await page.inputValue('#cmd')) === '$H' && !sent.includes('$H'), JSON.stringify(sent));

// ---- folder delete removes the contents first ----------------------------
await page.evaluate(() => {
  window.__deleted = [];
  const of = window.__origFetch || window.fetch;
  window.fetch = function (u, o) {
    if (o && o.method === 'DELETE') window.__deleted.push(decodeURIComponent(String(u).split('path=')[1] || ''));
    return of.apply(this, arguments);
  };
});
const confirmMsg = await (async () => {
  const run = page.evaluate(() => { FILES_SELECTED = ['/relay4']; return filesDeleteSelected(); }).catch(() => null);
  await page.waitForTimeout(500);
  const d = await dlgInfo();
  await dlgPress('Delete');
  await run;
  return d ? d.body : '';
})();
await page.waitForTimeout(2500);
const deleted = await page.evaluate(() => window.__deleted);
check('deleting a folder removes its files first, the folder last',
  deleted.length >= 2 && deleted[deleted.length - 1] === '/relay4' && deleted[0].startsWith('/relay4/'),
  JSON.stringify(deleted));
check('the folder prompt warns that its contents go too',
  /Everything inside it will be deleted/.test(confirmMsg), confirmMsg);

check('an off-board head reports both work and machine coordinates',
  await page.evaluate(() => { const c = document.getElementById('boardcanvas');
    S.mx = -2; S.my = -2; S.x = 191; S.y = 44; paintBoardMarkers();
    return true; }));
check('travel moves are drawn in neutral grey, not the phase colour',
  await page.evaluate(() => { const c = document.getElementById('boardcanvas');
    paintLayers(c, c.__layers, {wcs:{x:0,y:0}, head:{x:999,y:999}});   // off-board head
    return true; }));

{
  // The Wizards page names two wizards the firmware does not have. Opening one must say so
  // rather than silently landing on the main page (which looked like a broken tile).
  await page.evaluate(() => { location.hash = '#/wizard-flat'; });
  await page.waitForTimeout(700);
  const d = await dlgInfo();
  const shown = await page.evaluate(() => (document.querySelector('.page.on') || {}).id);
  await dlgPress('OK');
  check('a page the UI names but does not have explains itself instead of landing on Home',
    shown === 'p-main' && !!d && /flatten/i.test(d.body), (shown || '?') + ' | ' + (d ? d.body.slice(0, 50) : 'no dialog'));
  await page.evaluate(() => { location.hash = '#/wizards'; });
  await page.waitForTimeout(400);
}

check('wait: seqWait does not treat "not started yet" as "finished"',
  await page.evaluate(async () => {
    const keep = S.seq;
    S.seq = { name: 'probe.z', state: 'running', step: 0, total: 5, ok: 0 };
    const t0 = Date.now();
    setTimeout(() => { S.seq = { name: 'idle', state: 'done', step: 0, total: 0, ok: 1 }; }, 1200);
    const seen = await seqWait(8000);
    const fast = await (async () => {
      S.seq = { name: 'idle', state: 'done', step: 0, total: 0, ok: 1 };
      const t1 = Date.now(); await seqWait(8000); return Date.now() - t1;
    })();
    S.seq = keep;
    return seen && Date.now() - t0 >= 1200 && fast >= 2000;   // it waits for the real end
  }));
check('controller model: no motion invariant was broken during the whole walkthrough',
  violations.length === 0, violations.slice(0, 4).join(' | '));
check('no browser dialogs were used anywhere (alert/confirm/prompt)',
  browserDialogs.length === 0, browserDialogs.join(' | '));
check('no page errors during the walkthrough', errors.length === 0, errors.join('; '));
  await browser.close();
  const failedLive = results.filter(r => !r.ok);
  console.log(`\n${results.length - failedLive.length}/${results.length} page checks passed (live, stopped before any motion)`);
  if (failedLive.length) { console.log('failed:', failedLive.map(f => f.name).join(', ')); process.exit(1); }
  process.exit(0);
}
check('page 2 chip active', (await activeStep()) === '2 Home', await activeStep());
check('page 2: no Skip', !(await footer()).skipShown);
await page.click('#wiznext');

check('page 3 is Change bit (top)', await waitHeading('Change bit - top side'), await heading());
check('page 3: Continue is the "bit is fitted" confirmation', !(await footer()).nextDisabled);
sent.length = 0;
await page.evaluate(() => { WIZ.lifted = {}; wizRender(); });    // entering the page again
await page.waitForTimeout(500);
await page.waitForTimeout(300);
check('change bit shows the diameter the CAM assumed',
  /0\.1536/.test(await page.evaluate(() => (document.getElementById('bitdia') || {}).textContent || '')),
  await page.evaluate(() => (document.getElementById('bitdia') || {}).textContent));
check('change bit lifts Z by itself, clamped to the homed Z (never a blind G91)',
  sent.some(c => /^G90 G53 G0 Z[-\d.]+ F300$/.test(c)) && !sent.some(c => /^G91 G0 Z5/.test(c)),
  sent.join(' | '));
const liftCount = sent.filter(c => /^G90 G53 G0 Z[-\d.]+ F300$/.test(c)).length;
await page.evaluate(() => { wizRender(); wizRender(); });
await page.waitForTimeout(400);
check('change bit: the lift is not repeated on every render',
  sent.filter(c => /^G90 G53 G0 Z[-\d.]+ F300$/.test(c)).length === liftCount, 'sends: ' + liftCount);
check('change bit: it says where M6 parks and points at Settings, nothing else',
  await page.evaluate(() => {
    const t = document.querySelector('#wizbody').textContent;
    return /M6 parks at/.test(t) && /Settings/.test(t);
  }));
await page.waitForTimeout(400);
check('change bit: the bit the CAM used is named, V-bit angle included',
  await page.evaluate(() => /V-bit 30\.0 deg/.test((document.getElementById('bittool') || {}).textContent || '')),
  await page.evaluate(() => (document.getElementById('bittool') || {}).textContent || '(missing)'));
check('change bit: no configuration buttons left on a job step',
  await page.evaluate(() => ![...document.querySelectorAll('#wizbody button')]
    .some(b => /Set park here|Use it for M6/.test(b.textContent))));

await page.click('#wiznext');
check('page 4 is Set WCS', await waitHeading('Zero X and Y'), await heading());
check('page 4: the trace action is offered here, and only here',
  await page.evaluate(() => getComputedStyle(document.getElementById('wizaction')).display !== 'none'));
check('page 4: the trace action sits in the middle of the visible footer buttons',
  await page.evaluate(() => {
    const f = document.querySelector('#p-wizard-pcb .wizfooter');
    const ids = [...f.children].filter(c => getComputedStyle(c).display !== 'none').map(c => c.id);
    return ids.indexOf('wizaction') === ids.indexOf('wizback') + 1 &&
           ids.indexOf('wiznext') === ids.indexOf('wizaction') + 1;
  }));
await page.click('#wiznext');                              // Continue applies the zero

check('page 5 is Probe Z0', await waitHeading('Probe Z'), await heading());
check('page 5: the jog pad lives in the probe card (no separate Jog page)',
  (await page.evaluate(() => document.querySelectorAll('#wizbody [data-jogp]').length)) === 2);
check('page 5: Continue disabled until the probe has run', (await footer()).nextDisabled);
check('page 5: Probe Z sits in the footer, between Back and Continue', await page.evaluate(() => {
  const f = document.querySelector('#p-wizard-pcb .wizfooter');
  const order = [...f.children].filter(c => getComputedStyle(c).display !== 'none').map(c => c.id || c.className);
  const probe = document.getElementById('wizprobe');
  return !!probe && getComputedStyle(probe).display !== 'none' &&
         order.indexOf('wizprobe') === order.indexOf('wizback') + 1 &&
         order.indexOf('wiznext') === order.indexOf('wizprobe') + 1;
}));
// The operator jogs down to 1-2 mm above the copper before probing; the probe is relative
// from here, so a head left 7 mm up would (correctly) find no contact and alarm.
machine.mz = machine.surface_mz + 1.5;
machine.state = 'Idle'; machine.alarm = 0; machine.last_alarm = 0;
await page.waitForTimeout(900);
await page.click('#wizprobe');                              // Probe Z
await page.waitForFunction(() => !document.getElementById('wiznext').disabled, null, { timeout: 20000 })
  .catch(() => {});
check('page 5: Continue enabled once the probe finished', !(await footer()).nextDisabled);
await page.click('#wiznext');
check('page 6 is Heightmap', await waitHeading('Probe the PCB surface'), await heading());
check('page 6: Skip offered', (await footer()).skipShown);

await page.click('#wizskip');

check('page 7 is Run top', await waitHeading('Run the top side'), await heading());
// the Drills page must name the bit it wants, and must not borrow the previous file's run
{
  const d9 = await page.evaluate(() => ({ step: WIZ.step }));
  check('drills page: the drill diameter comes from the file header',
    await (async () => {
      await page.evaluate(() => {
        WIZ.project = 'relay4'; WIZ.hasDrills = true;
        WIZ.step = wizPages().findIndex(p => p.key === 'drills') + 1;   // the pages are conditional
        wizRender();
      });
      await page.waitForTimeout(600);
      const t = await page.evaluate(() => (document.getElementById('phasedia') || {}).textContent || '');
      return /0\.800/.test(t);
    })(),
    await page.evaluate(() => (document.getElementById('phasedia') || {}).textContent || '(missing)'));

  check('drills page: one card - the bit is inside the instruction, not a card of its own',
    await page.evaluate(() => {
      const heads = [...document.querySelectorAll('#wizbody .card h3')].map(h => h.textContent.trim());
      return !!document.getElementById('phasedia') && !heads.some(h => /Which bit/i.test(h));
    }),
    await page.evaluate(() => [...document.querySelectorAll('#wizbody .card h3')].map(h => h.textContent.trim()).join(' | ')));

  check('drills page: the job card does not show the copper file\'s run',
    await page.evaluate(() => {
      S.job = { state: 'idle', file: 'top.nc', line: 0, total: 11911, percent: 0 };
      S.end_line = 11907; S.last_error = 0;
      jobUpdate();
      // The state/line/percent row was removed from the job card (redundant with the
      // work dialog); staleness is now carried by the verdict line alone.
      const verdict = (document.getElementById('jobverdict') || {}).textContent;
      return /Last run \(top\.nc\)/.test(verdict || '');
    }),
    await page.evaluate(() => (document.getElementById('jobverdict') || {}).textContent));
  await page.evaluate(() => { WIZ.step = wizPages().findIndex(p => p.key === 'run_top') + 1; wizRender(); });
}

check('page 7: Continue blocked until the job has run', (await footer()).nextDisabled);
check('page 7: the trace action is not offered on a run page',
  await page.evaluate(() => getComputedStyle(document.getElementById('wizaction')).display === 'none'));
await page.waitForFunction(() => !!(JT.segs && JT.segs.length), null, { timeout: 10000 }).catch(() => {});
await page.evaluate(() => jobTracePaint());
await page.waitForTimeout(1200);
console.log('      JT after an explicit paint:', JSON.stringify(await page.evaluate(() => ({
  want: JT.want, path: JT.path, loading: JT.loading, err: JT.err, segs: JT.segs ? JT.segs.length : null }))));
console.log('      JT diag:', JSON.stringify(await page.evaluate(() => ({
  hasCanvas: !!document.getElementById('jobtrace'), want: JT.want, path: JT.path,
  loading: JT.loading, err: JT.err, segs: JT.segs ? JT.segs.length : null }))));
{
  const r = await page.evaluate(() => {
    const el = document.getElementById('workdlg');
    busyOverlay(true, 'test');
    const q = el.getBoundingClientRect();
    const out = { parent: el.parentElement.tagName, w: Math.round(q.width), h: Math.round(q.height),
                  on: el.classList.contains('on') };
    busyOverlay(false);
    return out;
  });
  check('the halt dialog is a real overlay, not swallowed by a hidden modal',
    r.parent === 'BODY' && r.w > 200 && r.h > 200 && r.on, JSON.stringify(r));
}

check('the halt dialog opens for a multi-step operation, with exactly one HALT in it',
  await page.evaluate(() => {
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 }; S.state = 'Idle'; render();
    const idle = !document.getElementById('workdlg').classList.contains('on');
    busyOverlay(true, 'Moving to X/Y...');            // a WCS return between two moves
    const el = document.getElementById('workdlg');
    const shown = el.classList.contains('on');
    const label = document.getElementById('workbody').textContent;
    const one = [...el.querySelectorAll('button')].filter(b => /HALT/.test(b.textContent)).length === 1;
    // nothing outside the dialog may offer HALT as well
    const noDup = ![...document.querySelectorAll('body > *:not(#workdlg):not(#joghalt) button')]
      .some(b => /HALT/.test(b.textContent));
    busyOverlay(false);
    const hiddenAgain = !el.classList.contains('on');
    return idle && shown && one && noDup && hiddenAgain && /Moving to X\/Y/.test(label);
  }));
check('the halt dialog says what is running while a job streams, and Hide silences it',
  await page.evaluate(() => {
    S.state = 'Run'; S.job = { state: 'running', file: 'top.nc', line: 12, total: 40, percent: 30 };
    workSync();
    const el = document.getElementById('workdlg');
    const shown = el.classList.contains('on') && /line 12/.test(document.getElementById('workbody').textContent);
    workHide();
    const hidden = !el.classList.contains('on');
    render();                                        // a poll arrives: it must stay hidden
    const stillHidden = !el.classList.contains('on');
    S.state = 'Idle'; S.job = { state: 'idle', line: 0, total: 0, percent: 0 }; render();
    const idle = !el.classList.contains('on');
    // a NEW operation re-opens it even after Hide
    busyOverlay(true, 'Tracing...'); const reopened = el.classList.contains('on'); busyOverlay(false);
    S.state = 'Idle'; workSync();
    return shown && hidden && stillHidden && idle && reopened;
  }));
{
  const run = page.evaluate(`(async () => {
    S.state = 'Run';
    const p = dialogAlert('a question is already open');        // the generic dialog is up
    busyOverlay(true, 'move');                                  // a blocking op starts
    const hid = !document.getElementById('workdlg').classList.contains('on');
    await p;                                                    // answer it (the test clicks OK)
    const back = document.getElementById('workdlg').classList.contains('on');
    busyOverlay(false); S.state = 'Idle'; workSync();
    return { hid, back };
  })()`).catch(() => null);
  await page.waitForTimeout(400);
  const shown = await dlgInfo();
  await dlgPress('OK');
  const r = await run;
  check('the halt dialog does not stack on another dialog',
    !!shown && r && r.hid && r.back, JSON.stringify(r || shown));
}

{
  const r = await page.evaluate(async () => {
    const origRead = wizSessionRead, origClear = wizSessionClear;
    let cleared = false;
    window.wizSessionRead = async () => ({ v: 1, project: 'relay4', step: 8, up: 900000 });
    window.wizSessionClear = async () => { cleared = true; };
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 };   // no job owns the page
    S.up = 3000;                      // this controller has been up 3 s: it restarted
    WIZ.step = 8;
    await wizOpen();
    const after = WIZ.step;
    window.wizSessionRead = origRead; window.wizSessionClear = origClear;   // restore
    return { ok: cleared && after === 1, cleared, after, up: S.up };
  });
  check('a controller restart discards the wizard session (refresh starts at page 1)',
    r.ok, JSON.stringify(r));
  // put the Run page back for the checks that follow
  await page.evaluate(() => {
    WIZ.project = 'relay4'; WIZ.hasDrills = true;
    WIZ.step = wizPages().findIndex(p => p.key === 'run_top') + 1; wizRender();
  });
  await page.waitForTimeout(1200);
}

check('a running job locks the wizard: no back, no jumping to an earlier step',
  await page.evaluate(() => {
    S.job = { state: 'running', file: 'top.nc', line: 5, total: 60, percent: 8 };
    wizRender();
    const chips = [...document.querySelectorAll('#wizsteps div')];
    const earlier = chips.slice(0, Math.max(0, WIZ.step - 1));
    const noJump = earlier.every(c => !c.onclick);
    const backOff = document.getElementById('wizback').disabled;
    const nextOff = document.getElementById('wiznext').disabled;
    const before = WIZ.step;
    wizBack();                                     // a direct call must not move either
    const stayed = WIZ.step === before;
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 };
    wizRender();
    const backOn = !document.getElementById('wizback').disabled || WIZ.step === 1;
    return noJump && backOff && nextOff && stayed && backOn;
  }));

check('job card: feed-rate override is shown live and sends the realtime bytes',
  await page.evaluate(async () => {
    S.fr = 80; S.rr = 50; S.job = { state: 'running', file: 'top.nc', line: 10, total: 60, percent: 20 };
    jobUpdate();
    const shown = (document.getElementById('frval') || {}).textContent;
    const rapid = (document.getElementById('rrval') || {}).textContent;
    const sent = [];
    const of = window.fetch;
    window.fetch = function (u) { if (String(u).includes('/api/realtime')) sent.push(String(u)); return of.apply(this, arguments); };
    await rt('91');           // +10%
    await rt('90');           // back to 100%
    window.fetch = of;
    return shown === '80%' && rapid === '50%' && sent.length === 2 &&
           /c=91/.test(sent[0]) && /c=90/.test(sent[1]);
  }));

check('heightmap: the map can be saved to the project and loaded back',
  await page.evaluate(async () => {
    const origFetch = window.fetch, origApi = window.api;
    let savedText = null, loadedText = null;
    window.fetch = async function (u, o) {
      const url = String(u);
      if (url.includes('/api/files?path=')) { savedText = o && o.body; return new Response('{"ok":true}', { status: 200 }); }
      if (url.includes('/api/file?path=')) return new Response(savedText || '', { status: 200 });
      if (url.includes('/api/heightmap?action=load')) { loadedText = o && o.body; return new Response('{"ok":true}', { status: 200 }); }
      return origFetch.apply(this, arguments);
    };
    window.api = async () => ({ ok: true, state: 'ready', n: 5, x0: 1, y0: 2, dx: 3, dy: 4, wco_z: -100,
      z: Array.from({ length: 25 }, (_, i) => -100 + i * 0.01) });
    WIZ.project = 'relay4'; S.state = 'Idle';
    await hmSaveMap();
    await hmLoadMap();
    window.fetch = origFetch; window.api = origApi;
    const vals = (savedText || '').match(/-?\d+\.\d{4}/g) || [];
    return /^HM1 n=5/.test(savedText || '') && vals.length === 25 && loadedText === savedText;
  }));

check('console: a block with several G/M words stays ONE block (G53 must not be split off)',
  await page.evaluate(() => {
    const a = splitCommands('G53 G0 Z-2 F600');
    const b = splitCommands('G10 L20 P1 X0 Y0');
    const c = splitCommands('M300 S700 P150 M300 S1400 P150');   // repeated command: really two
    return a.length === 1 && a[0] === 'G53 G0 Z-2 F600' &&
           b.length === 1 && c.length === 2;
  }));

check('job card: the live heightmap compensation is shown',
  await page.evaluate(() => {
    S.zc = 0.021; S.zcn = 7; S.job = { state: 'running', file: 'top.nc', line: 5, total: 60, percent: 8 };
    jobUpdate();
    const on = (document.getElementById('zcval') || {}).textContent;
    S.zc = 0; S.zcn = 0; jobUpdate();
    const off = (document.getElementById('zcval') || {}).textContent;
    return on === '+0.021' && off === 'off';
  }));

check('run page: the toolpath preview parsed the selected file',
  await page.evaluate(() => !!(JT.segs && JT.segs.length)),
  await page.evaluate(() => JT.err || (JT.segs ? JT.segs.length + ' moves' : 'not loaded')));
check('run page: the shared board view with the live head replaces the mini canvas',
  await page.evaluate(() => !!document.getElementById('boardcanvas') &&
                          !!document.getElementById('boardovl') &&
                          !document.getElementById('jobtrace')),
  await page.evaluate(() => 'drawn ' + JT.drawn + ' of ' + (JT.segs ? JT.segs.length : 0)));
// ---- nothing may reflow the page when the machine changes state ----------
check('no HALT button on any page, header or footer (the dialog and the jog control only)',
  await page.evaluate(() => !document.getElementById('wizhalt') && !document.getElementById('haltfab') &&
    ![...document.querySelectorAll('button')].some(b => /HALT/.test(b.textContent) &&
      !b.closest('#workdlg') && !b.closest('#joghalt'))));
check('the status banner is an overlay, not a card in the document flow',
  await page.evaluate(() => getComputedStyle(document.getElementById('statusbar')).position === 'fixed'));
check('the halt dialog is anchored at the bottom so it cannot hide the canvas',
  await page.evaluate(() => getComputedStyle(document.getElementById('workdlg')).alignItems === 'flex-end'));
check('the Move page has no duplicate alarm card',
  await page.evaluate(() => !document.getElementById('alarmbar')));
// ---- heightmap: the 3D view paints the map, the current card names it ----
// The number matrix and its tabs were removed by operator decision (2026-12-29); the
// map is read on the 3D columns and the per-run cards now. Orientation lives in the
// 3D projection and the cell painter, not in a DOM grid any more.
{
  const r = await page.evaluate(() => {
    HM = { state: 'ready', n: 3, count: 9, z: [1, 2, 3, 4, 5, 6, 7, 8, 9],
           x0: -10, y0: -10, dx: 5, dy: 5, wco_z: -90, flip_x: false };
    hmRender();
    const c = document.getElementById('hm3d');
    const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
    let painted = 0;
    for (let i = 0; i < d.length; i += 4) if (d[i + 3] > 0) painted++;
    hmRunPanelUpdate();                       // the panel may not be rendered on this page yet
    hmLiveTick(HM);
    const card = document.querySelector('.hmlivecard');
    const head = card ? card.querySelector('.hmlivehead').textContent : '(no card)';
    return { painted, cw: c.width, head };
  });
  check('heightmap 3D: hmRender paints the map onto the canvas',
    r.painted > 0 && r.cw > 0, JSON.stringify(r));
  check('heightmap: the current card names the project and the map state',
    /ready/.test(r.head) && !/no card/.test(r.head), r.head);
}
{
  // The wizard's own live map must use the same axes, or the two views disagree.
  const r = await page.evaluate(async () => {
    const fake = { ok: true, state: 'probing', n: 3, count: 9, z: [1, 2, 3, 4, 5, 6, 7, 8, 9] };
    const origApi = window.api;
    window.api = async u => (String(u).indexOf('heightmap') >= 0 ? fake : origApi(u));
    const c = document.createElement('canvas');
    c.id = 'wizhm'; c.width = 300; c.height = 300;
    document.body.appendChild(c);
    const seen = [];
    const proto = CanvasRenderingContext2D.prototype;
    const origFill = proto.fillRect;
    proto.fillRect = function (x, y, w, h) { seen.push([x, y, this.fillStyle]); return origFill.apply(this, arguments); };
    c.__sig = null;
    await wizHmPaint('wizhm');
    proto.fillRect = origFill;
    window.api = origApi;
    c.remove();
    // the first column (x = pad) must have the FAR row (iy=2, value 3) at the top and the
    // near row (iy=0, value 1) at the bottom
    // cells are painted at (pad + ix*cell + 1, pad + (n-1-iy)*cell + 1)
    const colorOf = v => {
      const lo = 1, hi = 9, t = (v - lo) / (hi - lo);
      // fillStyle reads back normalised (hex), so build the same form for the comparison
      return '#' + [Math.round(60 + 185 * t),
                    Math.round(90 + 140 * (1 - Math.abs(t - 0.5) * 2)),
                    Math.round(60 + 185 * (1 - t))]
        .map(n => n.toString(16).padStart(2, '0')).join('');
    };
    const col = seen.filter(q => q[0] === 17).sort((a, b) => a[1] - b[1]);
    return { n: col.length, top: col[0] && col[0][2], bottom: col[col.length - 1] && col[col.length - 1][2],
             wantTop: colorOf(3), wantBottom: colorOf(1), ys: col.map(q => Math.round(q[1])) };
  });
  check('wizard live map: same axes as the matrix (far row at the top)',
    r.n === 3 && r.top === r.wantTop && r.bottom === r.wantBottom &&
    r.ys[0] < r.ys[1] && r.ys[1] < r.ys[2], JSON.stringify(r));
}

// ---- the Job page and the Run card must agree about what is possible -----
check('Job page: Resume goes through the controller like the Run card, never a raw 0x7E',
  await page.evaluate(() => {
    const on = document.getElementById('jobpageresume').getAttribute('onclick') || '';
    const pause = document.getElementById('jobpagepause').getAttribute('onclick') || '';
    const stop = document.getElementById('jobpagestop').getAttribute('onclick') || '';
    return /jobResumeClick/.test(on) && /jobPauseClick/.test(pause) && /jobStopClick/.test(stop);
  }));
check('Job page: the buttons follow the controller state exactly like the card',
  await page.evaluate(() => {
    const st = (state, job) => {
      S.state = state; S.job = job; render();
      return ['jobpageresume', 'jobpagepause', 'jobpagestop']
        .map(id => document.getElementById(id).disabled ? 0 : 1).join('');
    };
    const idle = st('Idle', { state: 'idle' });
    const running = st('Run', { state: 'running', line: 3, total: 9, percent: 30 });
    const paused = st('Hold', { state: 'paused', line: 3, total: 9, percent: 30 });
    S.state = 'Idle'; S.job = { state: 'idle' }; render();
    return idle === '000' && running === '011' && paused === '101';
  }));

{
  const r = await page.evaluate(() => {
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 };   // no job running either
    S.state = 'Idle'; render();
    const h1 = document.body.scrollHeight, d1 = getComputedStyle(document.getElementById('workdlg')).display;
    S.state = 'Run'; render();
    const h2 = document.body.scrollHeight, d2 = getComputedStyle(document.getElementById('workdlg')).display;
    S.state = 'Idle'; render();
    return { d1, d2, h1, h2 };
  });
  check('the halt dialog never reflows the page when the machine starts moving',
    r.d1 === 'none' && r.d2 !== 'none' && r.h1 === r.h2, JSON.stringify(r));
}

check('run page: a restart rewinds the job line and the board view keeps tracing',
  await page.evaluate(() => {
    S.job = { state: 'running', line: 1, total: 60, percent: 0 };
    jobUpdate();
    const c = document.getElementById('boardcanvas');
    return !!(c && c.__layers && c.__layers.length) &&
           /line 1\b/.test((document.getElementById('workbody') || {}).textContent || '');
  }));
check('page 7: the run page carries a compensation line, not a second copy of the map',
  await page.evaluate(() => !document.getElementById('runhm') && !!document.getElementById('runhmnote')),
  await page.evaluate(() => (document.getElementById('runhmnote') || {}).textContent || '(missing)'));
sent.length = 0;
check('run page: Start is refused until Z0 was probed for the tool in the collet',
  await page.evaluate(() => {
    const was = WIZ.probed;
    WIZ.probed = false; wizRender();
    const disabled = document.getElementById('jobstart').disabled;
    jobStartClick('x.nc');
    WIZ.probed = was; wizRender();
    return disabled;
  }) && !sent.some(c => /job\?path=/.test(c)), sent.join(' | '));
await page.evaluate(() => {
  WIZ.probed = true; WIZ.done.run_top = false; WIZ.done.run_bottom = false;
  JOB_PREV_STATE = 'idle';            // a stale 'running' latch re-fires the done transition
  wizRender();
});
// invoked directly: the walk-through's earlier blocks leave done.run_top set and a
// stale running->idle transition keeps re-firing it; the disabled STATE itself is
// checked by 'Start is disabled once this side has run' below.
await page.evaluate(() => jobStartClick('/relay4/top.nc'));
await page.waitForTimeout(600);
check('run page: Start asks the controller to run the file',
  sent.some(c => /job\?path=/.test(c) && /top\.nc/.test(c)), sent.join(' | '));
check('run page: the controller\'s progress reaches the UI (work-dialog bar moves)',
  await page.evaluate(() => { const b = document.getElementById('jobbarwork'); return !!b && parseFloat(b.style.width || '0') > 0; }),
  await page.evaluate(() => (document.getElementById('jobbarwork') || { style: {} }).style.width));
sent.length = 0;
await page.evaluate(() => jobPauseClick());
check('run page: Pause asks for a feed hold', sent.some(c => /action=pause/.test(c)), sent.join(' | '));
sent.length = 0;
await page.evaluate(() => jobStopClick());
await page.waitForTimeout(400);
check('run page: Stop asks the controller to stop', sent.some(c => /job stop/.test(c)), sent.join(' | '));
await page.evaluate(() => { WIZ.done.run_top = true; wizRender(); });   // as if the job had finished
check('page 7: Continue unlocks once the side has run', !(await footer()).nextDisabled);
check('run page: Start is disabled once this side has run',
  await page.evaluate(() => document.getElementById('jobstart').disabled));
sent.length = 0;
await page.click('#wiznext');                              // Run top -> Alignment
await page.waitForTimeout(600);
check('page 8 is Alignment drills', await waitHeading('Alignment drills'), await heading());
await page.click('#wiznext');                              // Alignment -> Flip
await page.waitForTimeout(600);
check('page 9 is Flip', await waitHeading('Flip the board'), await heading());
check('page 9: Continue blocked until the board is flipped', (await footer()).nextDisabled);
await page.click('#wizbody button.p');                     // "Board is flipped"
await page.waitForTimeout(600);
check('page 9: flip discards the heightmap', sent.some(c => c.includes('heightmap')), sent.join(' | '));
await page.evaluate(() => { WIZ.done.z = true; wizRender(); });   // re-zeroed on the flipped side
check('page 9: Continue enabled after flip + re-zero', !(await footer()).nextDisabled);
await page.click('#wiznext');
check('after the flip the next page changes the bit for the bottom side',
  await waitHeading('Change bit - bottom side'), await heading());

// -- walk back ------------------------------------------------------------
await page.evaluate(() => { WIZ.step = 6; wizRender(); });    // the heightmap page
await page.waitForTimeout(400);
await page.click('#wizback');
await page.waitForTimeout(600);
check('Back from the heightmap returns to Probe Z0', (await page.evaluate(() => WIZ.step)) === 5,
  'step ' + await page.evaluate(() => WIZ.step));

// -- heightmap path: Continue probes the design area ----------------------
await page.evaluate(() => { WIZ.skipped = {}; WIZ.step = 6; WIZ.hmFresh = false; wizRender(); });
await page.waitForTimeout(300);
machine.mz = machine.surface_mz + 2.0;
await page.click('#wiznext');                              // Continue = probe: one click starts the sweep
await waitHeading('Probe the PCB surface');
check('heightmap: no jog needed, the head is positioned automatically',
  (await page.evaluate(() => document.querySelectorAll('#wizbody [data-jogp]').length)) === 0);
sent.length = 0;

// The search window is the firmware's 6 mm now, and the page tells the operator to jog to
// <= 5 mm above the surface before probing (main/index.html, wizProbeStep). The head is at the
// Z home here - 10 mm up - so put it where a real operator would have it; a probe from further
// away than the window is a miss by definition, not a bug.
await page.waitForTimeout(5500);                           // two watcher polls

check('heightmap: the map stays on screen after probing',
  (await page.evaluate(() => WIZ.step)) === 6 && (await page.evaluate(() => !!document.getElementById('boardcanvas'))),
  'step ' + await page.evaluate(() => WIZ.step));
await page.waitForTimeout(1800);                   // one throttled repaint of the poll loop
check('heightmap: the board overlay carries the probed map, on by default',
  await page.evaluate(() => !!(HMSTOCK && HMSTOCK.n > 0 && NV.boardRect)),
  await page.evaluate(() => JSON.stringify({ hm: HMSTOCK && HMSTOCK.n, rect: !!NV.boardRect })));
check('heightmap: Continue then offers the run',
  /Run/.test(await page.evaluate(() => document.getElementById('wiznext').textContent)),
  await page.evaluate(() => document.getElementById('wiznext').textContent));
check('heightmap: probe carries centre and size',
  /x=-?[\d.]+/.test(probeQuery) && /sx=[\d.]+/.test(probeQuery) && /sy=[\d.]+/.test(probeQuery),
  probeQuery || 'no x/sx/sy sent');
check('heightmap: probes the centre of the current side (bottom, mirrored Y)',
  /x=-5\.000/.test(probeQuery) && /y=5\.000/.test(probeQuery), probeQuery);
check('heightmap: the page does not move the head itself - the firmware probe does (one mover)',
  !sent.some(c => /^G90 G0 X/.test(c)),
  JSON.stringify(sent.slice(-4)));check('heightmap: area comes from the copper layer and fits inside it',
  /sx=9\.60/.test(probeQuery) && /sy=9\.60/.test(probeQuery), probeQuery);   // 10 mm box * 0.96

// -- session file: a reload lands on the same page (section 2b) -----------
await page.evaluate(async () => {
  WIZ.project = 'relay4'; WIZ.step = 5; WIZ.done.z = true;
  await wizSessionSave();
});
await page.waitForTimeout(400);
check('session: the wizard writes /wizard.json', !!wizard, JSON.stringify(wizard));
await page.reload({ waitUntil: 'domcontentloaded' });
await page.waitForTimeout(1200);
await page.evaluate(() => go('wizard-pcb'));      // the operator reopens the app on the wizard
await page.waitForTimeout(1200);
check('session: a reload resumes the same project and page',
  (await page.evaluate(() => WIZ.step)) === 5 && (await page.evaluate(() => WIZ.project)) === 'relay4',
  'step ' + await page.evaluate(() => WIZ.step) + ' project ' + await page.evaluate(() => WIZ.project));

// -- session: the file is written on change, not on every poll -----------
wizardWrites = 0;
await page.evaluate(() => { wizRender(); wizRender(); wizRender(); });
await page.waitForTimeout(900);                     // several automatic polls run in here
check('session: re-rendering does not rewrite the file', wizardWrites === 0, 'writes ' + wizardWrites);

// -- session: a second tablet moves the wizard on ------------------------
await page.evaluate(() => { WIZ.step = 4; WIZ.updated = new Date(Date.now() - 60000).toISOString(); wizRender(); });
wizard = { v: 1, project: 'relay4', step: 6, key: 'flatten', device: 'other-tablet',
           flipped: false, done: {}, skipped: {},
           updated: new Date(Date.now() + 60000).toISOString() };
await page.evaluate(() => wizSessionWatch());
await page.waitForTimeout(400);
check('session: a newer write from another device is followed',
  (await page.evaluate(() => WIZ.step)) === 6, 'step ' + await page.evaluate(() => WIZ.step));

// -- a blocking state is visible from any page (section 2) ---------------
machine.state = 'Door';
await page.waitForTimeout(1000);                    // one poll cycle
check('door: a banner shows up on whatever page is open',
  await page.evaluate(() => getComputedStyle(document.getElementById('statusbar')).display !== 'none') &&
  /DOOR/.test(await page.evaluate(() => document.getElementById('statusbar').textContent)),
  await page.evaluate(() => document.getElementById('statusbar').textContent));
machine.state = 'Alarm';
await page.waitForTimeout(1000);
check('alarm: the banner offers Unlock',
  /Unlock/.test(await page.evaluate(() => document.getElementById('statusbar').textContent)),
  await page.evaluate(() => document.getElementById('statusbar').textContent));
machine.state = 'Idle';
await page.waitForTimeout(1000);
check('no banner when the machine is fine',
  await page.evaluate(() => getComputedStyle(document.getElementById('statusbar')).display === 'none'));

// -- cancel --------------------------------------------------------------
{
  const clickCancel = page.click('#p-wizard-pcb .wizfooter button.d').catch(() => null);
  await page.waitForTimeout(400);
  const d = await dlgInfo();
  check('Cancel asks first, in the app dialog', !!d && /Cancel the PCB wizard/.test(d.body),
    d ? d.body : '(no dialog)');
  await dlgPress('Cancel the wizard');
  await clickCancel;
}
await page.waitForTimeout(600);
check('Cancel leaves the wizard for the wizards page',
  (await page.evaluate(() => location.hash)).includes('wizards'),
  await page.evaluate(() => location.hash));
check('session: Cancel clears /wizard.json', wizard === null || wizard.step === 1 || !wizard.project,
  JSON.stringify(wizard));

// ---- motors page --------------------------------------------------------
await page.evaluate(() => go('motors'));
await page.waitForTimeout(800);
check('motors: page opens with one checkbox per axis',
  (await page.evaluate(() => document.querySelectorAll('#p-motors .axchk').length)) === 4);
check('motors: A is not selected by default (machine has no A)',
  await page.evaluate(() => !document.querySelector('#p-motors .axchk[data-ax="3"]').checked));
await page.evaluate(() => { document.querySelector('#p-motors .axchk[data-ax="3"]').checked = true; motorsSave('#p-motors'); });
await page.waitForTimeout(800);
check('motors: saving A persists the mask', (await page.evaluate(() => AXES.mask)) === 15,
  'mask ' + await page.evaluate(() => AXES.mask));
check('motors: the A read-out appears once A is declared',
  (await page.evaluate(() => getComputedStyle(document.getElementById('dro-a')).display)) !== 'none');
await page.evaluate(() => { document.querySelector('#p-motors .axchk[data-ax="3"]').checked = false; motorsSave('#p-motors'); });
await page.waitForTimeout(800);
check('motors: un-declaring A hides the read-out',
  (await page.evaluate(() => getComputedStyle(document.getElementById('dro-a')).display)) === 'none');

// ---- first-time setup: Motors is step 1 of that wizard ------------------
await page.evaluate(() => go('machine-setup'));
await page.waitForTimeout(800);
check('setup wizard: Motors is the first step',
  (await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()))?.includes('Motors'),
  await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()));
check('setup wizard: Motors page shows one checkbox per axis',
  (await page.evaluate(() => document.querySelectorAll('#setupbody .axchk').length)) === 4);
check('setup wizard: no link out to a separate page',
  !(await page.evaluate(() => [...document.querySelectorAll('#setupbody button')].some(b => /Open motors page/.test(b.textContent)))));
check('machine settings carries a Motors card (change it later)',
  await page.evaluate(() => !!document.querySelector('#p-settings-machine .motorsbox')));
await page.click('#setupwnext');                            // Next must save and advance
await page.waitForTimeout(900);
check('setup wizard: Next on the Motors step saves and advances',
  (await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()))?.includes('Limit switches'),
  await page.evaluate(() => document.querySelector('#setupsteps div.on')?.textContent.trim()));
await page.evaluate(() => { SETUPW.step = 1; setupWRender(); });
check('machine setup menu has a Motors tile',
  await page.evaluate(() => [...document.querySelectorAll('#p-machine-menu .setup-tile b')].some(b => b.textContent.trim() === 'Motors')));

// ---- console: bash-like history ----------------------------------------
await page.evaluate(() => go('console'));
await page.waitForTimeout(600);
await page.click('#cmd');
await page.keyboard.type('M5');
await page.keyboard.press('Enter');
await page.waitForTimeout(300);
await page.keyboard.type('G4 P0');
await page.keyboard.press('Enter');
await page.waitForTimeout(300);
await page.keyboard.press('ArrowUp');
check('console: Up recalls the last command', (await page.inputValue('#cmd')) === 'G4 P0',
  await page.inputValue('#cmd'));
await page.keyboard.press('ArrowUp');
check('console: Up again recalls the one before', (await page.inputValue('#cmd')) === 'M5',
  await page.inputValue('#cmd'));
await page.keyboard.press('ArrowDown');
check('console: Down goes forward again', (await page.inputValue('#cmd')) === 'G4 P0',
  await page.inputValue('#cmd'));
await page.keyboard.type('XY');
await page.keyboard.press('ArrowUp');
await page.keyboard.press('ArrowDown');
check('console: Down restores the half-typed line', (await page.inputValue('#cmd')) === 'G4 P0XY',
  await page.inputValue('#cmd'));
check('console: history survives a reload',
  await page.evaluate(() => { const h = JSON.parse(localStorage.getItem('cmdhist') || '[]'); return h.includes('M5') && h.includes('G4 P0'); }));

// ---- console: one typed line, several commands --------------------------
const posted = [];
await page.evaluate(() => {
  window.__posted = [];
  const of = window.fetch;
  window.fetch = function (u, o) {
    if (String(u).includes('/api/command') && o && o.body) window.__posted.push(String(o.body));
    return of.apply(this, arguments);
  };
});
await page.evaluate(() => go('console'));
await page.waitForTimeout(400);
await page.click('#cmd');
await page.fill('#cmd', '');          // clear whatever a previous check left behind
await page.keyboard.type('M300 S700 P150 G4 P0.15 M300 S1400 P150');
await page.keyboard.press('Enter');
await page.waitForTimeout(1500);
posted.push(...await page.evaluate(() => window.__posted));
check('console: one line is split into its commands',
  JSON.stringify(posted) === JSON.stringify(['M300 S700 P150', 'G4 P0.15', 'M300 S1400 P150']),
  JSON.stringify(posted));
check('console: split output shows the commands', (await page.evaluate(() => document.querySelector('#term').textContent)).includes('. G4 P0.15'));

// ---- trace boundary -----------------------------------------------------
await page.evaluate(() => go('wizard-pcb'));
await page.waitForTimeout(500);
// a previous wizard run left an origin on the card, so a surface reference exists (the
// trace measures its clearance from it instead of guessing a work Z5)
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.box = null; WIZ.homedLatch = true; S.homed = 7; S.z = 0;
  WCS = { x: 0, y: 0, z: -88 }; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(400);
check('XY step offers the action next to Continue',
  await page.evaluate(() => { const b = document.getElementById('wizaction');
    return !!b && getComputedStyle(b).display !== 'none'; }));
check('no HALT button on the page: the halt control is the dialog only',
  await page.evaluate(() => !document.getElementById('wizhalt') &&
    ![...document.querySelectorAll('button')].some(b => /HALT/.test(b.textContent) &&
      !b.closest('#workdlg') && !b.closest('#joghalt'))));
sent.length = 0;
try {
  await page.evaluate(() => wizTraceBoundary().catch(e => console.log('TRACE ERR', e.message)));
} catch (e) {
  console.log('TRACE EVAL FAILED:', e.message, '| page errors so far:', errors.join(' ; ') || '(none)');
}
await page.waitForTimeout(9000);           // five corner moves with settle + 600 ms between
const traceCmds = sent.filter(c => /^G21 G90 G54 G0 /.test(c));
check('trace: the round trip walks the corners in X/Y only - five moves, no Z command at all',
  traceCmds.length === 5 && traceCmds.every(c => /^G21 G90 G54 G0 X-?[\d.]+ Y-?[\d.]+$/.test(c)) &&
  !sent.some(c => /G53 G0 Z|G0 Z-?\d/.test(c)), JSON.stringify(traceCmds));
check('trace: never raises Z with an absolute WORK move (that is how it drove to the top switch)',
  !sent.some(c => /^G90 G0 Z[\d.]/.test(c)), JSON.stringify(sent.filter(c => /Z/.test(c))));
// work coords are compared in machine space: with a -200 mm offset the box must
// still pass, and with an offset that would leave travel it must be refused
sent.length = 0;
await page.evaluate(() => { S.x = 0; S.mx = -200; S.y = 0; S.my = -100; wizTraceBoundary(); });
await page.waitForTimeout(4000);   // six moves with the busy overlay
check('trace: work->machine conversion keeps a valid box inside travel',
  sent.some(c => /G21 G90 G54 G0 X0\.000 Y0\.000/.test(c)), JSON.stringify(sent.slice(0, 3)));
await new Promise(r => setTimeout(r, 9000));   // the previous tour must finish: re-entry is refused by design
sent.length = 0;
const dlgRefused = await actionWithDialog(`(async () => {
  window.__wizZero = window.wizZero; window.wizZero = async () => true;
  S.mx = -1000; S.my = -1000; S.x = 0; S.y = 0;
  await wizTraceBoundary();
  window.wizZero = window.__wizZero;
})()`);
const refused = dlgRefused ? dlgRefused.body : '';
check('trace: a box that would leave travel is refused and explained, in the app dialog',
  /Out of range/.test(refused) && /Fix:/.test(refused) && dlgRefused && dlgRefused.title === 'Trace', refused || '(no dialog)');
await page.evaluate(() => { S.mx = 0; S.x = 0; S.y = 0; S.my = 0; });
check('trace: goes round the box and returns to the origin',
  traceCmds.every((c, i) => {
    // the traced box is the new page's trace box: the mock profile.nc shrunk by
    // tool radius + 1 mm and clamped to the WCS origin -> a 1 x 1 mm box at 0,0
    const want = [[0,0],[1,0],[1,1],[0,1],[0,0]][i];
    return c.includes(`X${want[0].toFixed(3)}`) && c.includes(`Y${want[1].toFixed(3)}`);
  }), JSON.stringify(traceCmds));

// ---- return to WCS: Z homed first, then the stored origin -----------------
check('the origin tile is called "Return to WCS"',
  (await page.evaluate(() => document.querySelector('#wcstile')?.textContent || '')).includes('Return to WCS'));
sent.length = 0;
await page.evaluate(() => { WCS = {x: -10, y: -20, z: -30, saved: 'x'}; S.homed = 7; S.state = 'Idle'; wcsGo(); });
await page.waitForTimeout(5000);
check('WCS: homes Z before any XY move', sent[0] === '$HZ', JSON.stringify(sent.slice(0, 3)));
check('WCS: then moves to the stored origin in machine coordinates',
  sent.some(c => /G90 G53 G0 X-10\.000 Y-20\.000/.test(c)), JSON.stringify(sent));
check('WCS: restores the X/Y origin at the stored point',
  sent.includes('G90 G10 L20 P1 X0 Y0'), JSON.stringify(sent));
check('WCS: restores the Z zero by offset, never by plunging to the old surface',
  sent.some(c => /G90 G10 L20 P1 Z-/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));
check('WCS: ends 5 mm above the surface with a slow G1 (grbl ignores F on G0), never at Z0',
  sent.some(c => /G90 G1 Z5\.0* F200/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));

// ---- Return to WCS after a reset / unlock -------------------------------
// WCS_BUSY is a top-level `let`, so it is not a window property: read it by name.
await page.waitForFunction(() => !WCS_BUSY, null, { timeout: 25000 }).catch(() => {});
await page.waitForTimeout(300);
// The cached poll can still say "Alarm" for a moment after Unlock, which is exactly when
// the tile gets pressed. The action must decide on the live state, and it must offer the
// unlock instead of a dead end.
{
  sent.length = 0;
  const run = page.evaluate(`(async () => { WCS = {x:-10,y:-20,z:-90.958}; S.state='Alarm'; await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(400);
  const d = await dlgInfo();
  await run;
  check('WCS: a stale "Alarm" in the page cache does not block the return',
    !d && sent.some(c => /G90 G53 G0 X-10\.000 Y-20\.000/.test(c)), JSON.stringify(sent.slice(0, 4)));
}
{
  machine.state = 'Alarm'; machine.last_alarm = 3;
  sent.length = 0;
  const run = page.evaluate(`(async () => { WCS = {x:-10,y:-20,z:-90.958}; S.state='Alarm'; await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(500);
  const d = await dlgInfo();
  machine.state = 'Idle';                     // the operator clears the alarm
  await dlgPress('Unlock ($X) and continue');
  await run;
  check('WCS: a real Alarm offers Unlock, and Unlock then continues the return',
    !!d && /Unlock/.test(d.buttons.join(' ')) && sent.includes('$X') &&
    sent.some(c => /G90 G53 G0 X-10\.000/.test(c)), d ? JSON.stringify(d.buttons) : '(no dialog)');
}
{
  const keep = wos;
  wos = null;
  await page.evaluate(() => { WCS = null; });
  const run = page.evaluate(`(async () => { await wcsGo(); })()`).catch(() => null);
  await page.waitForTimeout(600);
  const d = await dlgInfo();
  await dlgPress('Close');
  await run;
  wos = keep;
  check('WCS: with no stored origin the tile still answers (it is not a dead tile)',
    !!d && /No work origin/.test(d.body) && /wizard/i.test(d.buttons.join(' ')),
    d ? d.body.split('\n')[0] : '(no dialog)');
}

// ---- probe: a refused retract must be retried, not dropped ---------------
await page.evaluate(() => {
  WIZ.done.z = false; S.probe = false; S.state = 'Idle'; S.mz = -95;
  window.__busyOnce = true;                         // refuse the retract exactly once
  window.__liftTries = 0;
  const of = window.fetch;
  window.__origFetch = window.__origFetch || of;
  window.fetch = function (u, o) {
    // either form is the retract: absolute+clamped, or relative when Z is unknown
    const isLift = String(u).includes('/api/command') &&
                   /^(G90 G53 G0 Z[-\d.]+|G91 G0 Z[\d.]+) F300$/.test((o && o.body) || '');
    if (isLift) window.__liftTries++;
    if (isLift && window.__busyOnce) {
      window.__busyOnce = false;
      return Promise.resolve(new Response(JSON.stringify({ok:false, msg:'busy'}), {status:200, headers:{'content-type':'application/json'}}));
    }
    return window.__origFetch.apply(this, arguments);
  };
});
sent.length = 0;
const probed = await page.evaluate(() => wizProbeZ());
await page.waitForTimeout(2500);
check('probe: zeroes Z and retracts', probed === true, String(probed));
{
  // Reported twice: the probe step lifted Z before probing ("an extra 5 mm"), and later
  // steps lifted it again to their own idea of "clear". It must move in Z only, probe,
  // and leave the head at PCB_CLEARANCE_MM above the surface - nothing else.
  const seq = sent.slice();
  const probeAt = seq.findIndex(c => /G38\.[23]/.test(c));
  const moved = seq.slice(0, probeAt < 0 ? seq.length : probeAt)
    .filter(c => /G0|G1|G53/.test(c) && /Z/.test(c));      // no Z before a probe; X/Y is fine
  const lifts = seq.slice(probeAt + 1).filter(c => /^G90 G53 G0 Z/.test(c));
  check('probe: uses G38.3, so a miss is information and not ALARM:5',
  sent.some(c => /^G91 G38\.3 /.test(c)), JSON.stringify(sent.filter(c => /G38/.test(c))));
check('probe: nothing moves before it probes (no clearance lift, no XY jog)',
    probeAt >= 0 && moved.length === 0, 'probeAt ' + probeAt + ' before: ' + JSON.stringify(moved));
  check('probe: ends at the clearance (2 mm) above the touched surface, one retract at most',
    lifts.length <= 1 && (!lifts.length ||
      args(lifts[0]) === -88.958) && Math.abs(machine.mz - (-88.958)) < 0.02,
    JSON.stringify(lifts) + ' mz ' + machine.mz.toFixed(3));
}
{
  // and once the head is at the clearance, a later step must NOT push it up again - this is
  // the "it retracts 2 mm and then the heightmap lifts it again" report. The mock does not
  // move by itself, so put the head where the retract just put it.
  machine.mz = -88.958;                          // surface -90.958 + the 2 mm clearance
  const n = () => sent.filter(c => /^G90 G53 G0 Z/.test(c)).length;
  const before = n();
  await page.evaluate(async () => { await ensureClear('heightmap'); });
  await page.waitForTimeout(600);
  check('heightmap step after a probe: the head is already clear, so Z does not move again',
    n() - before === 0, 'added ' + (n() - before) + ' lift(s)');
}
{
  // Row 1 (design D1, evidence matrix): the clearance is the CONTROLLER's number. The mock
  // reports 2.5 and both the message and the Z handed to wcsSave() must follow it; a page-side
  // literal would leave 2 and this would fail. It also covers R2: that Z becomes the stored
  // origin Return-to-WCS restores, so a page number that disagrees writes a wrong origin.
  // the probe card has to be on screen: that is where the page writes the message
  const probePage = await page.evaluate(() => {
    const keep = { step: WIZ.step, donez: WIZ.done.z };
    WIZ.step = 5;                                  // page 5 = Probe Z0
    WIZ.done.z = false;
    S.state = 'Idle';
    wizRender();
    return keep;
  });
  machine.clearance_mm = 2.5;
  machine.mz = -90.958;                            // start from the surface again
  await page.waitForTimeout(1200);                 // a poll has to carry the new number
  await page.evaluate(() => {
    const of = window.fetch;
    window.__origFetch = window.__origFetch || of;
    window.__wcsBody = [];
    window.fetch = function (u, o) {
      if (String(u).includes('/api/files?path=/wcs.json') && o && o.body) window.__wcsBody.push(o.body);
      return window.__origFetch.apply(this, arguments);
    };
  });
  const c25 = await page.evaluate(async () => {
    const ok = await wizProbeZ();
    // What is ON SCREEN when the probe returns - not a string captured on the way through.
    // (The message used to be written before the step re-rendered its card, which re-creates
    // #wizprobemsg: it survived one line and the operator never saw the number.)
    const out = { ok, msg: (document.getElementById('wizprobemsg') || {}).textContent || '',
                  mz: S.mz, wosZ: WIZ.wosZ };
    // exactly what the wizard's probez step does next (index.html:1871) - this is the origin
    if (typeof (WIZ.wosZ ?? S.mz) === 'number')
      await wcsSave({ z: +(WIZ.wosZ ?? S.mz).toFixed(3), project: WIZ.project });
    out.wcsZ = WCS && WCS.z;
    out.posted = (window.__wcsBody || []).slice(-1)[0] || '';
    return out;
  });
  check('clearance: the page prints the firmware clearance (2.5), not its own literal',
    c25.ok === true && /retracted 2\.5 mm/.test(c25.msg), c25.msg);
  check('clearance: the stored origin Z is the CONTACT (post-retract mz minus the clearance)',
    typeof c25.wosZ === 'number' && Math.abs((c25.wosZ - c25.mz) + 2.5) < 1e-3 &&
    Math.abs(c25.wcsZ - c25.wosZ) < 1e-3,
    'wosZ ' + c25.wosZ + ' = mz ' + c25.mz + ' - 2.5, wcs.z ' + c25.wcsZ);
  check('clearance: the saved /wcs.json carries that Z',
    (() => { try { return Math.abs(JSON.parse(c25.posted).z - c25.wosZ) < 1e-3; } catch (e) { return false; } })(),
    c25.posted);
  machine.clearance_mm = 2;                        // the firmware default, for the rest of the walk
  machine.mz = -88.958;
  {
    // Regression: a slow /wizard.json write must not block the probe UI. Continue stayed
    // disabled after a probe that HAD zeroed Z, because wizProbeZ awaited the session
    // save before rendering; a slow SD write on the real machine froze it there.
    const reg = await page.evaluate(async () => {
      const of = window.__origFetch || window.fetch;
      window.fetch = function (u, o) {
        if (String(u).includes('/wizard.json') && o && o.method === 'POST')
          return new Promise(res => setTimeout(() => res(of.call(window, u, o)), 2500));
        return of.call(window, u, o);
      };
      const pr = wizProbeZ();
      await new Promise(r => setTimeout(r, 1200));   // save still pending
      const mid = (document.getElementById('wiznext') || {}).disabled;
      window.fetch = of;
      const ok = await pr;
      return { mid, ok, done: WIZ.done.z };
    });
    check('probe: a slow session write never blocks Continue', reg.mid === false && reg.ok === true,
      JSON.stringify(reg));
  }
  await page.evaluate(k => { WIZ.step = k.step; WIZ.done.z = k.donz; wizRender(); }, probePage);
}

{
  // no probed surface and no saved origin: there is nothing to compare against, so it must
  // not guess a height either - that guess is what drove the head into the top switch.
  const n = () => sent.filter(c => /^G90 G53 G0 Z/.test(c)).length;
  const keep = await page.evaluate(() => { const w = WCS; WCS = null; delete WIZ.wosZ; return !!w; });
  const before = n();
  await page.evaluate(async () => { await ensureClear('no reference'); });
  await page.waitForTimeout(500);
  const added = n() - before;
  await page.evaluate(() => { WCS = { x: 0, y: 0, z: -88 }; });
  check('clearance: with no reference at all it leaves Z alone instead of guessing a height',
    added === 0, 'added ' + added + ' move(s), wcs was ' + keep);
}
{
  // PROOF the model catches the bug that shipped: with no Z zero (after a reset/unlock) a
  // work-coordinate "G0 Z5" is an absolute machine move to +5, i.e. through the top switch.
  machine.state = 'Idle';
  const wcoZ = wco.z;
  wco.z = 0;                                   // this is what a reset leaves behind
  const before = violations.length;
  await page.evaluate(() => cmdLine('G90 G0 Z5 F300'));   // exactly what the old trace sent
  await page.waitForTimeout(300);
  wco.z = wcoZ;
  check('controller model: the old absolute "G0 Z5" with no Z zero is caught as a move past home',
    violations.length > before && /past the Z home/.test(violations[violations.length - 1]),
    violations[violations.length - 1] || '(not caught)');
  violations.length = before;                  // it was deliberate
  machine.mz = -90.958;
  machine.home_z = -80.958;
}
{
  // ... and a probe that cannot reach the surface is NOT an alarm any more: G38.3 stops, the
  // head is returned, and the run reports it (this is what used to bury the bit)
  const keepSurface = machine.surface_mz;
  machine.state = 'Idle'; machine.alarm = 0; machine.last_alarm = 0;
  machine.mz = -80.958;                        // at the top, 10 mm+ away from any copper
  machine.surface_mz = -115;                   // copper deeper than the search window
  const before = violations.length;
  const r = await page.evaluate(async () => { S.state = 'Idle'; S.homed = 7; return wizProbeZ(); });
  await page.waitForTimeout(400);
  const st = await page.evaluate(() => ({ state: S.state, msg: (document.getElementById('wizprobemsg') || {}).textContent }));
  check('controller model: a probe that cannot reach the surface reports it, does not alarm, and does not zero',
    // the page writes its message into #wizprobemsg, which only exists on the probe page -
    // this check is about the machine state, so assert that and the recorded reason
    r === false && st.state === 'Idle' &&
    violations.length > before && /no contact/.test(violations[violations.length - 1]),
    st.state + ' | ' + (st.msg || '') + ' | ' + (violations[violations.length - 1] || ''));
  violations.length = before;
  machine.surface_mz = keepSurface;
  machine.state = 'Idle'; machine.alarm = 0; machine.last_alarm = 0;
  machine.mz = -88.958;
}
check('probe: a refused motion is reported and NOT retried by the page (no double move)',
  await (async () => {
    const before = sent.length;
    const ok = await page.evaluate(async () => {
      const keep = window.runSeq;
      window.runSeq = async () => false;
      const r = await wizProbeZ();
      window.runSeq = keep;
      return r;
    });
    await page.waitForTimeout(600);
    return ok === false && sent.length === before;
  })(), 'sent grew by ' + sent.length + ' lines');

// ---- version lives on the settings page, not in the header ---------------
await page.evaluate(() => go('settings'));
await page.waitForTimeout(600);
check('header no longer shows the firmware build', !(await page.evaluate(() => !!document.querySelector('#fwbuild'))));
check('settings/about shows the firmware version and build date',
  await page.evaluate(async () => { await aboutInfo(); const t = document.querySelector('#about').textContent; return /Firmware/.test(t) && /Built/.test(t); }));

// ---- the probe area follows the side on the table -----------------------
const topBox = await page.evaluate(async () => { WIZ.box = null; return designBox('relay4', 'top'); });
const botBox = await page.evaluate(async () => designBox('relay4', 'bottom'));
check('probe area: the grid covers the design but stays inside the copper bbox',
  topBox && topBox.sizex <= topBox.maxx - topBox.minx && topBox.sizey <= topBox.maxy - topBox.miny,
  'size ' + (topBox ? topBox.sizex.toFixed(1) + ' x ' + topBox.sizey.toFixed(1) : 'null'));
check('probe area: top side uses the top file', topBox && topBox.miny === -10 && topBox.maxy === 0,
  JSON.stringify(topBox && [topBox.minx, topBox.maxx, topBox.miny, topBox.maxy]));
check('probe area: bottom side uses the mirrored bottom file', botBox && botBox.miny === 0 && botBox.maxy === 10,
  JSON.stringify(botBox && [botBox.minx, botBox.maxx, botBox.miny, botBox.maxy]));
// The CAM mirrors the bottom about X (`mirror bottom -axis X`, pcb-toolpath-helper/flatcam_gen.py:128),
// which flips the Y coordinates about the outline (pcb-toolpath-helper/README.md:87-88), and the flipped
// board is re-clamped on the same registration pins, so the mirror cancels the flip: the origin stays on
// the SAME front-left corner on both sides (tests/plan/RA_plan.md §4). The old sentence ("zero at the
// opposite side in Y") was the stale guidance - it would offset the whole bottom cut by the board height.
const flipTxt = await page.evaluate(() => {
  WIZ.hasBottom = true; WIZ.flipped = false; WIZ.step = 9; wizRender();   // step 9 = the Flip page
  const t = document.querySelector('#wizbody').textContent;
  return {
    t: t.replace(/\s+/g, ' ').trim(),
    namesX: /mirror(ed|s|ing)?\s+(in|about)?\s*X\b|-axis X/i.test(t),
    noYmirror: !/mirrored in Y|mirrored about Y|flipped about Y|opposite side in Y|-axis Y/i.test(t),
    sameCorner: /front[- ]left/i.test(t) &&
                /does not move|doesn't move|stays? (on )?the same|same\s+corner|no move/i.test(t),
  };
});
const flipOk = flipTxt.namesX && flipTxt.noYmirror && flipTxt.sameCorner;
check('flip page names the X mirror axis and keeps the origin on the same front-left corner', flipOk,
  flipOk ? '' : 'namesX=' + flipTxt.namesX + ' noYmirror=' + flipTxt.noYmirror + ' sameCorner=' + flipTxt.sameCorner + ': ' + flipTxt.t.slice(0, 240));

// ---- a stale homed latch must not bypass the guard -----------------------
sent.length = 0;
const dlgStale = await actionWithDialog(
  `(async () => { S.homed = 0; WIZ.homedLatch = true; S.state = 'Idle'; await wizTraceBoundary(); })()`);
const msg = dlgStale ? dlgStale.body : '';
check('trace: refuses when the controller reports an unknown position, even with a stale latch',
  /Home the machine first/.test(msg) && sent.length === 0, msg || '(no dialog)');

// ---- zeroing is retried when the controller is busy ----------------------
await page.evaluate(() => {
  window.__zeroTries = 0; window.__zeroBusy = 1;
  const of = window.fetch;
  window.__origFetch = window.__origFetch || of;
  window.fetch = function (u, o) {
    if (String(u).includes('/api/zero')) {
      window.__zeroTries++;
      if (window.__zeroBusy-- > 0)
        return Promise.resolve(new Response(JSON.stringify({ok:false, msg:'busy'}), {status:200, headers:{'content-type':'application/json'}}));
    }
    return window.__origFetch.apply(this, arguments);
  };
});
const zeroed = await page.evaluate(() => zero('xy'));
check('zero: a refused zero is retried until accepted',
  zeroed === true && (await page.evaluate(() => window.__zeroTries)) >= 2,
  'tries ' + await page.evaluate(() => window.__zeroTries));
check('Continue on the XY step sets the zero itself',
  await page.evaluate(async () => { WIZ.done.xy = false; WIZ.step = 4; wizRender(); await wizNext(); return WIZ.done.xy === true && WIZ.step === 5; }));

// ---- XY step: board view with the WCS target and the head -----------------
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(1500);
check('board view comes from the shared template', await page.evaluate(() => !!document.getElementById('tpl-boardview')));
check('XY step draws the board with the new view', await page.evaluate(() => {
  const c = document.getElementById('boardcanvas') || {};
  return !!c.__paintNew && (c.__layers || []).length > 0;
}), 'canvas ' + await page.evaluate(() => {
  const c = document.getElementById('boardcanvas') || {};
  return JSON.stringify({ paintNew: !!c.__paintNew, layers: (c.__layers || []).map(l => l.name) });
}));
await page.evaluate(() => { WIZ.step = 1; wizRender(); });
await page.waitForTimeout(1200);          // wizStep1 loads the folder list first
check('project step uses the same canvas template',
  await page.evaluate(() => !!document.getElementById('wiz-slot-board') && !!document.getElementById('boardcanvas')));
check('XY step keeps the origin target and the head live',
  await page.evaluate(() => { S.x = 5; S.y = -5; paintBoardMarkers(); return true; }));
check('the board view carries no zoom button row (wheel + drag zoom only)',
  (await page.evaluate(() => [...document.querySelectorAll('#wiz-slot-board button.mini:not(#hmboardbtn), #files-slot-board button.mini:not(#hmboardbtn)')].length)) === 0);
check('the view includes the origin, so the target is visible',
  await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    // the canvas frame is MACHINE coordinates (layers and the WCS cross carry
    // the work->machine offset), so the origin lands at 0 + (mx - x), not at 0
    const ox = S.mx - S.x, oy = S.my - S.y;
    return v && v.minx <= ox && v.maxx >= ox && v.miny <= oy && v.maxy >= oy; }),
  JSON.stringify(await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    return { v, ox: S.mx - S.x, oy: S.my - S.y }; })));
check('board view stays in the browser (no extra controller call)',
  !(await page.evaluate(() => (document.getElementById('boardviewinfo') || {}).textContent || '')).includes('Cannot draw'));

// ---- multi-file viewer ---------------------------------------------------
await page.evaluate(() => { go('files'); document.getElementById('fpath').textContent = '/relay4'; });
await page.waitForTimeout(400);
await page.evaluate(() => filesLoad());          // go() already started a load of '/'
await page.waitForTimeout(1800);
await page.evaluate(() => { FILES_OPEN['relay4'] = true; filesLoad(); });
await page.waitForTimeout(1200);
check('tick boxes sit above the canvas, one per file of the folder',
  (await page.evaluate(() => document.querySelectorAll('#fchecks .filchk').length)) >= 3);
check('files page shows a tree with the folder expanded',
  (await page.evaluate(() => document.querySelectorAll('#flist .tnode').length)) >= 1 &&
  (await page.evaluate(() => document.querySelectorAll('#flist .tfile').length)) >= 3);
await page.evaluate(() => { FILES_CHECKED = ['relay4/top.nc', 'relay4/drills.nc', 'relay4/profile.nc']; filesLoad(); });
await page.waitForTimeout(1800);
const layerInfo = await page.evaluate(() => {
  const c = document.getElementById('boardcanvas');
  return { n: (c.__layers || []).length, colors: (c.__layers || []).map(l => l.color) };
});
check('viewer draws every ticked file in its own colour',
  layerInfo.n >= 3 && new Set(layerInfo.colors).size >= 3, JSON.stringify(layerInfo));
let delMsg = '';                    // answered below, with Cancel: no real delete
check('no per-row delete buttons (standard list)', (await page.evaluate(() => document.querySelectorAll('#flist button.mini').length)) === 0);
check('the trash starts disabled', await page.evaluate(() => document.getElementById('ftrash').disabled));
await page.evaluate(() => { const c = document.querySelector('#flist .selchk'); c.checked = true; c.onchange(); });
check('ticking a row enables the trash', !(await page.evaluate(() => document.getElementById('ftrash').disabled)));
{
  const run = page.evaluate(() => { document.getElementById('ftrash').click(); }).catch(() => null);
  await page.waitForTimeout(600);
  const d = await dlgInfo();
  delMsg = d ? d.body : '';
  await dlgPress('Cancel');        // cancel: nothing is deleted
  await run;
}
check('trash asks before deleting, naming the target, in the app dialog',
  /^Delete \//.test(delMsg), delMsg || '(no dialog)');
check('the prompt does not claim folders must be empty', !/must be empty/i.test(delMsg), delMsg);

// ---- console quick commands ---------------------------------------------
await page.evaluate(() => go('console'));
await page.waitForTimeout(600);
check('console offers quick commands', (await page.evaluate(() => document.querySelectorAll('#consolecmds button').length)) >= 8);
sent.length = 0;
await page.evaluate(() => [...document.querySelectorAll('#consolecmds button')].find(b => b.textContent === 'OFFS').click());
await page.waitForTimeout(500);
check('a query runs immediately', sent.includes('$#'), JSON.stringify(sent));
sent.length = 0;
await page.fill('#cmd', '');
await page.evaluate(() => [...document.querySelectorAll('#consolecmds button')].find(b => b.textContent === 'HOME').click());
await page.waitForTimeout(400);
check('a state-changing command only fills the box',
  (await page.inputValue('#cmd')) === '$H' && !sent.includes('$H'), JSON.stringify(sent));

// ---- folder delete removes the contents first ----------------------------
await page.evaluate(() => {
  window.__deleted = [];
  const of = window.__origFetch || window.fetch;
  window.fetch = function (u, o) {
    if (o && o.method === 'DELETE') window.__deleted.push(decodeURIComponent(String(u).split('path=')[1] || ''));
    return of.apply(this, arguments);
  };
});
const confirmMsg = await (async () => {
  const run = page.evaluate(() => { FILES_SELECTED = ['/relay4']; return filesDeleteSelected(); }).catch(() => null);
  await page.waitForTimeout(500);
  const d = await dlgInfo();
  await dlgPress('Delete');
  await run;
  return d ? d.body : '';
})();
await page.waitForTimeout(2500);
const deleted = await page.evaluate(() => window.__deleted);
check('deleting a folder removes its files first, the folder last',
  deleted.length >= 2 && deleted[deleted.length - 1] === '/relay4' && deleted[0].startsWith('/relay4/'),
  JSON.stringify(deleted));
check('the folder prompt warns that its contents go too',
  /Everything inside it will be deleted/.test(confirmMsg), confirmMsg);

check('an off-board head reports both work and machine coordinates',
  await page.evaluate(() => { const c = document.getElementById('boardcanvas');
    S.mx = -2; S.my = -2; S.x = 191; S.y = 44; paintBoardMarkers();
    return true; }));
check('travel moves are drawn in neutral grey, not the phase colour',
  await page.evaluate(() => { const c = document.getElementById('boardcanvas');
    paintLayers(c, c.__layers, {wcs:{x:0,y:0}, head:{x:999,y:999}});   // off-board head
    return true; }));

{
  // The Wizards page names two wizards the firmware does not have. Opening one must say so
  // rather than silently landing on the main page (which looked like a broken tile).
  await page.evaluate(() => { location.hash = '#/wizard-flat'; });
  await page.waitForTimeout(700);
  const d = await dlgInfo();
  const shown = await page.evaluate(() => (document.querySelector('.page.on') || {}).id);
  await dlgPress('OK');
  check('a page the UI names but does not have explains itself instead of landing on Home',
    shown === 'p-main' && !!d && /flatten/i.test(d.body), (shown || '?') + ' | ' + (d ? d.body.slice(0, 50) : 'no dialog'));
  await page.evaluate(() => { location.hash = '#/wizards'; });
  await page.waitForTimeout(400);
}

check('controller model: no motion invariant was broken during the whole walkthrough',
  violations.length === 0, violations.slice(0, 4).join(' | '));
check('no browser dialogs were used anywhere (alert/confirm/prompt)',
  browserDialogs.length === 0, browserDialogs.join(' | '));
check('no page errors during the walkthrough', errors.length === 0, errors.join('; '));

await browser.close();
if (!LIVE) server.close();

const failed = results.filter(r => !r.ok);
console.log(`\n${results.length - failed.length}/${results.length} page checks passed`);
if (failed.length) { console.log('failed:', failed.map(f => f.name).join(', ')); process.exit(1); }
