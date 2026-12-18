// Drives the new UI against the real machine. DRY=1 -> load + screenshot only.
import { createRequire } from 'module';
import { mkdirSync } from 'fs';
const require = createRequire('/opt/dsh/node_modules/.pnpm/node_modules/');
const { chromium } = require('playwright');

const DRY = process.env.DRY === '1';
const SHOTS = '/workspace/newui/shots';
mkdirSync(SHOTS, { recursive: true });
const URL = 'http://127.0.0.1:8081/';
const EXE = '/opt/playwright-browsers/chromium_headless_shell-1243/chrome-headless-shell-linux64/chrome-headless-shell';
const sleep = ms => new Promise(r => setTimeout(r, ms));

const browser = await chromium.launch({ executablePath: EXE, args: ['--no-sandbox', '--disable-gpu'] });
try {
  const page = await browser.newPage({ viewport: { width: 1500, height: 940 }, deviceScaleFactor: 2 });
  page.on('console', m => { if (m.type() === 'error') console.log('[page]', m.text()); });
  await page.goto(URL, { waitUntil: 'domcontentloaded' });
  await Promise.race([
    page.evaluate(() => window.NUI_READY),
    sleep(30000).then(() => { throw new Error('UI did not become ready in 30 s'); }),
  ]);
  await page.waitForTimeout(800);
  const st0 = await page.evaluate(() => window.NUI.state());
  console.log('loaded. state:', st0 && st0.state,
    'pos:', st0 && [st0.x, st0.y, st0.z].map(v => v.toFixed(2)).join(','));
  await page.screenshot({ path: SHOTS + '/00-loaded.png' });
  if (DRY) { console.log('DRY done'); process.exit(0); }

  const state = () => page.evaluate(() => window.NUI.state());
  const shot = async name => {
    await page.evaluate(() => window.scrollTo(0, 0));   // keep the DRO header in frame
    await page.waitForTimeout(120);
    await page.screenshot({ path: `${SHOTS}/${name}.png` });
  };
  async function gate (why) {
    const s = await state();
    if (!s) throw new Error('no state (' + why + ')');
    if (s.alarm || s.limits || ((s.homed & 7) !== 7) ||
        ['Alarm', 'Door', 'E-Stop', 'Homing', 'Tool change'].includes(s.state))
      throw new Error('safety gate (' + why + '): ' +
        JSON.stringify({ state: s.state, alarm: s.alarm, limits: s.limits, homed: s.homed }));
    return s;
  }
  async function waitState (pred, what, timeoutMs = 60000) {
    const t0 = Date.now(); let hits = 0;
    while (Date.now() - t0 < timeoutMs) {
      const s = await state();
      if (!s) throw new Error('lost controller (' + what + ')');
      if (s.alarm || s.limits)
        throw new Error('fault during ' + what + ': ' +
          JSON.stringify({ state: s.state, alarm: s.alarm, limits: s.limits }));
      if (pred(s)) { if (++hits >= 3) return s; } else hits = 0;
      await sleep(200);
    }
    throw new Error('timeout: ' + what);
  }
  const nearXY = (s, x, y, tol = 0.25) => Math.abs(s.x - x) < tol && Math.abs(s.y - y) < tol;

  // 1) go to the saved WCS (work 0,0)
  await gate('pre-WCS');
  await page.click('#btnWcs');
  let s = await waitState(s2 => nearXY(s2, 0, 0), 'arrival at WCS');
  console.log('WCS reached:', s.x.toFixed(3), s.y.toFixed(3), 'z', s.z.toFixed(3));

  // 2) lift to 10 mm above the board
  await gate('pre-lift');
  await page.click('#btnLift');
  s = await waitState(s2 => s2.z > 9.7, 'Z10', 45000);
  console.log('lifted: z =', s.z.toFixed(3));
  await shot('01-lifted');

  // 3) corner tour — screenshot at each corner
  const corners = await page.evaluate(() => window.NUI.corners());
  if (corners.length !== 4) throw new Error('no corners: ' + JSON.stringify(corners));
  console.log('corners:', corners.map(c => `${c.label}(${c.x.toFixed(2)},${c.y.toFixed(2)})`).join(' '));
  for (let i = 0; i < 4; i++) {
    await gate('pre-' + corners[i].label);
    await page.waitForSelector(`#corners button[data-corner="${i}"]:not([disabled])`, { timeout: 15000 });
    await page.click(`#corners button[data-corner="${i}"]`);
    s = await waitState(s2 => nearXY(s2, corners[i].x, corners[i].y), 'arrival at ' + corners[i].label);
    await sleep(900); // let the trail and marker settle before the capture
    await shot('corner-' + (i + 1));
    console.log(corners[i].label, 'reached:', s.x.toFixed(3), s.y.toFixed(3), 'z', s.z.toFixed(3));
  }
  console.log('ALL DONE');
} finally {
  await browser.close();
}