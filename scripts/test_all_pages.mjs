#!/usr/bin/env node
/*
  test_all_pages.mjs - walk EVERY page, press every control, and record what each one sends
  to the controller and which G-code the backend runs for it.

  This is the inventory test: it does not judge whether a motion is right (that is
  test_wizard_flow.mjs + tests/test_ui_seq.c), it proves that every page still works and
  prints the UI-command -> HTTP -> G-code map. It writes docs/UI_COMMANDS.md so the map is
  reviewable without reading code.

    PLAYWRIGHT_MODULE=... PLAYWRIGHT_BROWSERS_PATH=... node scripts/test_all_pages.mjs

  Safety: the controller is a model in this process (scripts/lib/mock-controller.mjs).
  Nothing here can move a machine.
*/

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createMock } from './lib/mock-controller.mjs';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'), 'utf8');

const PAGES = ['main', 'move', 'wizards', 'wizard-pcb', 'heightmap', 'files', 'motors',
  'settings-machine', 'machine-setup', 'calibration', 'settings-view', 'console', 'settings',
  'job', 'machine-menu', 'firmware', 'wizard-flat', 'wizard-simple'];

// Controls that must not be pressed by a sweep: they open a file picker, or they are the
// HALT/hold path whose behaviour is already covered line by line.
const SKIP = /upload|file|\.bin|restore|fwbin|restorefile/i;

const reports = [];

// Requests that are page furniture (polling, icons, file reads) are not "actions": they
// happen on their own and would bury the one line that matters.
const NOISE = /^(\/api\/poll|\/api\/file\b|\/api\/files\?|\/api\/info|\/api\/settings$|\/api\/heightmap$|\/api\/output|\/api\/diag|\/api\/fw\/status|\/icon-|\/app-|\/manifest|\/sw\.js)/;
const isAction = r => r.method !== 'GET' || !NOISE.test(r.path + (r.query ? '?' : ''));
const failures = [];

const mock = createMock(PAGE);
const base = await mock.listen();

const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await (await browser.newContext({ viewport: { width: 1000, height: 800 } })).newPage();
const pageErrors = [];
page.on('pageerror', e => pageErrors.push(e.message + '\n' + (e.stack || '').split('\n').slice(0, 4).join('\n')));
page.on('dialog', async d => { pageErrors.push('browser dialog: ' + d.message()); await d.dismiss().catch(() => {}); });

const dlgOpen = () => page.evaluate(() => {
  const d = document.getElementById('dlg');
  return d && d.classList.contains('on')
    ? { title: document.getElementById('dlgtitle').textContent, body: document.getElementById('dlgbody').textContent }
    : null;
});
const dlgDismiss = () => page.evaluate(() => {
  const d = document.getElementById('dlg');
  if (!d || !d.classList.contains('on')) return false;
  const buttons = [...document.querySelectorAll('#dlgbtns button')];
  const safe = buttons.find(b => /^(cancel|close|ok|dismiss)$/i.test(b.textContent.trim())) || buttons[0];
  if (safe) safe.click();
  return true;
});

async function showRoute (id) {
  await page.evaluate(n => { location.hash = '#/' + n; }, id);
  await page.waitForTimeout(350);
}

// the controls on the current page: buttons and anything with an inline handler
const controls = () => page.evaluate(() => {
  const on = document.querySelector('.page.on');
  if (!on) return [];
  const els = [...on.querySelectorAll('button, [onclick]')];
  return els.map((el, i) => ({ i, label: (el.textContent || el.getAttribute('onclick') || '').replace(/\s+/g, ' ').trim().slice(0, 40),
                               disabled: !!el.disabled, id: el.id || '' }))
    .filter(c => c.label && !c.disabled);
});
const clickControl = i => page.evaluate(n => {
  const on = document.querySelector('.page.on');
  const el = on && [...on.querySelectorAll('button, [onclick]')][n];
  if (!el) return false;
  el.click();
  return true;
}, i);

await page.goto(`${base}/#/main`, { waitUntil: 'domcontentloaded' });
await page.waitForTimeout(900);

for (const id of PAGES) {
  await showRoute(id);
  const shown = await page.evaluate(() => (document.querySelector('.page.on') || {}).id || '');
  const expected = 'p-' + id;
  const notBuilt = id === 'wizard-flat' || id === 'wizard-simple';
  if (!notBuilt && shown !== expected) failures.push(`${id}: expected ${expected}, got ${shown}`);
  if (notBuilt) {                       // covered by test_wizard_flow (it says so, on purpose)
    reports.push({ page: id, shown, controls: 0, actions: [], note: 'not built: lands on Home with a dialog' });
    console.log(`${id.padEnd(16)} not built (falls back to Home with a dialog)`);
    continue;
  }

  const seen = [];
  const list = await controls();
  for (const c of list) {
    if (SKIP.test(c.label)) continue;
    await showRoute(id);
    const before = mock.reqs.length;
    const clicked = await clickControl(c.i);
    if (!clicked) continue;
    // actions are asynchronous (a sequence runs, a fetch resolves, then a dialog appears):
    // give them a beat before looking, or the interesting ones look like no-ops
    await page.waitForTimeout(900);
    const d = await dlgOpen();
    if (d) await dlgDismiss();
    await page.waitForTimeout(250);
    const reqs = mock.reqs.slice(before).filter(isAction);
    const cmds = reqs.flatMap(r => r.cmds || []);
    const dialogs = d ? [d.title + ': ' + d.body.slice(0, 90).replace(/\s+/g, ' ')] : [];
    if (!reqs.length && !dialogs.length) continue;       // pure navigation
    seen.push({ control: c.label, id: c.id, reqs: reqs.map(r => `${r.method} ${r.path}${r.query ? '?' + r.query : ''}`),
                cmds, dialogs });
    // a click that alarmed the model would poison every later page
    if (mock.state.state !== 'Idle') { mock.state.state = 'Idle'; mock.state.alarm = 0; mock.state.last_alarm = 0; }
  }
  reports.push({ page: id, shown, controls: list.length, actions: seen });
  console.log(`${id.padEnd(16)} ${String(list.length).padStart(2)} controls, ${seen.length} captured actions`);
}

// ---- write the map -------------------------------------------------------
const lines = ['# UI commands → backend → G-code (generated)', '',
  'Produced by `scripts/test_all_pages.mjs`: every page, every control that does something,',
  'the request it makes and the G-code the firmware runs for it. The controller is a model',
  '(`scripts/lib/mock-controller.mjs`); no machine is involved.', ''];

for (const r of reports) {
  lines.push(`## ${r.page}`, '');
  if (r.note) { lines.push('_' + r.note + '_', ''); continue; }
  if (!r.actions.length) { lines.push('_no control on this page sends a command_', ''); continue; }
  lines.push('| control | request | G-code | dialog (why it stopped) |', '|---|---|---|---|');
  for (const a of r.actions) {
    const g = a.cmds.length ? a.cmds.map(c => '`' + c + '`').join('<br>') : '—';
    const q = a.reqs.length ? a.reqs.map(x => '`' + x + '`').join('<br>') : '—';
    const d = a.dialogs.length ? a.dialogs.map(x => x.replace(/\|/g, '\\|')).join('<br>') : '—';
    lines.push(`| ${a.control.replace(/\|/g, '\\|')} | ${q} | ${g} | ${d} |`);
  }
  lines.push('');
}
fs.writeFileSync(path.join(ROOT, 'docs', 'UI_COMMANDS.md'), lines.join('\n'));

await browser.close();
mock.close();

console.log('');
const total = reports.reduce((n, r) => n + r.actions.length, 0);
console.log(`${reports.length}/${PAGES.length} pages walked, ${total} actions captured → docs/UI_COMMANDS.md`);
if (pageErrors.length) { console.log('page errors:', pageErrors.slice(0, 5).join(' | ')); process.exit(1); }
if (failures.length) { console.log('failed:', failures.join(' | ')); process.exit(1); }
console.log('OK');
