#!/usr/bin/env node
/*
  test_heightmap_live.mjs - the heightmap page must fill the matrix while the probe
  is still walking the grid.

  Offline: main/index.html is served from node with /api/* mocked, and the mocked
  /api/heightmap behaves like the controller during a probe - state "probing", one
  more point every 150 ms, unprobed cells sent as null. Nothing is clicked to force
  a repaint between the checks, so this fails if the page only paints a finished map
  or only on Refresh.

  --live <url>  runs the same paint checks against a real controller. It does NOT
                start a probe (that would drive the machine): it watches whatever map
                the controller reports, so run it while a probe is in progress.

  PLAYWRIGHT_MODULE=... node scripts/test_heightmap_live.mjs [--live http://<ip>]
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

// --- the controller, as the UI sees it -------------------------------------
const machine = { state: 'Idle', homed: 7, x: 0, y: 0, z: 0, a: 0, mx: -215, my: -120, mz: -90.958,
                  limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false, door: false,
                  estop: false, spindle: false, wco_z: -2.5, uptime: 1, tool: 0, tc_flags: 1, tc_mode: 0 };

const GRID = 3, TOTAL = GRID * GRID, STEP_MS = 400;
let hm = { ok: true, state: 'empty' };
let probeStarted = 0;

// A 3x3 grid that fills in the order the controller probes it (ix major), with the
// points that have not been measured yet sent as null - exactly what the firmware
// sends while probing.
function heightmapNow () {
  if (!probeStarted) return hm;
  const done = Math.min(TOTAL, Math.floor((Date.now() - probeStarted) / STEP_MS));
  const z = [];
  for (let k = 0; k < TOTAL; k++) z.push(k < done ? 0.01 * k - 0.05 : null);
  return { ok: true, state: done >= TOTAL ? 'ready' : 'probing', n: GRID, count: done,
           x0: -10, y0: -10, dx: 10, dy: 10, wco_z: machine.wco_z, z };
}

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
      case '/api/heightmap':
        if (req.method === 'POST') {
          const a = q.get('action') || '';
          if (a === 'probe') { probeStarted = Date.now(); return json(res, { ok: true }); }
          if (a === 'clear') { probeStarted = 0; hm = { ok: true, state: 'empty' }; return json(res, { ok: true }); }
          return json(res, { ok: true });
        }
        return json(res, heightmapNow());
      default: return json(res, { ok: true });
    }
  });
});

let BASE;
if (LIVE) {
  BASE = LIVE;
  console.log(`LIVE mode: ${BASE} (watching, starting nothing)\n`);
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
const page = await (await browser.newContext({ viewport: { width: 1100, height: 900 } })).newPage();
const errors = [];
page.on('pageerror', e => errors.push(e.message));

const cells = () => page.evaluate(() => {
  const d = [...document.querySelectorAll('#hmmatrix div')];
  return { total: d.length, numeric: d.filter(c => c.textContent.trim() !== '·').length,
           pending: d.filter(c => c.textContent.trim() === '·').length };
});
const status = () => page.evaluate(() => (document.getElementById('hmstate') || {}).textContent || '');
const until = async (fn, ms, step = 100) => {
  const t0 = Date.now();
  for (;;) { if (await fn()) return true; if (Date.now() - t0 > ms) return false; await page.waitForTimeout(step); }
};

await page.goto(`${BASE}/#/heightmap`, { waitUntil: 'domcontentloaded' });
await page.waitForTimeout(800);

// -- 1. nothing probed yet: the matrix is empty ------------------------------
check('empty map: no cells, state reported', (await cells()).total === 0 && /empty/.test(await status()),
  await status());

if (!LIVE) {
  // -- 2. Probe: the matrix fills in while the probe is still running ---------
  await page.click('#hmprobe');
  check('probing: cells appear before the map is complete',
    await until(async () => { const c = await cells(); return c.numeric > 0 && c.pending > 0; }, 4000),
    JSON.stringify(await cells()));

  check('probing: pending cells are drawn, not guessed',
    (await cells()).pending > 0 && /probing/.test(await status()), await status());

  const a = await cells();
  const grew = await until(async () => (await cells()).numeric > a.numeric, 3000);
  const b = await cells();
  check('probing: the matrix keeps growing without a Refresh', grew,
    `${a.numeric} -> ${b.numeric} of ${b.total}`);

  check('probing: the counter matches the painted cells',
    await page.evaluate(() => {
      const m = (document.getElementById('hmstate') || {}).textContent.match(/(\d+)\/9/);
      const n = [...document.querySelectorAll('#hmmatrix div')].filter(c => c.textContent.trim() !== '·').length;
      return !!m && parseInt(m[1], 10) === n;
    }), await status());
}

// -- 3. when the probe finishes the page settles on its own ------------------
check('complete: every cell is filled', await until(async () => {
  const c = await cells(); return c.total === TOTAL && c.pending === 0;
}, LIVE ? 60000 : 8000), JSON.stringify(await cells()));
check('complete: state says ready', /ready/.test(await status()), await status());

if (!LIVE) {
  check('complete: the Probe button is usable again',
    await page.evaluate(() => !document.getElementById('hmprobe').disabled));

  // -- 4. opening the page mid-probe follows the probe ----------------------
  await page.click('button:has-text("Clear")');
  await page.waitForTimeout(600);
  check('clear: the map is gone', (await cells()).total === 0 && /empty/.test(await status()), await status());

  await page.click('#hmprobe');
  await page.waitForTimeout(500);                       // a couple of points in
  await page.reload({ waitUntil: 'domcontentloaded' }); // the page is opened while probing
  check('opened mid-probe: the matrix follows the probe',
    await until(async () => { const c = await cells(); return c.numeric > 0; }, 3000),
    JSON.stringify(await cells()));
  check('opened mid-probe: it reaches ready without another click',
    await until(async () => /ready/.test(await status()), 5000), await status());
}

check('no page errors', errors.length === 0, errors.join(' | '));

await browser.close();
if (!LIVE) server.close();

const fails = results.filter(r => !r.ok).length;
console.log(fails ? `\n${fails} FAILURE(S)` : `\nOK - the matrix follows the probe (${results.length} checks)`);
process.exit(fails ? 1 : 0);
