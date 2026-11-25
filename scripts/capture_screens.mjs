#!/usr/bin/env node
/*
  capture_screens.mjs - re-capture the UI screenshots in docs/screens/.

  Navigation is done by URL hash (#/<page>) instead of clicking: the UI is a
  hash-routed SPA, and this makes the capture deterministic and guarantees no
  motion command is ever sent (no jog/home/zero/probe button is touched).

  Usage:
    PLAYWRIGHT_MODULE=<...>/playwright/index.mjs \
    PLAYWRIGHT_BROWSERS_PATH=<...> node scripts/capture_screens.mjs [base-url]

  Optional: ONLY=main,move to capture a subset.
*/

import fs from 'node:fs';
import path from 'node:path';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const BASE = (process.argv[2] || process.env.CNC_URL || 'http://192.168.1.66').replace(/\/$/, '');
const OUT = process.env.OUT_DIR || path.join(process.cwd(), 'docs', 'screens');
const ONLY = (process.env.ONLY || '').split(',').filter(Boolean);

// name, page hash, viewport, description (used by the gallery generator)
const SHOTS = [
  { name: 'main', section: 'Main page', hash: '', w: 1280, h: 900, full: false,
    desc: 'Main page: live DRO, state pill and build stamp, tiles for Move, Wizards, Files, Console, Settings, plus the Job strip.' },
  { name: 'main-mobile', section: 'Main page', hash: '', w: 390, h: 844, full: true,
    desc: 'Main page on a phone (390 px): same tiles, bottom tab bar.' },
  { name: 'move', section: 'Move', hash: '#/move', w: 1280, h: 900, full: false,
    desc: 'Move page: work-position actions, XY jog pad, Z column and feed fields.' },
  { name: 'move-mobile', section: 'Move', hash: '#/move', w: 390, h: 844, full: true,
    desc: 'Move page on a phone.' },
  { name: 'wizards', section: 'Wizards', hash: '#/wizards', w: 1280, h: 900, full: false,
    desc: 'Wizard landing page: first-time setup, calibration, PCB, flatten.' },
  { name: 'wizard-pcb', section: 'Wizards', hash: '#/wizard-pcb', w: 1280, h: 900, full: false,
    desc: 'PCB wizard: project folder, setup, heightmap and run sequence.' },
  { name: 'heightmap', section: 'Heightmap', hash: '#/heightmap', w: 1280, h: 900, full: true,
    desc: 'Heightmap page: probe grid, compensation and probe status.' },
  { name: 'files', section: 'Files', hash: '#/files', w: 1280, h: 900, full: false,
    desc: 'Files page with the SD card mounted: project folders, upload, delete.' },
  { name: 'job', section: 'Job', hash: '#/job', w: 1280, h: 900, full: false,
    desc: 'Job page (SD streaming still a placeholder).' },
  { name: 'console', section: 'Console', hash: '#/console', w: 1280, h: 900, full: false,
    desc: 'Console: controller output plus a command entry field.' },
  { name: 'settings', section: 'Settings & machine', hash: '#/settings', w: 1280, h: 900, full: false,
    desc: 'Settings hub: machine, setup, calibration, view, firmware, backup.' },
  { name: 'settings-machine', section: 'Settings & machine', hash: '#/settings-machine', w: 1280, h: 900, full: true,
    desc: 'Machine parameters: steps/mm, rates, acceleration, travel and the limit/probe/steps test cards.' },
  { name: 'machine-menu', section: 'Settings & machine', hash: '#/machine-menu', w: 1280, h: 900, full: false,
    desc: 'Machine menu: parameters, limit switches, probe, steps/backlash, homing.' },
  { name: 'machine-setup', section: 'First-time setup', hash: '#/machine-setup', w: 1280, h: 900, full: true,
    desc: 'First-time setup wizard: limit switch step with the wiring diagram and the limits card.' },
  { name: 'calibration', section: 'Calibration', hash: '#/calibration', w: 1280, h: 900, full: true,
    desc: 'Calibration wizard: home, steps/mm, rates, limits, travel.' },
  { name: 'settings-view', section: 'Settings & machine', hash: '#/settings-view', w: 1280, h: 900, full: true,
    desc: 'All settings view with the $$ dump.' },
  { name: 'firmware', section: 'Settings & machine', hash: '#/firmware', w: 1280, h: 900, full: true,
    desc: 'Firmware & About: A/B slots, build, OTA upload and rollback.' },
];

fs.mkdirSync(OUT, { recursive: true });

const browser = await chromium.launch({
  channel: 'chromium', headless: true,
  args: ['--no-sandbox', '--disable-gpu',
         `--unsafely-treat-insecure-origin-as-secure=${BASE}`],
});

// Record which firmware produced the screenshots.
let BUILD = '?';
try {
  const r = await fetch(BASE + '/api/info');
  const j = await r.json();
  BUILD = `${j.version} (${j.commit}, built ${j.built})`;
} catch (e) { /* keep '?' */ }

const wanted = ONLY.length ? SHOTS.filter(s => ONLY.includes(s.name)) : SHOTS;
const written = [];

for (const s of wanted) {
  const ctx = await browser.newContext({
    viewport: { width: s.w, height: s.h },
    deviceScaleFactor: 1,
    isMobile: s.w < 600,
    hasTouch: s.w < 600,
  });
  const page = await ctx.newPage();
  const errors = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.goto(BASE + '/' + s.hash, { waitUntil: 'networkidle', timeout: 25000 }).catch(() => {});
  // Let the 10 Hz status poll paint real values and the layout settle.
  await page.waitForTimeout(1200);
  if (s.full) {
    // A fullPage shot renders position:fixed elements once, at the first
    // viewport, which drops the tab bar into the middle of the page. Pin the
    // chrome (header + tab bar) to the document flow for the capture only.
    await page.addStyleTag({ content: '.nav{position:static!important} header{position:static!important}' });
    await page.waitForTimeout(150);
  }
  const file = path.join(OUT, `${s.name}.png`);
  await page.screenshot({ path: file, fullPage: s.full });
  const size = fs.statSync(file).size;
  written.push({ name: s.name, file, desc: s.desc, w: s.w, h: s.h, size, errors });
  console.log(`${s.name.padEnd(18)} ${String(size).padStart(7)} B  ${s.w}x${s.h}${s.full ? ' full' : ''}${errors.length ? '  ERRORS: ' + errors[0] : ''}`);
  await ctx.close();
}

await browser.close();
// Manifest covers every screenshot that exists on disk, so a partial re-run
// (ONLY=...) never truncates it.
const meta = { captured: new Date().toISOString().slice(0, 10), base: BASE, build: BUILD };
const manifest = SHOTS.filter(sh => fs.existsSync(path.join(OUT, sh.name + '.png')))
  .map(sh => {
    const f = path.join(OUT, sh.name + '.png');
    return { name: sh.name, section: sh.section, file: path.relative(process.cwd(), f),
             desc: sh.desc, w: sh.w, h: sh.h, full: !!sh.full, size: fs.statSync(f).size };
  });
fs.writeFileSync(path.join(OUT, 'screens.json'),
  JSON.stringify({ meta, screens: manifest }, null, 2) + '\n');
console.log(`\nwrote ${written.length} screenshots + screens.json to ${OUT}`);
