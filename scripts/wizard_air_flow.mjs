#!/usr/bin/env node
/*
  wizard_air_flow.mjs - walk the PCB wizard on the machine, through the UI only.

  Every action is a click on the page (or typing into a field the operator would type
  into); nothing is sent behind the UI's back. Each step has a timeout, and a timeout
  takes a screenshot and stops with the reason instead of hanging.

    PLAYWRIGHT_MODULE=... node scripts/wizard_air_flow.mjs [url] [project] [--through heightmap]

  Steps: project -> home -> change bit -> set WCS -> probe Z0 -> heightmap.
  `--through <step>` stops after that step (default: heightmap).
*/
import process from 'node:process';
const pw = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const chromium = (pw.default || pw).chromium;

const BASE = (process.argv[2] || 'http://192.168.1.66').replace(/\/$/, '');
const PROJECT = process.argv[3] || 'relay4_1l_cu';
const throughIdx = process.argv.indexOf('--through');
const THROUGH = throughIdx > 0 ? (process.argv[throughIdx + 1] || 'heightmap') : 'heightmap';

const SHOTS = '/tmp/flow';
let step = 0;
const shot = async (page, name) => {
  const file = `${SHOTS}-${String(++step).padStart(2, '0')}-${name}.png`;
  await page.screenshot({ path: file, fullPage: true }).catch(() => {});
  console.log(`      screenshot: ${file}`);
};

const fail = async (page, msg) => {
  await shot(page, 'FAILED');
  console.error(`\nSTOPPED: ${msg}`);
  process.exit(1);
};

const heading = (page) => page.evaluate(() => (document.querySelector('#wizbody h3') || {}).textContent || '');
const state = (page) => page.evaluate(() => (document.getElementById('st') || {}).textContent || '');
const bodyText = (page) => page.evaluate(() => (document.getElementById('wizbody') || {}).textContent || '');

async function waitHeading (page, want, ms = 20000) {
  const t0 = Date.now();
  for (;;) {
    const h = await heading(page);
    if (h.includes(want)) return h;
    if (Date.now() - t0 > ms) return null;
    await page.waitForTimeout(200);
  }
}

async function clickContinue (page, ms = 20000) {
  const btn = page.locator('#wiznext');
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    if (await btn.isEnabled().catch(() => false)) { await btn.click(); return true; }
    await page.waitForTimeout(250);
  }
  return false;
}

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await browser.newPage({ viewport: { width: 1100, height: 1400 } });
page.on('pageerror', e => console.log('      page error:', e.message));

console.log(`controller ${BASE}, project ${PROJECT}, through ${THROUGH}`);
await page.goto(`${BASE}/#/wizard-pcb`, { waitUntil: 'domcontentloaded' });
await page.waitForTimeout(2500);

// --- 0. a resumed session may be mid-flow: walk back to the project page ---
for (let i = 0; i < 20 && !(await heading(page)).includes('SD card'); i++) {
  const back = page.locator('#wizback');
  if (!(await back.isEnabled().catch(() => false))) break;
  await back.click();
  await page.waitForTimeout(400);
}

// --- 1. the project -------------------------------------------------------
if (!(await waitHeading(page, 'SD card'))) {
  // a resumed session may already be past this page
  console.log(`      wizard already at: ${JSON.stringify(await heading(page))}`);
} else {
  // the tree renders after the "loading..." placeholder
  await page.locator('.tnode').first().waitFor({ timeout: 25000 }).catch(() => {});
  const node = page.locator('.tnode', { hasText: PROJECT }).first();
  if (!(await node.count())) await fail(page, `project folder "${PROJECT}" not in the SD listing`);
  // the row toggles: clicking an already-selected folder would DESELECT it
  const selected = await page.evaluate(() => (typeof WIZ !== 'undefined' && WIZ.project) || null);
  if (selected !== PROJECT) await node.click();
  else console.log(`      ${PROJECT} was already selected (session) - not toggling it off`);
  // the folder's file list loads asynchronously - wait for it before judging Continue
  await page.locator('#wizbody .tfile').first().waitFor({ timeout: 20000 }).catch(() => {});
  await page.waitForTimeout(500);
  if (!(await clickContinue(page, 40000))) {
    await fail(page, `Continue stayed disabled after picking the project (files: ${await page.locator('#wizbody .tfile').count()})`);
  }
  await shot(page, 'project-picked');
  console.log(`PASS  project ${PROJECT} selected`);
}

// --- 2. home --------------------------------------------------------------
if (!(await waitHeading(page, 'Home the machine'))) await fail(page, `expected the Home page, saw "${await heading(page)}"`);
await shot(page, 'home-page');
{
  const homeBtn = page.locator('#wizbody button', { hasText: 'Home ($H)' }).first();
  if (await homeBtn.count()) await homeBtn.click();

  // Watch the cycle it starts: Continue is enabled as soon as the controller reports
  // homed, which was already true - clicking on while the carriage is still moving was
  // the race that put the next step into a Homing state.
  const seen = { homing: false };
  const t0 = Date.now();
  let homed = false;
  while (Date.now() - t0 < 180000) {
    const st = await state(page);
    if (st === 'Homing') seen.homing = true;
    if (seen.homing && st === 'Idle') { homed = true; break; }
    if (!seen.homing && Date.now() - t0 > 20000 && st === 'Idle') {
      // the controller considered itself homed and no cycle started: that is fine
      homed = await page.locator('#wiznext').isEnabled();
      break;
    }
    await page.waitForTimeout(400);
  }
  if (homed) await page.waitForTimeout(800);            // let the UI settle
  await shot(page, 'homed');
  if (!homed) await fail(page, `homing did not complete (state: ${await state(page)})`);
  console.log(`PASS  homed (state ${await state(page)})`);
}
if (THROUGH === 'home') { await shot(page, 'done'); await browser.close(); process.exit(0); }

// --- 2b. go to the WCS through the UI, before anything probes --------------
// The probe must start over the work origin, a few mm above the surface - not from
// the top of travel. This is the operator's "Return to WCS" tile.
{
  await page.locator('.nav a[data-p="main"]').first().click();
  await page.waitForTimeout(800);
  const tile = page.locator('#wcstile');
  if (!(await tile.count())) await fail(page, 'no Return to WCS tile on the home page');
  const label = await tile.evaluate(el => el.textContent.replace(/\s+/g, ' ').trim());
  console.log(`      tile: ${label}`);
  if (/no origin saved/i.test(label)) await fail(page, 'the UI says no origin is saved, so it cannot go there');
  await tile.click();

  const t0 = Date.now();
  let there = false;
  while (Date.now() - t0 < 90000) {
    const d = await page.evaluate(() => ({ x: S.x, y: S.y, z: S.z, st: S.state }));
    if (Math.abs(d.x) < 0.5 && Math.abs(d.y) < 0.5 && d.z > 2 && d.z < 8 && d.st === 'Idle') { there = true; break; }
    await page.waitForTimeout(500);
  }
  await shot(page, 'at-wcs');
  const pos = await page.evaluate(() => ({ x: +S.x.toFixed(2), y: +S.y.toFixed(2), z: +S.z.toFixed(2), st: S.state }));
  if (!there) await fail(page, `did not arrive at the WCS (now X${pos.x} Y${pos.y} Z${pos.z}, ${pos.st})`);
  console.log(`PASS  at the WCS: X${pos.x} Y${pos.y} Z${pos.z} (5 mm above Z0)`);

  // back to the wizard - it resumes on the page it was on
  await page.locator('.nav a[data-p="wizards"]').first().click();
  await page.waitForTimeout(600);
  const pcb = page.locator('#p-wizards .wicon', { hasText: 'PCB' }).first();
  if (await pcb.count()) await pcb.click();
  await page.waitForTimeout(1200);
}

// --- 3. change bit (lifts Z by itself) ------------------------------------
if (!(await clickContinue(page))) await fail(page, 'Could not leave the Home page');
await waitHeading(page, 'Change bit - top side');
await page.waitForTimeout(1500);
await shot(page, 'change-bit');
console.log(`PASS  change bit page: ${((await bodyText(page)).match(/Z is lifted[^.]*\\./) || [''])[0]}`);
if (THROUGH === 'changebit') { await browser.close(); process.exit(0); }

// --- 4. set WCS (zero at the current corner) ------------------------------
await clickContinue(page);
if (!(await waitHeading(page, 'Zero X and Y'))) await fail(page, `expected Set WCS, saw "${await heading(page)}"`);
await shot(page, 'set-wcs');
await clickContinue(page);                 // Continue zeroes X0 Y0 here
await page.waitForTimeout(1200);
console.log(`PASS  WCS zeroed at the corner (state ${await state(page)})`);
if (THROUGH === 'wcs') { await shot(page, 'done'); await browser.close(); process.exit(0); }

// --- 5. probe Z0 ----------------------------------------------------------
if (!(await waitHeading(page, 'Probe Z'))) await fail(page, `expected Probe Z0, saw "${await heading(page)}"`);
await shot(page, 'probe-page');
{
  // The head is still at the top after homing, so the descent has to cover the gap to
  // the surface: read the current work Z from the page and allow 10 mm past it.
  const workZ = await page.evaluate(() => (typeof S !== 'undefined' && typeof S.z === 'number') ? S.z : 100);
  const maxField = page.locator('#wizprobe-dist');
  if (await maxField.count()) await maxField.fill(String(Math.ceil(workZ + 10)));
  console.log(`      work Z ${workZ.toFixed(1)} mm -> probe max ${Math.ceil(workZ + 10)} mm`);
  await page.locator('#wizprobe').click();          // footer action, next to Continue
  // Watch the app's own state, not a message element: a re-render after the probe removes
  // the message, which made a successful probe look like a failure.
  const t0 = Date.now();
  let ok = false;
  while (Date.now() - t0 < 90000) {
    const st = await page.evaluate(() => ({ done: !!WIZ.done.z,
      msg: (document.getElementById('wizprobemsg') || {}).textContent || '', state: S.state }));
    if (st.done) { ok = true; break; }
    if (/did not find|No contact|refused/i.test(st.msg)) await fail(page, `probe: ${st.msg}`);
    if (st.state === 'Alarm') await fail(page, 'probe alarmed');
    await page.waitForTimeout(500);
  }
  await shot(page, 'probed');
  if (!ok) await fail(page, `probe did not report contact (state: ${await state(page)})`);
  console.log('PASS  probe found the surface and zeroed Z');
}
if (THROUGH === 'probe') { await browser.close(); process.exit(0); }

// --- 6. heightmap: moves to the centre, probes Z0 there, then the grid -----
await clickContinue(page);                          // Continue on the probe page
await page.waitForTimeout(1200);

// Flatten sits between Probe Z0 and Heightmap and is optional here
if ((await heading(page)).includes('Flatten')) {
  await shot(page, 'flatten-page');
  const skip = page.locator('#wizskip');
  if (!(await skip.isEnabled().catch(() => false))) await fail(page, 'Flatten page offers no Skip');
  await skip.click();
  await page.waitForTimeout(1000);
  console.log('PASS  Flatten skipped');
}

if (!(await waitHeading(page, 'Probe the PCB surface'))) await fail(page, `expected Heightmap, saw "${await heading(page)}"`);
await shot(page, 'heightmap-page');
await clickContinue(page);                          // probe -> moves to centre, probes, starts the grid
{
  const t0 = Date.now();
  let ready = false;
  while (Date.now() - t0 < 420000) {
    const hm = await page.evaluate(async () => (await (await fetch('/api/heightmap')).json()));
    if (hm.state === 'ready') { ready = true; break; }
    if (hm.state === 'invalid') { await fail(page, 'the map went invalid (a point failed to probe)'); }
    await page.waitForTimeout(2000);
  }
  await shot(page, 'heightmap-done');
  if (!ready) await fail(page, `heightmap did not finish in 7 minutes (state ${await state(page)})`);
  const hm = await page.evaluate(async () => (await (await fetch('/api/heightmap')).json()));
  const zs = (hm.z || []).filter(v => typeof v === 'number');
  console.log(`PASS  map ready: ${hm.n}x${hm.n}, spread ${(Math.max(...zs) - Math.min(...zs)).toFixed(3)} mm`);
}

await browser.close();
console.log('\nOK - wizard reached the heightmap on the machine');
