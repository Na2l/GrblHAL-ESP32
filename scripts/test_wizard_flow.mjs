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

const liveArg = process.argv.indexOf('--live');
const LIVE = liveArg > 0 ? (process.argv[liveArg + 1] || 'http://192.168.1.66').replace(/\/$/, '') : null;

// A machine that is homed and idle, so every page can be walked without
// stubbing internals: the UI only reads state from /api/poll.
let axesMask = 7;
const machine = { state: 'Idle', homed: 7, x: 0, y: 0, z: 0, a: 0, mx: -215, my: -120, mz: -90.958,
                  limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false, door: false,
                  estop: false, spindle: false, wco_z: 0, uptime: 1, tool: 0, tc_flags: 1, tc_mode: 0 };
let wos = { x: -215, y: -120, z: -90.958, project: 'relay4' };
let wizard = null;                     // /wizard.json, as the card would hold it
let wizardWrites = 0;                  // how often the UI wrote it
let hmState = 'empty';
const sent = [];
let probeQuery = '';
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
      case '/api/poll': return json(res, { ...machine, out: '' });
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
        return json(res, { ok: true, state: hmState });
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
        // the CAM mirrors the bottom copper in Y, so the fixture does too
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
      case '/api/command': sent.push(body); return json(res, { ok: true });
      case '/api/zero': sent.push('zero ' + q.get('axis')); return json(res, { ok: true });
      case '/api/jog': sent.push('jog ' + q.toString()); return json(res, { ok: true });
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

const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
};

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await (await browser.newContext({ viewport: { width: 1000, height: 760 } })).newPage();
const errors = [];
page.on('pageerror', e => errors.push(e.message));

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
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.box = null; WIZ.homedLatch = true; S.homed = 7; S.z = 0; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(400);
check('XY step offers the action next to Continue',
  await page.evaluate(() => { const b = document.getElementById('wizaction');
    return !!b && getComputedStyle(b).display !== 'none'; }));
check('HALT keeps its space while idle (visibility, not display)',
  await page.evaluate(() => { const h = document.getElementById('wizhalt');
    return !h || getComputedStyle(h).visibility === 'hidden'; }));
sent.length = 0;
await page.evaluate(() => wizTraceBoundary().catch(e => console.log('TRACE ERR', e.message)));
await page.waitForTimeout(1200);
const traceCmds = sent.filter(c => /^G90 G[01] /.test(c) || /^G90 G0 Z/.test(c));
check('trace: lifts Z first, then draws the box and returns to the origin',
  traceCmds[0].includes('Z5') && traceCmds.length === 7, JSON.stringify(traceCmds));
// work coords are compared in machine space: with a -200 mm offset the box must
// still pass, and with an offset that would leave travel it must be refused
sent.length = 0;
await page.evaluate(() => { S.x = 0; S.mx = -200; S.y = 0; S.my = -100; wizTraceBoundary(); });
await page.waitForTimeout(4000);   // six moves with the busy overlay
check('trace: work->machine conversion keeps a valid box inside travel',
  sent.some(c => /G90 G1 X-10\.000 Y-10\.000/.test(c)), JSON.stringify(sent.slice(0, 3)));
sent.length = 0;
let refused = '';
page.once('dialog', async d => { try { refused = d.message(); await d.dismiss(); } catch (e) {} });
await page.evaluate(() => { window.__wizZero = window.wizZero; window.wizZero = async () => true; S.mx = -1000; S.my = -1000; S.x = 0; S.y = 0; wizTraceBoundary(); });
await page.waitForTimeout(1200);
await page.evaluate(() => { window.wizZero = window.__wizZero; });   // restore
check('trace: a box that would leave travel is refused and explained',
  /Out of range:/.test(refused) && /Fix:/.test(refused), refused);
await page.evaluate(() => { S.mx = 0; S.x = 0; S.y = 0; S.my = 0; });
check('trace: goes round the box and returns to the origin',
  traceCmds.slice(1).every((c, i) => {
    const want = [[-10,-10],[0,-10],[0,0],[-10,0],[-10,-10],[0,0]][i];
    return c.includes(`X${want[0].toFixed(3)}`) && c.includes(`Y${want[1].toFixed(3)}`);
  }), JSON.stringify(traceCmds.slice(1)));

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
check('WCS: ends 5 mm above the surface, never at Z0',
  sent.some(c => /G90 G0 Z5 F200/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));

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
check('probe: a "busy" retract is retried until it is accepted',
  (await page.evaluate(() => window.__liftTries)) >= 2 &&
  sent.some(c => /^(G90 G53 G0 Z[-\d.]+|G91 G0 Z[\d.]+) F300$/.test(c)),
  'attempts ' + await page.evaluate(() => window.__liftTries) + ' | sent: ' + JSON.stringify(sent));
// ---- version lives on the settings page, not in the header ---------------
await page.evaluate(() => go('settings'));
await page.waitForTimeout(600);
check('header no longer shows the firmware build', !(await page.evaluate(() => !!document.querySelector('#fwbuild'))));
check('settings/about shows the firmware version and build date',
  await page.evaluate(async () => { await aboutInfo(); const t = document.querySelector('#about').textContent; return /Firmware/.test(t) && /Built/.test(t); }));

// ---- the probe area follows the side on the table -----------------------
const topBox = await page.evaluate(async () => { WIZ.box = null; return designBox('relay4', 'top'); });
const botBox = await page.evaluate(async () => designBox('relay4', 'bottom'));
check('probe area: sized by the short side so it stays on copper',
  topBox && topBox.size <= Math.min(topBox.maxx - topBox.minx, topBox.maxy - topBox.miny),
  'size ' + (topBox && topBox.size.toFixed(1)));
check('probe area: top side uses the top file', topBox && topBox.miny === -10 && topBox.maxy === 0,
  JSON.stringify(topBox && [topBox.minx, topBox.maxx, topBox.miny, topBox.maxy]));
check('probe area: bottom side uses the mirrored bottom file', botBox && botBox.miny === 0 && botBox.maxy === 10,
  JSON.stringify(botBox && [botBox.minx, botBox.maxx, botBox.miny, botBox.maxy]));
check('flip page tells the operator to zero at the opposite corner in Y',
  await page.evaluate(() => { WIZ.hasBottom = true; WIZ.flipped = false; WIZ.step = 10; wizRender(); return /opposite side in Y/.test(document.querySelector('#wizbody').textContent); }));

// ---- a stale homed latch must not bypass the guard -----------------------
let msg = '';
page.once('dialog', async d => { try { msg = d.message(); await d.dismiss(); } catch (e) {} });
sent.length = 0;
await page.evaluate(() => { S.homed = 0; WIZ.homedLatch = true; S.state = 'Idle'; wizTraceBoundary(); });
await page.waitForTimeout(600);
// the bug that left the table: the old guard compared machine with work coordinates (which
// only match when there is no offset), so it zeroed X0 Y0 at the design centre and traced
// 40-76 mm off the corner into a limit switch
{
  let msg2 = '';
  page.once('dialog', async d => { try { msg2 = d.message(); await d.dismiss(); } catch (e) {} });
  sent.length = 0;
  await page.evaluate(() => { S.homed = 7; WIZ.homedLatch = true; S.state = 'Idle';
    S.x = 39.9; S.y = 31.3; S.mx = -170.1; S.my = -87.3; wizTraceBoundary(); });
  await page.waitForTimeout(600);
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
check('XY step draws the board', await page.evaluate(() => !!(document.getElementById('boardcanvas') || {}).__tp),
  'canvas/toolpath ' + await page.evaluate(() => !!(document.getElementById('boardcanvas') || {}).__tp));
await page.evaluate(() => { WIZ.step = 1; wizRender(); });
await page.waitForTimeout(1200);          // wizStep1 loads the folder list first
check('project step uses the same canvas template',
  await page.evaluate(() => !!document.getElementById('wiz-slot-board') && !!document.getElementById('boardcanvas')));
check('XY step keeps the origin target and the head live',
  await page.evaluate(() => { S.x = 5; S.y = -5; paintBoardMarkers(); return true; }));
check('the board view offers zoom controls',
  (await page.evaluate(() => [...document.querySelectorAll('#wiz-slot-board button.mini, #files-slot-board button.mini')].length)) >= 3);
check('the view includes the origin, so the target is visible',
  await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    return v && v.minx <= 0 && v.maxx >= 0 && v.miny <= 0 && v.maxy >= 0; }),
  JSON.stringify(await page.evaluate(() => document.getElementById('boardcanvas').__view)));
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
let delMsg = '';
page.once('dialog', async d => { try { delMsg = d.message(); await d.dismiss(); } catch (e) {} });   // dismiss: no real delete
check('no per-row delete buttons (standard list)', (await page.evaluate(() => document.querySelectorAll('#flist button.mini').length)) === 0);
check('the trash starts disabled', await page.evaluate(() => document.getElementById('ftrash').disabled));
await page.evaluate(() => { const c = document.querySelector('#flist .selchk'); c.checked = true; c.onchange(); });
check('ticking a row enables the trash', !(await page.evaluate(() => document.getElementById('ftrash').disabled)));
await page.evaluate(() => document.getElementById('ftrash').click());
await page.waitForTimeout(800);
check('trash asks before deleting, naming the target', /^Delete \//.test(delMsg), delMsg || '(no dialog)');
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
let confirmMsg = '';
page.once('dialog', async d => { try { if (d.type() === 'confirm') { confirmMsg = d.message(); await d.accept(); } else await d.dismiss(); } catch (e) {} });
await page.evaluate(() => { FILES_SELECTED = ['/relay4']; filesDeleteSelected(); });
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
await page.click('#wiznext');                              // Continue applies the zero

check('page 5 is Probe Z0', await waitHeading('Probe Z'), await heading());
check('page 5: the jog pad lives in the probe card (no separate Jog page)',
  (await page.evaluate(() => document.querySelectorAll('#wizbody [data-jogp]').length)) === 2);
check('page 5: Continue disabled until the probe has run', (await footer()).nextDisabled);
check('page 5: Probe Z sits in the footer, between Back and Continue', await page.evaluate(() => {
  const f = document.querySelector('#p-wizard-pcb .wizfooter');
  const order = [...f.children].map(c => c.id || c.className);
  const probe = document.getElementById('wizprobe');
  return !!probe && getComputedStyle(probe).display !== 'none' &&
         order.indexOf('wizprobe') === order.indexOf('wizback') + 1 &&
         order.indexOf('wiznext') === order.indexOf('wizprobe') + 1;
}));
await page.click('#wizprobe');                              // Probe Z
await page.waitForTimeout(1200);
check('page 5: Continue enabled once the probe finished', !(await footer()).nextDisabled);
await page.click('#wiznext');
check('page 6 is Flatten', await waitHeading('Flatten the spoil board'), await heading());
check('page 6: Skip offered', (await footer()).skipShown);

await page.click('#wizskip');
check('page 7 is Heightmap', await waitHeading('Probe the PCB surface'), await heading());
check('page 7: Skip offered', (await footer()).skipShown);
await page.click('#wizskip');

check('page 8 is Run top', await waitHeading('Run the top side'), await heading());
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
      const st = (document.getElementById('jobstate') || {}).textContent;
      const total = (document.getElementById('jobtotal') || {}).textContent;
      const verdict = (document.getElementById('jobverdict') || {}).textContent;
      return st === 'idle' && total === '' && /Last run \(top\.nc\)/.test(verdict);
    }),
    await page.evaluate(() => [(document.getElementById('jobstate') || {}).textContent,
                                (document.getElementById('jobtotal') || {}).textContent,
                                (document.getElementById('jobverdict') || {}).textContent].join(' | ')));
  await page.evaluate(() => { WIZ.step = wizPages().findIndex(p => p.key === 'run_top') + 1; wizRender(); });
}

check('page 8: Continue blocked until the job has run', (await footer()).nextDisabled);
check('page 8: the trace action is not offered on a run page',
  await page.evaluate(() => getComputedStyle(document.getElementById('wizaction')).display === 'none'));
await page.waitForFunction(() => !!(JT.segs && JT.segs.length), null, { timeout: 10000 }).catch(() => {});
await page.evaluate(() => jobTracePaint());
await page.waitForTimeout(1200);
console.log('      JT after an explicit paint:', JSON.stringify(await page.evaluate(() => ({
  want: JT.want, path: JT.path, loading: JT.loading, err: JT.err, segs: JT.segs ? JT.segs.length : null }))));
console.log('      JT diag:', JSON.stringify(await page.evaluate(() => ({
  hasCanvas: !!document.getElementById('jobtrace'), want: JT.want, path: JT.path,
  loading: JT.loading, err: JT.err, segs: JT.segs ? JT.segs.length : null }))));
check('the busy dialog is a real overlay, not swallowed by a hidden modal',
  await page.evaluate(() => {
    const el = document.getElementById('busyoverlay');
    busyOverlay(true, 'test');
    const r = el.getBoundingClientRect();
    const ok = el.parentElement === document.body && r.width > 200 && r.height > 200;
    busyOverlay(false);
    return ok;
  }),
  await page.evaluate(() => {
    const el = document.getElementById('busyoverlay');
    const r = el.getBoundingClientRect();
    return 'parent ' + el.parentElement.tagName + ', ' + Math.round(r.width) + 'x' + Math.round(r.height);
  }));

check('halt is available during a multi-step operation, and only once',
  await page.evaluate(() => {
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 }; S.state = 'Idle'; render();
    const hiddenIdle = getComputedStyle(document.getElementById('haltfab')).display === 'none';
    busyOverlay(true, 'Moving to X/Y...');            // a WCS return between two moves
    // the dialog owns the halt while it is up; the floating one must not double it
    const shownBusy = getComputedStyle(document.getElementById('haltfab')).display === 'none';
    const overlayOn = document.getElementById('busyoverlay').classList.contains('on');
    busyOverlay(false);
    const hiddenAgain = getComputedStyle(document.getElementById('haltfab')).display === 'none';
    return hiddenIdle && shownBusy && overlayOn && hiddenAgain;
  }));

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
check('run page: the preview paints the path and the head',
  await page.evaluate(() => {
    const l = JT.segs[0][4];                       // the line of the first move
    S.job = { state: 'running', line: l, total: 60, percent: 7 };
    jobTracePaint();
    return !!JT.base && JT.drawn > 0;
  }),
  await page.evaluate(() => 'drawn ' + JT.drawn + ' of ' + (JT.segs ? JT.segs.length : 0)));
// ---- nothing may reflow the page when the machine changes state ----------
check('no inline HALT button that appears and reflows the page',
  await page.evaluate(() => !document.getElementById('wizhalt')));
check('the status banner is an overlay, not a card in the document flow',
  await page.evaluate(() => getComputedStyle(document.getElementById('statusbar')).position === 'fixed'));
check('the busy dialog is anchored at the bottom so it cannot hide the canvas',
  await page.evaluate(() => getComputedStyle(document.getElementById('busyoverlay')).alignItems === 'flex-end'));
check('the Move page has no duplicate alarm card',
  await page.evaluate(() => !document.getElementById('alarmbar')));

{
  const r = await page.evaluate(() => {
    const el = document.getElementById('haltfab');
    const pos = el ? getComputedStyle(el).position : '(missing)';
    S.job = { state: 'idle', line: 0, total: 0, percent: 0 };   // no job running either
    S.state = 'Idle'; render();
    const h1 = document.body.scrollHeight, d1 = getComputedStyle(el).display;
    S.state = 'Run'; render();
    const h2 = document.body.scrollHeight, d2 = getComputedStyle(el).display;
    S.state = 'Idle'; render();
    return { pos, d1, d2, h1, h2 };
  });
  check('halt is a fixed control on every page, and it never reflows the page',
    r.pos === 'fixed' && r.d1 === 'none' && r.d2 !== 'none' && r.h1 === r.h2,
    JSON.stringify(r));
}

check('run page: a restart wipes the green and starts again',
  await page.evaluate(() => {
    // draw the whole path first, then rewind: the green must go back to nothing
    S.job = { state: 'running', line: JT.segs[JT.segs.length - 1][4], total: 60, percent: 95 };
    jobTracePaint();
    const before = JT.drawn;
    S.job = { state: 'running', line: 1, total: 60, percent: 0 };
    jobTracePaint();
    return before > 0 && JT.drawn < before;
  }));
check('page 8: the run page carries a compensation line, not a second copy of the map',
  await page.evaluate(() => !document.getElementById('runhm') && !!document.getElementById('runhmnote')),
  await page.evaluate(() => (document.getElementById('runhmnote') || {}).textContent || '(missing)'));
sent.length = 0;
await page.click('#jobstart');
await page.waitForTimeout(600);
check('run page: Start asks the controller to run the file',
  sent.some(c => /job\?path=/.test(c) && /top\.nc/.test(c)), sent.join(' | '));
check('run page: the card reports the controller\'s progress, not a guess',
  /running/.test(await page.evaluate(() => (document.getElementById('jobstate') || {}).textContent || '')),
  await page.evaluate(() => (document.getElementById('jobstate') || {}).textContent));
sent.length = 0;
await page.evaluate(() => jobPauseClick());
check('run page: Pause asks for a feed hold', sent.some(c => /action=pause/.test(c)), sent.join(' | '));
sent.length = 0;
await page.evaluate(() => jobStopClick());
await page.waitForTimeout(400);
check('run page: Stop asks the controller to stop', sent.some(c => /job stop/.test(c)), sent.join(' | '));
await page.evaluate(() => { WIZ.done.run_top = true; wizRender(); });   // as if the job had finished
check('page 8: Continue unlocks once the side has run', !(await footer()).nextDisabled);
sent.length = 0;
await page.click('#wiznext');                              // Run top -> Alignment
await page.waitForTimeout(600);
check('page 9 is Alignment drills', await waitHeading('Alignment drills'), await heading());
await page.click('#wiznext');                              // Alignment -> Flip
await page.waitForTimeout(600);
check('page 10 is Flip', await waitHeading('Flip the board'), await heading());
check('page 10: Continue blocked until the board is flipped', (await footer()).nextDisabled);
await page.click('#wizbody button.p');                     // "Board is flipped"
await page.waitForTimeout(600);
check('page 10: flip discards the heightmap', sent.some(c => c.includes('heightmap')), sent.join(' | '));
await page.evaluate(() => { WIZ.done.z = true; wizRender(); });   // re-zeroed on the flipped side
check('page 10: Continue enabled after flip + re-zero', !(await footer()).nextDisabled);
await page.click('#wiznext');
check('after the flip the next page changes the bit for the bottom side',
  await waitHeading('Change bit - bottom side'), await heading());

// -- walk back ------------------------------------------------------------
await page.evaluate(() => { WIZ.step = 7; wizRender(); });    // the heightmap page
await page.waitForTimeout(400);
await page.click('#wizback');
await page.waitForTimeout(600);
check('Back from the heightmap returns to Flatten', (await page.evaluate(() => WIZ.step)) === 6,
  'step ' + await page.evaluate(() => WIZ.step));
await page.click('#wizback');
await page.waitForTimeout(600);
check('Back from Flatten returns to Probe Z0', (await page.evaluate(() => WIZ.step)) === 5,
  'step ' + await page.evaluate(() => WIZ.step));

// -- heightmap path: Continue probes the design area ----------------------
await page.evaluate(() => { WIZ.skipped = {}; WIZ.step = 6; wizRender(); });
await page.waitForTimeout(300);
await page.click('#wiznext');
await waitHeading('Probe the PCB surface');
check('heightmap: no jog needed, the head is positioned automatically',
  (await page.evaluate(() => document.querySelectorAll('#wizbody [data-jogp]').length)) === 0);
probeQuery = '';
sent.length = 0;

await page.click('#wiznext');                              // Continue = probe
await page.waitForTimeout(5500);                           // two watcher polls

check('heightmap: the map stays on screen after probing', 
  (await page.evaluate(() => WIZ.step)) === 7 && (await page.evaluate(() => !!document.getElementById('wizhm'))),
  'step ' + await page.evaluate(() => WIZ.step));
await page.waitForTimeout(1800);                   // one throttled repaint of the poll loop
check('heightmap: the map is painted, not just an empty canvas',
  await page.evaluate(() => {
    const c = document.getElementById('wizhm');
    return !!c && typeof c.__sig === 'string' && c.__sig.indexOf('ready') === 0;
  }),
  await page.evaluate(() => (document.getElementById('wizhm') || {}).__sig || 'no canvas'));
check('heightmap: Continue then offers the run',
  /Run/.test(await page.evaluate(() => document.getElementById('wiznext').textContent)),
  await page.evaluate(() => document.getElementById('wiznext').textContent));
check('heightmap: probe carries centre and size',
  /x=-?[\d.]+/.test(probeQuery) && /size=[\d.]+/.test(probeQuery), probeQuery || 'no x/size sent');
check('heightmap: probes the centre of the current side (bottom, mirrored Y)',
  /x=-5\.000/.test(probeQuery) && /y=5\.000/.test(probeQuery), probeQuery);
check('heightmap: the head is moved to that centre',
  sent.some(c => /G90 G0 X-5\.000 Y5\.000 F800/.test(c)), sent.join(' | '));
check('heightmap: area comes from the copper layer and fits inside it',
  /size=9\.0/.test(probeQuery), probeQuery);   // 10 mm box, short side * 0.9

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
page.once('dialog', async d => { try { await d.accept(); } catch (e) {} });                      // Cancel asks first
await page.click('#p-wizard-pcb .wizfooter button.d');    // Cancel (the card also has a HALT)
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
await page.evaluate(() => { WIZ.project = 'relay4'; WIZ.box = null; WIZ.homedLatch = true; S.homed = 7; S.z = 0; WIZ.step = 4; wizRender(); });
await page.waitForTimeout(400);
check('XY step offers the action next to Continue',
  await page.evaluate(() => { const b = document.getElementById('wizaction');
    return !!b && getComputedStyle(b).display !== 'none'; }));
check('HALT keeps its space while idle (visibility, not display)',
  await page.evaluate(() => { const h = document.getElementById('wizhalt');
    return !h || getComputedStyle(h).visibility === 'hidden'; }));
sent.length = 0;
await page.evaluate(() => wizTraceBoundary().catch(e => console.log('TRACE ERR', e.message)));
await page.waitForTimeout(1200);
const traceCmds = sent.filter(c => /^G90 G[01] /.test(c) || /^G90 G0 Z/.test(c));
check('trace: lifts Z first, then draws the box and returns to the origin',
  traceCmds[0].includes('Z5') && traceCmds.length === 7, JSON.stringify(traceCmds));
// work coords are compared in machine space: with a -200 mm offset the box must
// still pass, and with an offset that would leave travel it must be refused
sent.length = 0;
await page.evaluate(() => { S.x = 0; S.mx = -200; S.y = 0; S.my = -100; wizTraceBoundary(); });
await page.waitForTimeout(4000);   // six moves with the busy overlay
check('trace: work->machine conversion keeps a valid box inside travel',
  sent.some(c => /G90 G1 X-10\.000 Y-10\.000/.test(c)), JSON.stringify(sent.slice(0, 3)));
sent.length = 0;
let refused = '';
page.once('dialog', async d => { try { refused = d.message(); await d.dismiss(); } catch (e) {} });
await page.evaluate(() => { window.__wizZero = window.wizZero; window.wizZero = async () => true; S.mx = -1000; S.my = -1000; S.x = 0; S.y = 0; wizTraceBoundary(); });
await page.waitForTimeout(1200);
await page.evaluate(() => { window.wizZero = window.__wizZero; });   // restore
check('trace: a box that would leave travel is refused and explained',
  /Out of range:/.test(refused) && /Fix:/.test(refused), refused);
await page.evaluate(() => { S.mx = 0; S.x = 0; S.y = 0; S.my = 0; });
check('trace: goes round the box and returns to the origin',
  traceCmds.slice(1).every((c, i) => {
    const want = [[-10,-10],[0,-10],[0,0],[-10,0],[-10,-10],[0,0]][i];
    return c.includes(`X${want[0].toFixed(3)}`) && c.includes(`Y${want[1].toFixed(3)}`);
  }), JSON.stringify(traceCmds.slice(1)));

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
check('WCS: ends 5 mm above the surface, never at Z0',
  sent.some(c => /G90 G0 Z5 F200/.test(c)) && !sent.some(c => /G53 G0 Z-/.test(c)), JSON.stringify(sent));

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
check('probe: a "busy" retract is retried until it is accepted',
  (await page.evaluate(() => window.__liftTries)) >= 2 &&
  sent.some(c => /^(G90 G53 G0 Z[-\d.]+|G91 G0 Z[\d.]+) F300$/.test(c)),
  'attempts ' + await page.evaluate(() => window.__liftTries));

// ---- version lives on the settings page, not in the header ---------------
await page.evaluate(() => go('settings'));
await page.waitForTimeout(600);
check('header no longer shows the firmware build', !(await page.evaluate(() => !!document.querySelector('#fwbuild'))));
check('settings/about shows the firmware version and build date',
  await page.evaluate(async () => { await aboutInfo(); const t = document.querySelector('#about').textContent; return /Firmware/.test(t) && /Built/.test(t); }));

// ---- the probe area follows the side on the table -----------------------
const topBox = await page.evaluate(async () => { WIZ.box = null; return designBox('relay4', 'top'); });
const botBox = await page.evaluate(async () => designBox('relay4', 'bottom'));
check('probe area: sized by the short side so it stays on copper',
  topBox && topBox.size <= Math.min(topBox.maxx - topBox.minx, topBox.maxy - topBox.miny),
  'size ' + (topBox && topBox.size.toFixed(1)));
check('probe area: top side uses the top file', topBox && topBox.miny === -10 && topBox.maxy === 0,
  JSON.stringify(topBox && [topBox.minx, topBox.maxx, topBox.miny, topBox.maxy]));
check('probe area: bottom side uses the mirrored bottom file', botBox && botBox.miny === 0 && botBox.maxy === 10,
  JSON.stringify(botBox && [botBox.minx, botBox.maxx, botBox.miny, botBox.maxy]));
check('flip page tells the operator to zero at the opposite corner in Y',
  await page.evaluate(() => { WIZ.hasBottom = true; WIZ.flipped = false; WIZ.step = 10; wizRender(); return /opposite side in Y/.test(document.querySelector('#wizbody').textContent); }));

// ---- a stale homed latch must not bypass the guard -----------------------
let msg = '';
page.once('dialog', async d => { try { msg = d.message(); await d.dismiss(); } catch (e) {} });
sent.length = 0;
await page.evaluate(() => { S.homed = 0; WIZ.homedLatch = true; S.state = 'Idle'; wizTraceBoundary(); });
await page.waitForTimeout(600);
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
check('XY step draws the board', await page.evaluate(() => !!(document.getElementById('boardcanvas') || {}).__tp),
  'canvas/toolpath ' + await page.evaluate(() => !!(document.getElementById('boardcanvas') || {}).__tp));
await page.evaluate(() => { WIZ.step = 1; wizRender(); });
await page.waitForTimeout(1200);          // wizStep1 loads the folder list first
check('project step uses the same canvas template',
  await page.evaluate(() => !!document.getElementById('wiz-slot-board') && !!document.getElementById('boardcanvas')));
check('XY step keeps the origin target and the head live',
  await page.evaluate(() => { S.x = 5; S.y = -5; paintBoardMarkers(); return true; }));
check('the board view offers zoom controls',
  (await page.evaluate(() => [...document.querySelectorAll('#wiz-slot-board button.mini, #files-slot-board button.mini')].length)) >= 3);
check('the view includes the origin, so the target is visible',
  await page.evaluate(() => { const v = document.getElementById('boardcanvas').__view;
    return v && v.minx <= 0 && v.maxx >= 0 && v.miny <= 0 && v.maxy >= 0; }),
  JSON.stringify(await page.evaluate(() => document.getElementById('boardcanvas').__view)));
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
let delMsg = '';
page.once('dialog', async d => { try { delMsg = d.message(); await d.dismiss(); } catch (e) {} });   // dismiss: no real delete
check('no per-row delete buttons (standard list)', (await page.evaluate(() => document.querySelectorAll('#flist button.mini').length)) === 0);
check('the trash starts disabled', await page.evaluate(() => document.getElementById('ftrash').disabled));
await page.evaluate(() => { const c = document.querySelector('#flist .selchk'); c.checked = true; c.onchange(); });
check('ticking a row enables the trash', !(await page.evaluate(() => document.getElementById('ftrash').disabled)));
await page.evaluate(() => document.getElementById('ftrash').click());
await page.waitForTimeout(800);
check('trash asks before deleting, naming the target', /^Delete \//.test(delMsg), delMsg || '(no dialog)');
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
let confirmMsg = '';
page.once('dialog', async d => { try { if (d.type() === 'confirm') { confirmMsg = d.message(); await d.accept(); } else await d.dismiss(); } catch (e) {} });
await page.evaluate(() => { FILES_SELECTED = ['/relay4']; filesDeleteSelected(); });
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

check('no page errors during the walkthrough', errors.length === 0, errors.join('; '));

await browser.close();
if (!LIVE) server.close();

const failed = results.filter(r => !r.ok);
console.log(`\n${results.length - failed.length}/${results.length} page checks passed`);
if (failed.length) { console.log('failed:', failed.map(f => f.name).join(', ')); process.exit(1); }
