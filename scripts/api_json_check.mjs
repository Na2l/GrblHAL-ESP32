#!/usr/bin/env node
/*
  api_json_check.mjs - every JSON endpoint must parse and carry the fields the page reads.

  The page tests all talk to a JavaScript mock, so they cannot catch the firmware emitting
  malformed JSON (a missing brace in /api/poll shipped exactly that way). This script talks
  to a REAL controller (or any stand-in) and validates what it actually sends.

    node scripts/api_json_check.mjs [http://192.168.1.66]

  Read-only: it never sends a command that moves the machine. Exit 0 = every endpoint parsed
  and had its required keys.
*/

import http from 'node:http';

const BASE = (process.argv[2] || 'http://192.168.1.66').replace(/\/$/, '');

// path -> keys the page reads (from main/index.html)
const ENDPOINTS = [
  ['/api/poll', ['state', 'x', 'y', 'z', 'mx', 'my', 'mz', 'homed', 'alarm', 'wco_z', 'home_z', 'job', 'seq']],
  ['/api/info', ['version', 'commit', 'branch', 'slot', 'ota_state']],
  ['/api/settings', ['axes', 'limits']],
  ['/api/heightmap', ['state']],
  ['/api/toolchange', ['mode', 'opts']],
  ['/api/fw/status', ['ok', 'running']],
  ['/api/axes', ['mask', 'letters']],
  ['/api/setup', ['ok']],
  ['/api/diag', []],
  ['/api/files?path=/', ['files']],
  ['/api/status', ['state']],
  ['/api/output', null],            // plain text, not JSON
];

const get = path => new Promise((resolve, reject) => {
  const url = new URL(BASE + path);
  const req = http.request({ hostname: url.hostname, port: url.port || 80, path: url.pathname + url.search,
                             method: 'GET', timeout: 8000 }, res => {
    let body = '';
    res.setEncoding('utf8');
    res.on('data', c => { body += c; });
    res.on('end', () => resolve({ status: res.statusCode, body }));
  });
  req.on('timeout', () => req.destroy(new Error('timeout')));
  req.on('error', reject);
  req.end();
});

let fails = 0;
for (const [path, keys] of ENDPOINTS) {
  let r;
  try { r = await get(path); }
  catch (e) { console.log(`FAIL  ${path}  (${e.message})`); fails++; continue; }

  if (keys === null) {                                  // text endpoints: just reachable
    if (r.status === 200) console.log(`PASS  ${path}  (text, ${r.body.length} B)`);
    else { console.log(`FAIL  ${path}  http ${r.status}`); fails++; }
    continue;
  }
  let d;
  try { d = JSON.parse(r.body); }
  catch (e) {
    console.log(`FAIL  ${path}  not JSON: ${e.message}`);
    const at = Number((e.message.match(/position (\d+)/) || [])[1] || 0);
    if (at) console.log(`      ...${r.body.slice(Math.max(0, at - 40), at + 20)}`);
    fails++;
    continue;
  }
  const missing = keys.filter(k => !(k in d));
  if (missing.length) { console.log(`FAIL  ${path}  missing ${missing.join(', ')}`); fails++; }
  else console.log(`PASS  ${path}  (${r.body.length} B${keys.length ? ', ' + keys.length + ' keys' : ''})`);
}

console.log(fails ? `\n${fails} endpoint(s) failed` : '\nOK - every endpoint parsed and had its keys');
process.exit(fails ? 1 : 0);
