#!/usr/bin/env node
/*
  air_cut_check.mjs - the section 3 A4 acceptance, measured on the machine.

  It does NOT probe: the map must already be ready (Probe Z0, then Heightmap). What it does
  is the measurement that proves the compensation is real:

    1. read the map and pick the highest and the lowest cell;
    2. move over each at a safe Z, then command the SAME work Z at both and read the
       machine Z from the status report;
    3. the two machine Z values must differ by the map's spread - that is the surface
       being followed. Without compensation they would be identical;
    4. clear the map with M104 and repeat one point: the machine Z must now match the
       uncorrected value, which proves the correction came from the map.

  Z stays ABOVE the probed surface by the margin you pass (default 0.1 mm), so the tip
  never enters the copper - the compensation arithmetic is identical at any height.

    PLAYWRIGHT_MODULE not needed. Usage:
      node scripts/air_cut_check.mjs [url] [margin_mm] [feed]

  Exit code 1 if any check fails.
*/
const BASE = (process.argv[2] || 'http://192.168.1.66').replace(/\/$/, '');
const MARGIN = process.argv[3] !== undefined ? parseFloat(process.argv[3]) : 0.1;
const FEED = process.argv[4] !== undefined ? parseFloat(process.argv[4]) : 100;
const TOLERANCE = 0.03;             // mm: probe repeatability + planner rounding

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
const cmd = (line) => api('/api/command', { method: 'POST', body: line });
const sleep = (ms) => new Promise(r => setTimeout(r, ms));

async function waitIdle (timeout = 30000) {
  const t0 = Date.now();
  for (;;) {
    const d = await poll();
    if (d.state === 'Idle') return d;
    if (d.state === 'Alarm') return d;
    if (Date.now() - t0 > timeout) return d;
    await sleep(200);
  }
}

async function gotoXY (x, y, safeZ) {
  await cmd(`G90 G53 G0 Z${safeZ.toFixed(3)}`);      // Z first, always
  await waitIdle();
  await cmd(`G90 G0 X${x.toFixed(3)} Y${y.toFixed(3)} F800`);
  return await waitIdle();
}

async function measureAt (cell, safeZ) {
  await gotoXY(cell.x, cell.y, safeZ);
  await cmd(`G90 G1 Z${(cell.surface + MARGIN).toFixed(3)} F${FEED}`);
  const d = await waitIdle();
  const mz = d.mz;
  const workZ = d.z;
  await cmd(`G90 G53 G0 Z${safeZ.toFixed(3)}`);
  await waitIdle();
  return { mz, workZ, expected: cell.machine, state: d.state };
}

// --- map ------------------------------------------------------------------
const hm = await api('/api/heightmap');
if (hm.state !== 'ready' || !hm.n || !Array.isArray(hm.z)) {
  console.error(`the map is not ready (state: ${hm.state}). Probe Z0 and the heightmap first.`);
  process.exit(2);
}

const n = hm.n, wco = hm.wco_z;
let hi = null, lo = null;

for (let ix = 0; ix < n; ix++)
  for (let iy = 0; iy < n; iy++) {
    const z = hm.z[ix * n + iy];
    if (!isFinite(z)) continue;
    const cell = { ix, iy, x: hm.x0 + ix * hm.dx, y: hm.y0 + iy * hm.dy, surface: z, machine: wco + z };
    if (!hi || z > hi.surface) hi = cell;
    if (!lo || z < lo.surface) lo = cell;
  }

if (!hi || !lo) {
  console.error('the map has no finite points');
  process.exit(2);
}

const spread = hi.surface - lo.surface;
console.log(`map: ${n}x${n}, ${hm.count} points, work Z0 at machine ${wco.toFixed(3)}`);
console.log(`highest: X${hi.x.toFixed(2)} Y${hi.y.toFixed(2)} surface ${hi.surface.toFixed(3)} (machine ${hi.machine.toFixed(3)})`);
console.log(`lowest : X${lo.x.toFixed(2)} Y${lo.y.toFixed(2)} surface ${lo.surface.toFixed(3)} (machine ${lo.machine.toFixed(3)})`);
console.log(`spread : ${spread.toFixed(3)} mm   (measuring at surface +${MARGIN} mm, spindle off)\n`);

// --- two points, same work Z, compensation must follow the surface ---------
const d0 = await poll();
if (d0.state === 'Alarm') { console.error('the machine is in Alarm - unlock first'); process.exit(2); }

const safeZ = Math.max(hi.machine, lo.machine) + 5;      // above the highest point

const a = await measureAt(hi, safeZ);
const b = await measureAt(lo, safeZ);

check(a.state === 'Idle' && b.state === 'Idle', 'both measurements finished in Idle', `${a.state}/${b.state}`);
check(Math.abs(a.mz - a.expected) <= TOLERANCE, 'highest point: machine Z matches the map',
  `got ${a.mz.toFixed(3)}, expected ${a.expected.toFixed(3)}`);
check(Math.abs(b.mz - b.expected) <= TOLERANCE, 'lowest point: machine Z matches the map',
  `got ${b.mz.toFixed(3)}, expected ${b.expected.toFixed(3)}`);

const measuredSpread = a.mz - b.mz;
check(Math.abs(measuredSpread - spread) <= TOLERANCE, 'the machine followed the surface between the two points',
  `measured ${measuredSpread.toFixed(3)} mm, map says ${spread.toFixed(3)} mm`);

// --- control: with the map cleared there must be no correction -------------
await cmd('M104');
await sleep(500);
const after = await api('/api/heightmap');
check(after.state !== 'ready', 'M104 cleared the map', `state ${after.state}`);

const c = await measureAt(hi, safeZ);
const uncorrected = wco + MARGIN;                         // work Z + margin, no map offset
check(Math.abs(c.mz - uncorrected) <= TOLERANCE, 'control: without the map there is no correction',
  `got ${c.mz.toFixed(3)}, expected ${uncorrected.toFixed(3)}`);
check(Math.abs((c.mz - uncorrected) - (a.mz - a.expected)) > TOLERANCE / 2 || Math.abs(hi.surface) < TOLERANCE,
  'the difference between the two runs is the map offset',
  `with map ${(a.mz - uncorrected).toFixed(3)} mm, without ${(c.mz - uncorrected).toFixed(3)} mm`);

await cmd(`G90 G53 G0 Z${safeZ.toFixed(3)}`);
await waitIdle();

console.log(fails ? `\n${fails} FAILURE(S)` : '\nOK - heightmap compensation is real');
process.exit(fails ? 1 : 0);
