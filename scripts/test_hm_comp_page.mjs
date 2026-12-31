#!/usr/bin/env node
/*
  test_hm_comp_page.mjs - the page's compensated-file save (main/index.html hmCompEnsure):
    - builds the copy of the side ON THE TABLE (top.nc before the flip, bottom.nc after)
    - asks the controller first and does not rebuild a copy it reports fresh
    - a failure carries the controller's reason (the wizard shows it and stays on the step)

    PLAYWRIGHT_MODULE=... PLAYWRIGHT_BROWSERS_PATH=... node scripts/test_hm_comp_page.mjs

  The controller is the in-process model (scripts/lib/mock-controller.mjs); nothing moves.
*/
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createMock } from './lib/mock-controller.mjs';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'), 'utf8');

let fails = 0;
const check = (name, ok, detail) => {
  console.log((ok ? 'PASS  ' : 'FAIL  ') + name + (detail !== undefined ? '  (' + detail + ')' : ''));
  if (!ok) fails++;
};

const mock = createMock(PAGE);
const base = await mock.listen();
const browser = await chromium.launch({ channel: 'chromium', headless: true, args: ['--no-sandbox'] });
const page = await (await browser.newContext()).newPage();
const errors = [];
page.on('pageerror', e => errors.push(e.message));
await page.goto(base + '/', { waitUntil: 'domcontentloaded' });
await page.waitForFunction(() => typeof hmCompEnsure === 'function');

const builds = () => mock.cmds.filter(c => String(c).startsWith('HMCOMP build ')).map(c => String(c).slice(13));
const READY = { ok: true, state: 'ready', n: 3, count: 9, x0: 0, y0: 0, dx: 5, dy: 5, wco_z: -92.4,
                ref_z: -92.4, flip_x: 0, z: [0, 0.01, 0.02, 0.01, 0, 0.01, 0.02, 0.01, 0] };

// 1. top side: the copy of top.nc is built once
let ok = await page.evaluate(async r => { WIZ.project = 'garage'; WIZ.flipped = false;
                                          return hmCompEnsure(false, r, true); }, READY);
check('top side: saved', ok === true);
check('top side: built /garage/top.nc', builds().join() === '/garage/top.nc', builds().join());

// 2. the controller reports that copy fresh: Continue again does not rewrite it
ok = await page.evaluate(async r => hmCompEnsure(false, r, true), READY);
check('fresh copy: not rebuilt (the controller decides freshness)', ok === true && builds().length === 1, builds().join());

// 3. after the flip the SAME map values need bottom.nc's copy
ok = await page.evaluate(async r => { WIZ.flipped = true; return hmCompEnsure(false, r, true); }, READY);
check('bottom side: built /garage/bottom.nc', ok === true && builds().at(-1) === '/garage/bottom.nc', builds().join());

// 4. a refusal carries the controller's reason
mock.state.compFail = 'line 1234: G2/G3 arcs are not supported - export the file as lines';
mock.state.compBuilt = {};
ok = await page.evaluate(async r => { WIZ.flipped = false; const k = await hmCompEnsure(false, r, true);
                                      return { k, err: HMCompErr }; }, READY);
check('failure: reported, with the controller reason', ok.k === false && /G2\/G3 arcs/.test(ok.err), ok.err);
mock.state.compFail = '';

check('no page errors', errors.length === 0, errors.join(' | '));
await browser.close();
console.log(fails ? `\nFAILED (${fails})` : '\nOK');
process.exit(fails ? 1 : 0);
