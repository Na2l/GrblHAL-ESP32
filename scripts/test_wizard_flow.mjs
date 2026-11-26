#!/usr/bin/env node
/*
  test_wizard_flow.mjs - drive the PCB wizard flow in a browser, with the
  controller replaced by a local mock.

  Nothing here touches the machine: the page is served from main/index.html and
  every /api/* call is answered by an in-process mock that records what the UI
  would have sent. That makes the flow test fast, repeatable and safe - the
  wizard can be checked without a homed machine, a probe or a board at all.

    PLAYWRIGHT_MODULE=... node scripts/test_wizard_flow.mjs

  Exit code 0 = all flow checks passed.
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));

// ---- state the mock exposes ---------------------------------------------
const machine = { state: 'Idle', homed: 7, x: 0, y: 0, z: 0, a: 0, mx: -215, my: -120, mz: -90.958,
                  limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false, door: false,
                  estop: false, spindle: false, wco_z: 0, uptime: 1 };
const sent = [];                 // every command the UI issues
let wos = null;                  // replaces the card's /wos.json
const folders = { '/': ['TEST1', 'test', 'logs', 'relay4', 'proj1'],
                  '/relay4': ['top.nc', 'drills.nc', 'profile.nc', 'project.json'] };
const gcode = ['G21', 'G90', 'G94', 'G0 X0 Y0', 'G1 X10 Y0 F200', 'G1 X10 Y10', 'G1 X0 Y10', 'G1 X0 Y0'];

const json = (res, obj, code = 200) => {
  res.writeHead(code, { 'content-type': 'application/json' });
  res.end(JSON.stringify(obj));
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
    const p = url.pathname;

    if (p === '/api/poll') return json(res, { ...machine, out: '' });
    if (p === '/api/info') return json(res, { version: 'mock', commit: 'mock', branch: '3018-pro',
      built: 'mock', board: 'mock', slot: 'ota_0', ota_state: 2, free_heap: 1, uptime: 1 });
    if (p === '/api/settings') return json(res, { ok: true, axes: [
      { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 1 },
      { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 1 },
      { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 1 } ],
      limits: { invert: 15, hard: 1, soft: 0, homing: 1 } });
    if (p === '/api/setup') { if (req.method === 'POST') return json(res, { ok: true }); return json(res, { ok: true, done: true }); }
    if (p === '/api/heightmap') {
      if (req.method === 'POST') { sent.push('heightmap ' + (q.get('action') || '')); return json(res, { ok: true }); }
      return json(res, { ok: true, state: 'empty' });
    }
    if (p === '/api/files') {
      const dir = q.get('path') || '/';
      if (req.method === 'POST') {
        if (q.get('dir') === '1') return json(res, { ok: true });
        if (dir === '/wos.json') { wos = JSON.parse(body || '{}'); return json(res, { ok: true }); }
        return json(res, { ok: true });
      }
      return json(res, { ok: true, path: dir,
        files: (folders[dir] || []).map(n => ({ n, s: 1, d: !n.includes('.') })) });
    }
    if (p === '/api/file') {
      const f = q.get('path');
      if (f === '/wos.json') return wos ? json(res, wos) : json(res, { ok: false }, 404);
      if (f && f.endsWith('.nc')) { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end(gcode.join('\n')); }
      return json(res, { ok: false }, 404);
    }
    if (p === '/api/command') { sent.push(body); return json(res, { ok: true }); }
    if (p === '/api/zero') { sent.push('zero?axis=' + q.get('axis')); return json(res, { ok: true }); }
    if (p === '/api/realtime') { sent.push('realtime ' + q.get('c')); return json(res, { ok: true }); }
    if (p === '/api/jog') { sent.push('jog ' + q.toString()); return json(res, { ok: true }); }
    if (p === '/api/output') { res.writeHead(200, { 'content-type': 'text/plain' }); return res.end(''); }
    return json(res, { ok: true });
  });
});

await new Promise(r => server.listen(0, '127.0.0.1', r));
const BASE = `http://127.0.0.1:${server.address().port}`;

// ---- checks -------------------------------------------------------------
const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
};

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await (await browser.newContext({ viewport: { width: 1000, height: 700 } })).newPage();
const errors = [];
page.on('pageerror', e => errors.push(e.message));

await page.goto(`${BASE}/#/wizard-pcb`, { waitUntil: 'domcontentloaded' });
await page.waitForTimeout(1200);

check('8 steps', (await page.evaluate(() => PCB_STEPS.length)) === 8,
  await page.evaluate(() => PCB_STEPS.join(' · ')));

await page.evaluate(() => wizTreePick('relay4'));
await page.waitForTimeout(1200);
check('folder expands to files', (await page.evaluate(() => document.querySelectorAll('#wiztree .tfile').length)) >= 3);
check('preview draws the toolpath', (await page.evaluate(() => document.querySelector('#wizpreviewinfo').textContent)).includes('mm'));
check('Continue enabled after picking a folder', !(await page.evaluate(() => document.querySelector('#wiznext').disabled)));

await page.evaluate(() => { WIZ.step = 2; wizRender(); });
await page.evaluate(() => { S.homed = 0; render(); });
check('Home: Continue blocked while unhomed', await page.evaluate(() => document.querySelector('#wiznext').disabled));
await page.evaluate(() => { WIZ.sawHoming = true; S.state = 'Homing'; render(); S.state = 'Idle'; render(); });
check('Home: unlocks after a homing cycle', !(await page.evaluate(() => document.querySelector('#wiznext').disabled)));

sent.length = 0;
await page.evaluate(async () => { WIZ.step = 3; WIZ.done.xy = false; wizRender(); await wizNext(); });
await page.waitForTimeout(400);
check('Zero XY: Continue applies the zero', sent.some(s => s.includes('zero?axis=xy')), sent.join(' | '));
check('Zero XY: advances to step 4', (await page.evaluate(() => WIZ.step)) === 4);
check('Zero XY: origin saved with X/Y', !!(wos && wos.x === -215 && wos.y === -120), JSON.stringify(wos));

check('Jog Z: only the Z column', (await page.evaluate(() => document.querySelectorAll('#wizbody [data-jogp]').length)) === 2);
check('Jog Z: HALT present', await page.evaluate(() => [...document.querySelectorAll('#wizbody button')].some(b => /HALT/.test(b.textContent))));

sent.length = 0;
await page.evaluate(async () => { WIZ.step = 5; WIZ.done.z = false; S.mz = -90.958; wizRender(); await wizNext(); });
await page.waitForTimeout(600);
const seq = sent.join(' | ');
check('Probe: relative move (G91 G38.2)', /G91 G38\.2 Z-\d/.test(seq), seq);
check('Probe: zeroes Z at contact', seq.includes('G10 L20 P1 Z0'));
check('Probe: lifts 5 mm and restores G90', /G91 G0 Z5 F300/.test(seq) && seq.includes('G90'));
check('Probe: advances to step 6', (await page.evaluate(() => WIZ.step)) === 6);
check('Probe: saves the surface Z (pre-lift)', wos && wos.z === -90.958, JSON.stringify(wos));

await page.evaluate(() => { WIZ.step = 6; wizRender(); });
check('Flatten: Skip offered', await page.evaluate(() => getComputedStyle(document.querySelector('#wizskip')).display !== 'none'));
await page.evaluate(() => wizSkip());
check('Flatten: skip goes forward to Heightmap', (await page.evaluate(() => WIZ.step)) === 7);
await page.evaluate(() => wizSkip());
check('Heightmap: skip goes forward to Run', (await page.evaluate(() => WIZ.step)) === 8);
await page.evaluate(() => wizRender());
check('Run: Start job disabled (streaming is P2)', await page.evaluate(() => document.querySelector('#wiznext').disabled));

await page.evaluate(() => { WOS = null; wosPaint(); });
check('WOS tile: dimmed without an origin', await page.evaluate(() => document.querySelector('#wostile').classList.contains('off')));
await page.evaluate(async () => { await wosLoad(); wosPaint(); });
check('WOS tile: enabled with an origin', !(await page.evaluate(() => document.querySelector('#wostile').classList.contains('off'))),
  await page.evaluate(() => document.querySelector('#wosinfo').textContent));

check('no page errors', errors.length === 0, errors.join('; '));

await browser.close();
server.close();

const failed = results.filter(r => !r.ok);
console.log(`\n${results.length - failed.length}/${results.length} checks passed`);
if (failed.length) { console.log('failed:', failed.map(f => f.name).join(', ')); process.exit(1); }
