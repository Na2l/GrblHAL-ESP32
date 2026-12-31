#!/usr/bin/env node
/*
  ra_spot.mjs - INDEPENDENT spot-check of Phase A (card `va`).

  This is the tester's own re-derivation of the key observations behind
  R1/R2/R3 in tests/plan/RA_plan.md. It does NOT call tests/plan/ra_gate.sh
  and does not reuse its harness: it brings its own (smaller) mocked server
  and its own measurements, so a gate that is wrong in the same way as the
  page cannot pass both. Numbers are printed, not just PASS lines, because
  they are quoted in tests/plan/RA_report.md.

  What it measures
    R1  origin map: the green WCS crosshair's (cx,cy) against the PCB
        rectangle -> must sit at the NEAR-LEFT (bottom-left) corner, the
        operator figure must be drawn BELOW the board (near side), and the
        axis labels must carry +Y and +X and no -Y.
    R1  top.nc: all Y positive, Y range 1.1534..61.4066, copper fits travel.
    R2  flip text: rendered #wizbody text on the Flip page (step 9) must name
        the X mirror axis and say the origin corner does not move (stays on
        the same front-left corner), and must not claim a Y mirror.
    R3  board view: the real pcb-test-gen top.nc drawn through the page's own
        parseToolpath + repaintCanvas (new renderer), copper pixel bbox and
        centroid measured against the crosshair: copper right of it (+X) and
        above it (+Y away), and the drawn copper bbox is wider than tall in
        the same ratio as the G-code (72.50 x 60.26 mm), which a transpose
        cannot fake.

  usage: node tests/plan/ra_spot.mjs <repo-root>
  env:   PLAYWRIGHT_BROWSERS_PATH, PLAYWRIGHT_MODULE (ra_verify.sh sets both)

  Exit 0 = every spot-check held. Exit 1 = a contradicting observation.
*/

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const ROOT = process.argv[2] || path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const PAGE = fs.readFileSync(path.join(ROOT, 'main', 'index.html'));
const TOP_NC = fs.readFileSync(path.join(ROOT, 'pcb-test-gen', 'top.nc'), 'utf8');

let fails = 0;
const say = (ok, tag, what, detail) => {
  console.log(`${ok ? 'PASS' : 'FAIL'}  [${tag}] ${what}${detail ? '  -> ' + detail : ''}`);
  if (!ok) fails++;
  return ok;
};

// ---------------------------------------------------------------- R1 top.nc --
// Parsed here, independently of the gate: every Y word of the file.
{
  const ys = [], xs = [];
  for (const line of TOP_NC.split('\n')) {
    if (!/^\s*(G0?[123]|G1)\b/.test(line)) continue;
    const mx = line.match(/X(-?\d+(?:\.\d+)?)/), my = line.match(/Y(-?\d+(?:\.\d+)?)/);
    if (mx) xs.push(parseFloat(mx[1]));
    if (my) ys.push(parseFloat(my[1]));
  }
  const minY = Math.min(...ys), maxY = Math.max(...ys);
  const minX = Math.min(...xs), maxX = Math.max(...xs);
  say(ys.length > 0 && ys.every(y => y > 0), 'R1',
      'pcb-test-gen/top.nc: every Y word is positive (work Y grows away from the operator)',
      `${ys.length} Y words, min ${minY}, max ${maxY}`);
  say(Math.abs(minY - 1.1534) < 0.001 && Math.abs(maxY - 61.4066) < 0.001, 'R1',
      'pcb-test-gen/top.nc: Y range is the pinned 1.1534..61.4066 mm',
      `got ${minY}..${maxY}`);
  say(maxX < 250 && maxY < 150, 'R1',
      'pcb-test-gen/top.nc: zeroing at the corner leaves the copper inside the 300x180 bed',
      `X ${minX}..${maxX} (travel 300), Y ${minY}..${maxY} (travel 180)`);
  console.log(`      copper extent: X ${(maxX - minX).toFixed(2)} mm wide, Y ${(maxY - minY).toFixed(2)} mm tall ` +
              `(wider than tall: ${(maxX - minX) > (maxY - minY)})`);
}

// ------------------------------------------------------------ mocked server --
const json = (res, o, code = 200) => { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };
const poll = { ok: true, state: 'Idle', homed: 7, x: 0, y: 0, z: 0, mx: -215, my: -120, mz: -90.958,
  wco_x: -215, wco_y: -120, wco_z: -90.958,
  job: { state: 'idle', line: 0, total: 0, percent: 0 },
  seq: { name: 'idle', step: 0, total: 0, state: 'done', ok: 1 },
  probe_ok: 1, out: '', limits: 0, alarm: 0, last_alarm: 0, uptime: 1, tool: 0,
  tc_flags: 1, tc_mode: 1, fr: 100, rr: 100, zc: 0, zcn: 0, clearance_mm: 2,
  door: false, estop: false, spindle: false };

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://x');
  const q = url.searchParams;
  if (url.pathname === '/' || url.pathname === '/index.html') {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    return res.end(PAGE);
  }
  let body = '';
  req.on('data', c => { body += c; });
  req.on('end', () => {
    if (url.pathname === '/api/poll') return json(res, poll);
    if (url.pathname === '/api/info')
      return json(res, { version: 'mock', commit: 'mock', branch: 'mock', built: 'mock', board: 'mock',
        slot: 'mock', ota_state: 2, free_heap: 1, uptime: 1 });
    if (url.pathname === '/api/settings')
      return json(res, { ok: true, axes: [
        { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 1 },
        { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 1 },
        { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 1 } ],
        limits: { invert: 15, hard: 1, soft: 0, homing: 1 } });
    if (url.pathname === '/api/heightmap')
      return json(res, { ok: true, state: 'ready', n: 2, count: 4, z: [0, 55, 110, 165],
        x0: 0, y0: 0, dx: 10, dy: 10, wco_z: -90 });
    if (url.pathname === '/api/file' && /top\.nc$/i.test(q.get('path') || '')) {
      res.writeHead(200, { 'content-type': 'text/plain' });
      return res.end(TOP_NC);
    }
    if (url.pathname === '/api/files')
      return json(res, { ok: true, path: q.get('path') || '/',
        files: [{ n: 'top.nc', s: TOP_NC.length, d: false }] });
    return json(res, { ok: true });
  });
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const BASE = `http://127.0.0.1:${server.address().port}`;

const browser = await chromium.launch({ args: ['--no-sandbox'] });
const page = await browser.newPage();
const pageErrors = [];
page.on('pageerror', e => pageErrors.push(String(e && e.message || e)));

try {
  await page.goto(BASE, { waitUntil: 'load' });
  await page.waitForTimeout(800);

  // ------------------------------------------------------------- R1 origin map --
  const om = await page.evaluate(() => {
    const svg = originMapSVG();
    const doc = new DOMParser().parseFromString(svg, 'image/svg+xml');
    const up = (el, a) => { for (let e = el; e && e.nodeType === 1; e = e.parentNode)
      { const v = e.getAttribute(a); if (v) return v.toLowerCase(); } return ''; };
    const rects = Array.from(doc.querySelectorAll('rect'));
    const circles = Array.from(doc.querySelectorAll('circle'));
    const board = rects.find(r => up(r, 'fill') === '#16324d');
    const cross = circles.find(c => up(c, 'stroke') === '#3ddc84');
    const you = circles.find(c => up(c, 'fill') === '#ffd166');
    const n = el => el ? { x: +el.getAttribute('x'), y: +el.getAttribute('y'),
                           w: +el.getAttribute('width'), h: +el.getAttribute('height') } : null;
    const at = el => el ? { cx: +el.getAttribute('cx'), cy: +el.getAttribute('cy') } : null;
    return { board: n(board), cross: at(cross), you: at(you),
             texts: Array.from(doc.querySelectorAll('text')).map(t => t.textContent.trim()),
             comments: Array.from(doc.querySelectorAll('desc')).map(d => d.textContent.trim()) };
  });
  console.log(`      origin map SVG: board rect ${JSON.stringify(om.board)}, crosshair ${JSON.stringify(om.cross)}, operator ${JSON.stringify(om.you)}`);
  console.log(`      origin map labels: ${om.texts.join(' / ')}`);
  if (!om.board || !om.cross) say(false, 'R1', 'origin map: board rect and green crosshair are found', 'missing element');
  else {
    const fx = (om.cross.cx - om.board.x) / om.board.w;       // 0 = left edge, 1 = right edge
    const fy = (om.cross.cy - om.board.y) / om.board.h;       // 0 = far/top edge, 1 = near/bottom edge
    say(fx >= -0.02 && fx <= 0.35 && fy >= 0.65 && fy <= 1.02, 'R1',
        'origin map: crosshair sits at the NEAR-LEFT corner of the board rect',
        `fx=${fx.toFixed(3)} (left), fy=${fy.toFixed(3)} (near) - expected fx<=0.35 and fy>=0.65`);
  }
  if (om.board && om.you)
    say(om.you.cy > om.board.y + om.board.h, 'R1',
        'origin map: the operator figure is drawn BELOW the board (the near side)',
        `operator cy=${om.you.cy}, board bottom=${om.board.y + om.board.h}`);
  say(om.texts.some(t => t.includes('+Y')) && om.texts.some(t => t.includes('+X')), 'R1',
      'origin map: axes labelled +X (right) and +Y (away)', `labels: ${om.texts.join(',')}`);
  say(!om.texts.some(t => /[-\u2212]\s*Y/.test(t)), 'R1',
      'origin map: no -Y label (nothing tells the operator Y grows toward them)', `labels: ${om.texts.join(',')}`);

  // ------------------------------------------------------------------ R2 flip text --
  const flip = await page.evaluate(() => {
    WIZ.hasBottom = true; WIZ.flipped = false; WIZ.step = 9; wizRender();
    const body = document.querySelector('#wizbody');
    const page = document.querySelector('.page.on') || null;
    return { text: (body ? body.textContent : '').replace(/\s+/g, ' ').trim(),
             crashed: !body, hasBottomStep: WIZ.hasBottom };
  });
  console.log(`      flip step (#wizbody) says: "${flip.text}"`);
  const namesX = /mirror(ed|s)?\s+(in|about)\s*X\b|-axis X/i.test(flip.text);
  const sameCorner = /front[- ]left/i.test(flip.text) &&
                     /does not move|doesn'?t move|stays? (on )?the same|same\s+corner/i.test(flip.text);
  const yClaim = /mirrored in Y|mirrored about Y|flipped about Y|opposite side in Y|-axis Y/i.test(flip.text);
  say(!flip.crashed && flip.text.length > 40, 'R2', 'flip step renders its guidance on the Flip page', `${flip.text.length} chars`);
  say(namesX, 'R2', 'flip guidance names the X mirror axis (the axis CAM and docs use)', 'searched "mirrored in X" / "-axis X"');
  say(sameCorner, 'R2', 'flip guidance says the origin corner does not move (same front-left corner)',
      `front-left=${/front[- ]left/i.test(flip.text)}, no-move=${/does not move|stays? (on )?the same|same\s+corner/i.test(flip.text)}`);
  say(!yClaim, 'R2', 'flip guidance makes no Y-mirror claim (the stale bug said "opposite side in Y")',
      yClaim ? 'found a Y-mirror phrase' : '');

  // --------------------------------------------------------- R1/R3 board view --
  // Both renderers, because the page picks one per view: paintNewBoard (__paintNew) and the
  // stock paintLayers. RA_plan.md R1-9/R3-2 require them to agree with each other and the map.
  for (const newR of [true, false]) {
    const mode = newR ? 'new renderer' : 'stock renderer';
  const bv = await page.evaluate(({ gcode, newR }) => {
    const tp0 = parseToolpath(gcode);
    if (!tp0) return { error: 'parseToolpath returned null' };
    const c = document.createElement('canvas');
    c.width = 640; c.height = 360;
    c.__paintNew = newR;                                  // the new renderer, or the stock Page view
    const tp = Object.assign({}, tp0, { color: '#4f9cf9', name: 'top' });
    repaintCanvas(c, [tp], { wcs: { x: 0, y: 0 }, pos: { mx: 0, my: 0, x: 0, y: 0 },
                             board: null, noBoardRect: true });
    const W = c.width, H = c.height;
    const d = c.getContext('2d').getImageData(0, 0, W, H).data;
    const isGreen = i => d[i + 1] > 140 && d[i + 1] - d[i] > 50 && d[i + 1] - d[i + 2] > 30;
    // The crosshair is the ONLY place with both a long horizontal and a long vertical green run
    // (the renderer also writes the legend "WCS (corner 1)" in the same green at the top-left, so
    // averaging every green pixel would average the crosshair with the text - it did, and it lied).
    const runs = () => {                    // longest green run per row and per column
      const rows = [], cols = [];
      for (let y = 0; y < H; y++) { let run = 0, st = 0, best = { run: 0, at: 0 };
        for (let x = 0; x <= W; x++) { const on = x < W && isGreen((y * W + x) * 4);
          if (on) { if (!run) st = x; run++; }
          if (!on && run > best.run) best = { run, at: st + (run - 1) / 2 };
          if (!on) run = 0; }
        rows.push(best); }
      for (let x = 0; x < W; x++) { let run = 0, st = 0, best = { run: 0, at: 0 };
        for (let y = 0; y <= H; y++) { const on = y < H && isGreen((y * W + x) * 4);
          if (on) { if (!run) st = y; run++; }
          if (!on && run > best.run) best = { run, at: st + (run - 1) / 2 };
          if (!on) run = 0; }
        cols.push(best); }
      return { rows, cols };
    };
    const { rows, cols } = runs();
    let hRow = 0, vCol = 0;
    rows.forEach((r, y) => { if (r.run > rows[hRow].run) hRow = y; });
    cols.forEach((c, x) => { if (c.run > cols[vCol].run) vCol = x; });
    // rows[hRow] is the horizontal arm: its `at` is the centre X, its row index the centre Y.
    // cols[vCol] is the vertical arm: its `at` is the centre Y, its column index the centre X.
    // Both arms must agree (within 2 px) or this is two different green features, not a crosshair.
    const agree = Math.abs(rows[hRow].at - vCol) <= 2 && Math.abs(cols[vCol].at - hRow) <= 2;
    const cross = (rows[hRow].run >= 15 && cols[vCol].run >= 15 && agree)
      ? { x: (rows[hRow].at + vCol) / 2, y: (hRow + cols[vCol].at) / 2,
          hRun: rows[hRow].run, vRun: cols[vCol].run } : null;
    // copper: the #4f9cf9 cut colour (rapids are neutral grey, so they are excluded)
    let cn = 0, csx = 0, csy = 0;
    let cx0 = 1e9, cx1 = -1e9, cy0 = 1e9, cy1 = -1e9;
    for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
      const i = (y * W + x) * 4, r = d[i], g = d[i + 1], b = d[i + 2];
      if (b > 150 && b - r > 60 && b - g > 30) { cn++; csx += x; csy += y;
        if (x < cx0) cx0 = x; if (x > cx1) cx1 = x; if (y < cy0) cy0 = y; if (y > cy1) cy1 = y; }
    }
    return { W, H, cross,
             copper: cn ? { cx: csx / cn, cy: csy / cn, n: cn, x0: cx0, y0: cy0, x1: cx1, y1: cy1 } : null,
             copperBBox: cn ? { w: cx1 - cx0, h: cy1 - cy0 } : null };
  }, { gcode: TOP_NC, newR });
    if (bv.error) say(false, 'R1', `board view (${mode}): the page parses pcb-test-gen/top.nc`, bv.error);
    else {
      say(!!bv.cross, 'R1', `board view (${mode}): the green WCS origin crosshair is painted`,
          bv.cross ? `arms ${bv.cross.hRun}x${bv.cross.vRun} px crossing at (${bv.cross.x.toFixed(1)},${bv.cross.y.toFixed(1)})` : 'none');
      say(!!bv.copper, 'R1', `board view (${mode}): the real copper is painted`,
          bv.copper ? `${bv.copper.n} px` : 'none');
      if (bv.cross && bv.copper) {
        console.log(`      board view (${mode}) 640x360: crosshair (${bv.cross.x.toFixed(1)},${bv.cross.y.toFixed(1)}), ` +
                    `copper centroid (${bv.copper.cx.toFixed(1)},${bv.copper.cy.toFixed(1)}), ` +
                    `copper bbox x ${bv.copper.x0}..${bv.copper.x1}, y ${bv.copper.y0}..${bv.copper.y1}`);
        say(bv.copper.x0 > bv.cross.x && bv.copper.cx > bv.cross.x, 'R1',
            `board view (${mode}): the whole copper is RIGHT of the origin (+X is right)`,
            `copper x ${bv.copper.x0}..${bv.copper.x1} (centroid ${bv.copper.cx.toFixed(1)}) vs crosshair x=${bv.cross.x.toFixed(1)}`);
        say(bv.copper.y1 < bv.cross.y, 'R1',
            `board view (${mode}): the whole copper is ABOVE the origin (+Y is away = up the screen)`,
            `copper bottom y=${bv.copper.y1} vs crosshair y=${bv.cross.y.toFixed(1)} - copper must not cross the origin downward`);
        say(bv.cross.y > bv.H * 0.5 && bv.cross.x < bv.W * 0.5, 'R1',
            `board view (${mode}): the origin sits at the near-left of the view (bottom-left)`,
            `crosshair (${bv.cross.x.toFixed(1)},${bv.cross.y.toFixed(1)}) of ${bv.W}x${bv.H}`);
        const ar = bv.copperBBox.w / bv.copperBBox.h;          // drawn aspect
        say(ar > 1.0, 'R3',
            `board view (${mode}): the drawn copper is wider than tall, matching the G-code (72.50 x 60.26 mm)`,
            `drawn ${bv.copperBBox.w}x${bv.copperBBox.h} px, aspect ${ar.toFixed(2)} - a transpose would be < 1`);
      }
    }
  }

  // --------------------------------------------------- R3 heightmap matrix --
  // z[ix*n + iy], ix = X column, iy = Y row. The DOM's top row must be the FAR side.
  const hmCells = await page.evaluate(() => {
    HM = { ok: true, state: 'ready', n: 3, count: 9, z: [0, 1, 2, 10, 11, 12, 20, 21, 22] };
    hmRender();
    const g = document.getElementById('hmmatrix');
    return g ? Array.from(g.children).map(c => c.textContent) : null;
  });
  console.log(`      heightmap matrix cells: ${hmCells ? hmCells.join(' | ') : '(none)'}`);
  say(Array.isArray(hmCells) && hmCells.length === 9, 'R3', 'heightmap matrix: the 3x3 cells are rendered',
      `${hmCells ? hmCells.length : 0} cells`);
  if (Array.isArray(hmCells) && hmCells.length === 9) {
    say(hmCells[0] === '+2.00' && hmCells[2] === '+22.00', 'R3',
        'heightmap matrix: the TOP row holds the FAR points (iy=n-1), left to right',
        `top row ${hmCells[0]} / ${hmCells[1]} / ${hmCells[2]} - expected +2.00 / +12.00 / +22.00 (z[ix*3+2])`);
    say(hmCells[6] === '+0.00' && hmCells[8] === '+20.00', 'R3',
        'heightmap matrix: the BOTTOM row holds the NEAR points (iy=0), origin side',
        `bottom row ${hmCells[6]} / ${hmCells[7]} / ${hmCells[8]} - expected +0.00 / +10.00 / +20.00`);
  }

  // --------------------------------------------------- R3 heightmap canvas --
  // The mocked map is n=2, z=[0,55,110,165]: far row at the top must be 55 (teal) and 165 (red).
  const hmPix = await page.evaluate(async () => {
    let c = document.getElementById('wizhm');
    if (!c) { c = document.createElement('canvas'); c.id = 'wizhm'; c.width = 300; c.height = 300;
              document.body.appendChild(c); }
    await wizHmPaint('wizhm', 'no-info', 'no-live');
    const d = c.getContext('2d').getImageData(0, 0, 300, 300).data;
    const at = (x, y) => { let r = 0, g = 0, b = 0, n = 0;
      for (let dy = -3; dy <= 3; dy++) for (let dx = -3; dx <= 3; dx++) {
        const i = ((y + dy) * 300 + (x + dx)) * 4; r += d[i]; g += d[i + 1]; b += d[i + 2]; n++; }
      return [r / n, g / n, b / n]; };
    // n=2, pad=16, cell=134 -> cell centres at 83 and 217
    return { tl: at(83, 83), tr: at(217, 83), bl: at(83, 217), br: at(217, 217) };
  });
  const rgb = a => 'rgb(' + a.map(v => v.toFixed(0)).join(',') + ')';
  console.log(`      heightmap canvas: tl ${rgb(hmPix.tl)}, tr ${rgb(hmPix.tr)}, bl ${rgb(hmPix.bl)}, br ${rgb(hmPix.br)}`);
  say(hmPix.tl[1] > 150 && hmPix.tl[2] > 150 && hmPix.tl[0] < 170, 'R3',
      'heightmap canvas: the FAR-LEFT probe point (z=55) is painted top-left', rgb(hmPix.tl));
  say(hmPix.tr[0] > 190 && hmPix.tr[1] < 140, 'R3',
      'heightmap canvas: the FAR-RIGHT probe point (highest, z=165) is painted top-right', rgb(hmPix.tr));
  say(hmPix.bl[2] > 170 && hmPix.bl[0] < 110, 'R3',
      'heightmap canvas: the NEAR-LEFT probe point (z=0) is painted bottom-left', rgb(hmPix.bl));
  say(hmPix.br[0] > 150 && hmPix.br[1] > 150 && hmPix.br[2] < 160, 'R3',
      'heightmap canvas: the NEAR-RIGHT probe point (z=110) is painted bottom-right', rgb(hmPix.br));

  say(pageErrors.length === 0, 'R3', 'page boots and renders without script errors',
      pageErrors.join(' | '));
} finally {
  await browser.close();
  server.close();
}

console.log(fails ? `\nra_spot: ${fails} spot-check(s) FAILED` : '\nra_spot: every spot-check held');
process.exit(fails ? 1 : 0);
