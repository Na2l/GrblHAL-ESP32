#!/usr/bin/env node
/*
  heightmap_load_live.mjs - does a saved map survive being loaded?

  This is the check the mock-based walkthrough cannot do: it talks to a real
  controller and watches the map across a load, which is where "the map shows
  for a second and then disappears" has to be caught.

  What it does, all read-only except the load itself:
    1. reads /api/info  (reset_reason - 4/6 means the board rebooted/crashed)
    2. finds a saved map:  /wcs.json -> project, else a folder scan for heightmap.map
    3. GET /api/heightmap            (the state before)
    4. POST /api/heightmap?action=load with the file text
    5. polls GET /api/heightmap every 250 ms for --watch seconds and prints every
       state/count change - a load that turns back into "empty" is the bug
    6. drains /api/poll?console=1 while watching, so the controller says why:
         "HM: map invalidated (work zero changed)"   -> the WCO hook wiped it
         "HM: map cleared"                           -> M104
         "HM: probing failed at ..."                 -> a probe ran and failed
    7. reads /api/info again: a changed uptime/reset_reason means the board
       restarted under the load (a panic, not a UI bug)

  Usage:
    PLAYWRIGHT not needed - plain node:
      node scripts/heightmap_load_live.mjs [--base http://192.168.1.66] [--map /path/heightmap.map] [--watch 15]

  Exit code 0 = the map was still there at the end, 1 = it went away (with the
  reason printed), 2 = could not run (board unreachable, no map on the card).
*/

import http from 'node:http';

const arg = (name, dflt) => {
  const i = process.argv.indexOf('--' + name);
  return i > 0 ? process.argv[i + 1] : dflt;
};
const BASE = (arg('base', 'http://192.168.1.66')).replace(/\/$/, '');
const WATCH = Number(arg('watch', '15'));
const MAP_ARG = arg('map', '');

const t0 = Date.now();
const log = (...a) => console.log(`${String(((Date.now() - t0) / 1000).toFixed(2)).padStart(6)}s`, ...a);

function req (path, opts = {}) {
  const url = new URL(BASE + path);
  return new Promise((resolve, reject) => {
    const r = http.request({
      hostname: url.hostname, port: url.port || 80, path: url.pathname + url.search,
      method: opts.method || 'GET', timeout: opts.timeout || 8000,
      headers: opts.body ? { 'content-type': 'text/plain', 'content-length': Buffer.byteLength(opts.body) } : {},
    }, res => {
      let body = '';
      res.setEncoding('utf8');
      res.on('data', c => { body += c; });
      res.on('end', () => resolve({ status: res.statusCode, body }));
    });
    r.on('timeout', () => r.destroy(new Error('timeout')));
    r.on('error', reject);
    if (opts.body) r.write(opts.body);
    r.end();
  });
}
const json = async (p, o) => JSON.parse((await req(p, o)).body);

async function findMap () {
  if (MAP_ARG) return { path: MAP_ARG, text: (await req('/api/file?path=' + encodeURIComponent(MAP_ARG))).body };
  // the project the origin belongs to is the map the operator means
  try {
    const wcs = await json('/api/file?path=/wcs.json');
    if (wcs && wcs.project) {
      const p = `/${wcs.project}/heightmap.map`;
      const r = await req('/api/file?path=' + encodeURIComponent(p));
      if (r.status === 200 && /^HM1/.test(r.body)) return { path: p, text: r.body };
    }
  } catch (e) { /* no wcs.json on the card */ }
  const root = await json('/api/files?path=/');
  for (const f of root.files || []) {
    if (!f.d) continue;
    const p = `/${f.n}/heightmap.map`;
    const r = await req('/api/file?path=' + encodeURIComponent(p));
    if (r.status === 200 && /^HM1/.test(r.body)) return { path: p, text: r.body };
  }
  return null;
}

const short = h => h && h.n ? `${h.state} ${h.count}/${h.n * h.n} n=${h.n}` : `${h && h.state} (no grid)`;

let info;
try {
  info = await json('/api/info');
} catch (e) {
  console.error(`cannot reach ${BASE}: ${e.message}`);
  console.error('the controller is not answering - power-cycle it and run this again');
  process.exit(2);
}
log(`board ${info.version} slot=${info.slot} uptime=${info.uptime} ms reset_reason=${info.reset_reason}`);
const bootBefore = { uptime: info.uptime, reset: info.reset_reason };

const before = await json('/api/heightmap');
log('before load:', short(before));

const found = await findMap().catch(() => null);
if (!found) {
  console.error('no saved heightmap.map on the card (neither /wcs.json project nor a folder scan)');
  process.exit(2);
}
const n = (found.text.match(/n=(\d+)/) || [])[1];
log(`map file ${found.path} (${found.text.length} B, n=${n || '?'})`);

const load = await json('/api/heightmap?action=load', { method: 'POST', body: found.text });
log('load answered:', JSON.stringify(load));
if (!load.ok) process.exit(2);

// ---- watch: the interesting part -----------------------------------------
let last = null, wentAway = null, consoleSeen = [];
const deadline = Date.now() + WATCH * 1000;
while (Date.now() < deadline) {
  let hm, poll;
  try {
    hm = await json('/api/heightmap');
    poll = await json('/api/poll?console=1');       // drains the console ring: this IS the why
  } catch (e) {
    wentAway = wentAway || `board stopped answering: ${e.message}`;
    log('board stopped answering:', e.message);
    break;
  }
  if (poll && poll.out) {
    for (const line of poll.out.split('\n')) {
      if (line.trim()) { consoleSeen.push(line.trim()); log('console:', line.trim()); }
    }
  }
  const s = short(hm);
  if (s !== last) { log('map:', s); last = s; }
  if (hm.state !== 'ready' && last !== null && !wentAway)
    wentAway = `the controller reports "${hm.state}" after the load`;
  await new Promise(r => setTimeout(r, 250));
}

const after = await json('/api/heightmap').catch(() => null);
const info2 = await json('/api/info').catch(() => null);
log('after load:', short(after));
if (info2) log(`uptime ${bootBefore.uptime} -> ${info2.uptime} ms, reset_reason ${bootBefore.reset} -> ${info2.reset_reason}`);

const restarted = info2 && (info2.uptime < bootBefore.uptime + WATCH * 1000 && info2.uptime < 60000);
if (restarted) log('VERDICT: the controller restarted while the map was loaded (panic/reset, not a UI bug)');
else if (wentAway) log('VERDICT: the map did not survive -', wentAway);
else log('VERDICT: the map survived the load and stayed ready');

if (!consoleSeen.length) log('console: nothing reported while watching');
if (restarted || wentAway) process.exit(1);
