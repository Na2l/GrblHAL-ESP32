#!/usr/bin/env node
/*
  test_toolchange_live.mjs - the tool-change dialog against a real controller.

  Drives the browser the way an operator would: the job is started over the API (that is
  what the Run page does), then everything after that is the UI's own state-driven dialog.
  It checks three things the API-level test cannot:

    1. the dialog opens by itself when the controller reports "Tool change";
    2. OK releases it and the tool actually changes;
    3. a page reload re-arms the dialog - the state, not a page variable, drives it.

  Usage:
    PLAYWRIGHT_MODULE=... node scripts/test_toolchange_live.mjs [http://host]

  The machine must be homed and Idle; the script homes it if needed and never clicks
  anything but the dialog's OK button.
*/
import process from 'node:process';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const BASE = (process.argv[2] || 'http://192.168.1.66').replace(/\/$/, '');
const FILE_A = process.argv[3] || '/tc_t1.nc';      // contains M6 T1
const FILE_B = process.argv[4] || '/tc2.nc';        // contains M6 T2

let fails = 0;
const check = (ok, name, detail) => {
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? '  (' + detail + ')' : ''}`);
  if (!ok) fails++;
};

const api = async (path, opts) => {
  const r = await fetch(BASE + path, opts);
  return r.json().catch(() => ({}));
};

const poll = () => api('/api/poll');

async function waitFor (pred, timeout = 45000, every = 400) {
  const t0 = Date.now();
  for (;;) {
    const d = await poll().catch(() => null);
    if (d && pred(d)) return d;
    if (Date.now() - t0 > timeout) return null;
    await new Promise(r => setTimeout(r, every));
  }
}

console.log(`controller: ${BASE}`);

// --- wait for the controller, then make sure it is homed and idle -----------
let d = await waitFor(d => typeof d.state === 'string', 60000);
check(!!d, 'controller answers /api/poll');

// A previous run may have left a job paused at a tool change: clear it before starting.
if (d && d.state !== 'Idle') {
  console.log(`clearing ${d.state} with a soft reset`);
  await api('/api/realtime?c=18');
  d = await waitFor(d => d.state === 'Idle', 30000);
}

if (!(d && d.homed === 7 && d.state === 'Idle')) {
  console.log('homing...');
  await api('/api/home');
  d = await waitFor(d => d.homed === 7 && d.state === 'Idle', 120000);
}
check(!!d && d.homed === 7, 'machine is homed and Idle', d ? `homed ${d.homed}` : 'timeout');

const toolBefore = d.tool;

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await browser.newPage({ viewport: { width: 900, height: 900 } });
await page.goto(BASE + '/', { waitUntil: 'domcontentloaded' });
await page.waitForTimeout(1500);

const modalOn = () => page.evaluate(() => document.getElementById('toolmodal')?.classList.contains('on') === true);
const modalText = () => page.evaluate(() => (document.getElementById('toolmodal') || {}).textContent || '');

// --- 1. the dialog opens by itself -----------------------------------------
console.log(`starting ${FILE_A} (M6 T1, current tool T${toolBefore})`);
const started = await page.evaluate(async (file) =>
  (await fetch('/api/job?path=' + encodeURIComponent(file), { method: 'POST' })).json(), FILE_A);
check(started.ok === true, 'job started', JSON.stringify(started.job || started.msg));

d = await waitFor(d => d.state === 'Tool change', 45000);
check(!!d, 'controller reports Tool change', d ? `line ${d.job.line}` : 'timeout');
if (d) {
  const opened = await page.waitForFunction(
    () => document.getElementById('toolmodal')?.classList.contains('on') === true, null, { timeout: 15000 })
    .then(() => true).catch(() => false);
  check(opened, 'the dialog opened by itself (no click, no reload)');

  const txt = await modalText();
  check(/T1\b/.test(txt), 'the dialog names the tool it is waiting for', txt.replace(/\s+/g, ' ').slice(0, 90));
  check(/waits|cannot move|parked/i.test(txt), 'the dialog says the machine is waiting');

  // --- 2. OK releases it ---------------------------------------------------
  await page.click('#toolok');
  d = await waitFor(d => d.state !== 'Tool change' && d.tool === 1, 30000);
  check(!!d, 'OK released the tool change and the tool is now T1', d ? d.state : 'timeout');
  const closed = await page.waitForFunction(
    () => document.getElementById('toolmodal')?.classList.contains('on') !== true, null, { timeout: 15000 })
    .then(() => true).catch(() => false);
  check(closed, 'the dialog closed once the state left Tool change');

  d = await waitFor(d => d.job.state === 'idle', 60000);
  check(!!d && d.end_line > 0, 'the job then ran to the end', d ? `end_line ${d.end_line}` : 'timeout');
}

// --- 3. a reload re-arms it ------------------------------------------------
console.log(`starting ${FILE_B} (M6 T2, current tool T${(await poll()).tool})`);
const startedB = await page.evaluate(async (file) =>
  (await fetch('/api/job?path=' + encodeURIComponent(file), { method: 'POST' })).json(), FILE_B);
check(startedB.ok === true, 'second job started', JSON.stringify(startedB.job || startedB.msg));

d = await waitFor(d => d.state === 'Tool change', 45000);
check(!!d, 'second tool change reached', d ? `line ${d.job.line}` : 'timeout');

if (d) {
  await page.reload({ waitUntil: 'domcontentloaded' });      // the operator walked away and came back
  await page.waitForTimeout(2500);
  const rearmed = await page.waitForFunction(
    () => document.getElementById('toolmodal')?.classList.contains('on') === true, null, { timeout: 15000 })
    .then(() => true).catch(() => false);
  check(rearmed, 'the dialog came back after a page reload (state-driven, not a flag)');

  await page.click('#toolok');
  d = await waitFor(d => d.state !== 'Tool change' && d.tool === 2, 30000);
  check(!!d, 'OK after the reload still releases it (tool T2)', d ? d.state : 'timeout');
  await waitFor(d => d.job.state === 'idle', 60000);
}

await browser.close();
console.log(fails ? `\n${fails} FAILURE(S)` : '\nOK - tool change works from the browser');
process.exit(fails ? 1 : 0);
