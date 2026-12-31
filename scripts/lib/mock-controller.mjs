/*
  mock-controller.mjs - a controller for the page tests: it MOVES.

  Positions are applied, work offsets are modelled, the probe finds contact (or alarms when
  the travel cannot reach copper), the firmware sequences are expanded to the same G-code
  ui_seq_plan.c produces, and every request the page makes is recorded with the commands it
  caused. Nothing here talks to a real board.
*/

import fs from 'node:fs';
import http from 'node:http';

// The probe search window as main/ui_seq_plan.h defines it: the mock expands the same sequence
// the firmware plans, so it reads the number instead of holding a second copy of it.
const REPO = new URL('../..', import.meta.url);
const UI_PROBE_SEARCH_MM = Number((fs.readFileSync(new URL('main/ui_seq_plan.h', REPO), 'utf8')
  .match(/#define\s+UI_PROBE_SEARCH_MM\s+([0-9.]+)f/) || [])[1]);
if (!(UI_PROBE_SEARCH_MM > 0))
  throw new Error('mock-controller: cannot read UI_PROBE_SEARCH_MM from main/ui_seq_plan.h');

// The two probe.z lines that depend on the machine at the time they run (main/ui_seq_plan.c).
const PROBE_GATE = { probeGate: 'g10' };
const PROBE_RETRACT = { probeGate: 'retract' };

export function createMock (pageHtml) {
  const state = {
    state: 'Idle', homed: 7, a: 0,
    mx: -215, my: -120, mz: -90.958,
    home_x: -2.001, home_y: -2.0, home_z: -80.958,
    surface_mz: -90.958,
    limits: 0, limits_seen: 0, alarm: 0, last_alarm: 0, probe: false, door: false,
    estop: false, spindle: false, uptime: 1, tool: 0, tool_pending: 0, tc_flags: 1, tc_mode: 1,
    job: { state: 'idle', line: 0, total: 0, percent: 0 }, fr: 100, rr: 100, zc: 0, zcn: 0,
    clearance_mm: 2,          // the firmware's PCB_CLEARANCE_MM, reported like /api/poll does
    probe_ok: 0,              // did the last probe touch? (sys.probe_succeeded)
  };
  const wco = { x: -215, y: -120, z: -90.958 };
  let absMode = true;
  const cmds = [];        // every line the backend ran
  const reqs = [];        // every request the page made, with the cmds it caused
  // /api/log fixtures (design §3): nine module rows, err+warn on by default, the ring
  // holding a few lines and three drops - the numbers the Logging card must display.
  const logCfg = { drops: 3, lines: 12, mods: [
    { id: 'probe', name: 'Probe', on: 1, lvl: 'warn', lv: 2 },
    { id: 'hmrun', name: 'Heightmap', on: 1, lvl: 'warn', lv: 2 },
    { id: 'seq', name: 'Sequence', on: 1, lvl: 'warn', lv: 2 },
    { id: 'motion', name: 'Motion', on: 1, lvl: 'warn', lv: 2 },
    { id: 'comp', name: 'Compensation', on: 1, lvl: 'warn', lv: 2 },
    { id: 'ui', name: 'Interface', on: 1, lvl: 'warn', lv: 2 },
    { id: 'net', name: 'Network', on: 1, lvl: 'warn', lv: 2 },
    { id: 'job', name: 'Job', on: 1, lvl: 'warn', lv: 2 },
    { id: 'sdcard', name: 'SD card', on: 0, lvl: 'off', lv: 2 } ] };
  const logBundleJson = JSON.stringify({ ok: true, parts: ['diag', 'cfg', 'record', 'log'],
                                         diag: { ok: true }, cfg: {}, record: false, log: { lines: [] } });
  const ring = [];
  const say = l => { ring.push(l); if (ring.length > 300) ring.shift(); };

  const work = () => ({ x: state.mx - wco.x, y: state.my - wco.y, z: state.mz - wco.z });

  // --- the sequences, mirroring main/ui_seq_plan.c -------------------------
  const CLEARANCE = () => state.clearance_mm || 2;
  const clearanceTarget = () => {
    let t = wco.z + CLEARANCE();
    if ((state.homed & 4) && t > state.home_z) t = state.home_z;
    return t;
  };
  function plan (name, q) {
    const f = (k, d) => (q.get(k) !== null ? parseFloat(q.get(k)) : d);
    const out = [];
    switch (name) {
      case 'clearance': {
        const t = clearanceTarget();
        if (state.mz < t - 0.02) out.push(`G90 G53 G0 Z${t.toFixed(3)} F300`);
        break;
      }
      case 'probe.z': {
        /* G38.3, the firmware's window, and steps 2/3 decided when they run: a miss sends no
           G10 and returns the head by the window (main/ui_seq_plan.c:71-100). */
        out.push(`G91 G38.3 Z-${UI_PROBE_SEARCH_MM.toFixed(3)} F${Math.abs(f('feed', 50)).toFixed(0)}`);
        out.push('G90');
        out.push(PROBE_GATE);                        // step 2: "G10 L20 P1 Z0", after a touch only
        out.push(PROBE_RETRACT);                     // step 3: clearance, or the window after a miss
        out.push('G90');
        break;
      }
      case 'trace': {
        const x0 = f('x0', 0), y0 = f('y0', 0), x1 = f('x1', 0), y1 = f('y1', 0);
        for (const [x, y] of [[x0, y0], [x1, y0], [x1, y1], [x0, y1], [x0, y0], [0, 0]])
          out.push(`G90 G1 X${x.toFixed(3)} Y${y.toFixed(3)} F1500`);
        break;
      }
      case 'bit.lift': {
        let t = state.mz + Math.abs(f('mm', 5));
        if ((state.homed & 4) && t > state.home_z) t = state.home_z;
        if (t - state.mz >= 0.05) out.push(`G90 G53 G0 Z${t.toFixed(3)} F300`);
        break;
      }
      case 'wcs.return': {
        out.push((state.homed & 7) === 7 ? '$HZ' : '$H');
        out.push(`G90 G53 G0 X${f('x', 0).toFixed(3)} Y${f('y', 0).toFixed(3)}`);
        out.push('G90 G10 L20 P1 X0 Y0');
        if (q.get('z') !== null) {
          out.push(`G90 G10 L20 P1 Z${(state.mz - f('z', 0)).toFixed(3)}`);
          out.push('G90 G1 Z5.000 F200');
        }
        break;
      }
      case 'tune': out.push('M300 S1046 P200', 'M300 S1568 P260'); break;
      default: return null;
    }
    return out;
  }

  // --- the parser: apply a line to the model ------------------------------
  function gc (line) {
    const l = String(line).trim();
    if (!l) return;
    cmds.push(l);
    if (l === '$H') { state.mx = state.home_x; state.my = state.home_y; state.mz = state.home_z; state.homed = 7; return; }
    if (l === '$HZ') { state.mz = state.home_z; state.homed |= 4; return; }
    if (/^G10/.test(l)) {
      const z = l.match(/Z(-?\d*\.?\d+)/), x = l.match(/X(-?\d*\.?\d+)/), y = l.match(/Y(-?\d*\.?\d+)/);
      if (z) wco.z = state.mz - parseFloat(z[1]);
      if (x) wco.x = state.mx - parseFloat(x[1]);
      if (y) wco.y = state.my - parseFloat(y[1]);
      if (z && state.hm === 'ready') { state.hm = 'empty'; say('[MSG:Warning: HM: map invalidated (work zero changed)]'); }
      return;
    }
    // BOTH probe words: the sequences send the no-error form, and a parser that matches only
    // the alarm form lets that line fall through to "not a motion line", modelling no probe at
    // all. (This is the defect the page sweep's green-but-empty result used to hide.)
    const probe = l.match(/G38\.[23]\s+Z(-?\d*\.?\d+)/);
    if (probe) {
      const target = state.mz + parseFloat(probe[1]);
      if (state.surface_mz !== null && target <= state.surface_mz) {
        state.mz = state.surface_mz;
        state.probe_ok = 1;
        say('[PRB:0,0,0,0:1]');
      } else {
        // G38.3: a miss is INFORMATION, not ALARM:5. The head stops at the end of the travel
        // (that is the whole point of the window) and the sequence returns it.
        state.mz = target;
        state.probe_ok = 0;
        say('[PRB:0,0,0,0:0]');
      }
      return;
    }
    if (/\bG90\b/.test(l)) absMode = true;
    if (/\bG91\b/.test(l)) absMode = false;
    if (!/G0\b|G1\b|G53/.test(l)) return;
    const w = {};
    for (const m of l.matchAll(/([XYZ])(-?\d*\.?\d+)/g)) w[m[1]] = parseFloat(m[2]);
    const g53 = /G53/.test(l);
    if ('Z' in w) {
      let mz = absMode ? (g53 ? w.Z : w.Z + wco.z) : state.mz + w.Z;
      if ((state.homed & 4) && mz > state.home_z) mz = state.home_z;
      state.mz = mz;
    }
    if ('X' in w) state.mx = absMode ? (g53 ? w.X : w.X + wco.x) : state.mx + w.X;
    if ('Y' in w) state.my = absMode ? (g53 ? w.Y : w.Y + wco.y) : state.my + w.Y;
  }

  const poll = () => {
    const p = work();
    return { ...state, x: p.x, y: p.y, z: p.z, wco_x: wco.x, wco_y: wco.y, wco_z: wco.z,
             out: ring.splice(0, ring.length).join('') };
  };

  const json = (res, o, code = 200) => { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };

  const server = http.createServer((req, res) => {
    const url = new URL(req.url, 'http://x');
    const q = url.searchParams;
    let body = '';
    req.on('data', c => { body += c; });
    req.on('end', () => {
      const entry = { method: req.method, path: url.pathname, query: q.toString().slice(0, 160), body: body.slice(0, 80), cmds: [] };
      const before = cmds.length;
      const done = o => { entry.cmds = cmds.slice(before); reqs.push(entry); return json(res, o); };

      if (url.pathname === '/' || url.pathname === '/index.html') {
        reqs.push(entry);
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        return res.end(pageHtml);
      }
      switch (url.pathname) {
        case '/api/poll': return done(poll());
        case '/api/info': return done({ version: 'mock', commit: 'mock', branch: '3018-pro', built: 'mock', board: 'mock',
          slot: 'ota_0', ota_state: 2, free_heap: 1, uptime: 1, reset_reason: 3 });
        case '/api/settings': return done({ ok: true, axes: [
          { letter: 'X', steps: 796.79, rate: 800, accel: 360000, travel: -300, dir_inv: 1 },
          { letter: 'Y', steps: 798.45, rate: 800, accel: 360000, travel: -180, dir_inv: 1 },
          { letter: 'Z', steps: 641.03, rate: 800, accel: 720000, travel: -200, dir_inv: 1 } ],
          limits: { invert: 15, hard: 1, soft: 0, homing: 1 } });
        case '/api/axes':
          if (req.method === 'POST') return done({ ok: true });
          return done({ ok: true, mask: 7, letters: 'XYZ' });
        case '/api/setup': return done(req.method === 'POST' ? { ok: true } : { ok: true, done: true });
        case '/api/heightmap':
          if (req.method === 'POST') {
            const a = q.get('action');
            // the firmware queues the M-code; the plugin then moves (traverse + probe per
            // grid point), which is not per-line G-code on the wire
            if (a === 'probe') { gc('M102      ; heightmap plugin: traverse + probe per grid point'); state.hm = 'ready'; }
            if (a === 'clear') { gc('M104'); state.hm = 'empty'; }
            return done({ ok: true });
          }
          return done({ ok: true, state: state.hm || 'empty' });
        case '/api/hmcomp': {
          // Like the firmware: /<dir>/<name> -> /<dir>/comp/<name>, stale until a POST builds it.
          const p = q.get('path') || '';
          const comp = p.replace(/\/([^/]+)$/, '/comp/$1');
          state.compBuilt = state.compBuilt || {};
          if (req.method === 'POST') {
            gc('HMCOMP build ' + p);
            if (state.compFail) return done({ ok: false, msg: state.compFail });
            state.compBuilt[p] = true;
            return done({ ok: true, rebuilt: true, path: comp });
          }
          return done({ ok: true, exists: !!state.compBuilt[p], fresh: !!state.compBuilt[p], path: comp });
        }
        case '/api/files':
          if (req.method === 'POST') return done({ ok: true });
          if (req.method === 'DELETE') return done({ ok: true });
          return done({ ok: true, path: q.get('path') || '/', files: [] });
        case '/api/file':
          // the debug bundle is the one file the page downloads (design §2)
          if (q.get('path') === '/hm/bundle.json') { reqs.push(entry); return json(res, JSON.parse(logBundleJson)); }
          return (() => { reqs.push(entry); res.writeHead(404); return res.end('{}'); })();
        case '/api/log': {
          if (req.method === 'POST') {
            let o = {};
            try { o = JSON.parse(body); } catch (e) {}
            const m = logCfg.mods.find(x => x.id === o.id);
            if (!m || (o.on !== 0 && o.on !== 1) || !(o.lvl >= 1 && o.lvl <= 4)) return done({ ok: false, msg: 'bad id/on/lvl' });
            m.on = o.on; m.lv = o.lvl; m.lvl = ['err', 'warn', 'info', 'debug'][o.lvl - 1];
            return done({ ok: true, ...m });
          }
          if (q.get('cfg') === '1')
            return done({ max: 4, drops: logCfg.drops, lines: logCfg.lines, size: 128, cfg: logCfg.mods });
          return done({ drops: logCfg.drops, lines: logCfg.lines, omitted: 0, cap: 128, run: 1,
                        log: logCfg.lines ? [{ t: 1234, m: 'probe', l: 'info', s: 'ref mz=-90.958 travel=3.00 floor=-91.158 depth=0.20' }] : [] });
        }
        case '/api/log/bundle':
          return done({ ok: true, path: '/hm/bundle.json' });
        case '/api/hmrun':
          return done({ ok: true, record: true, n: 5, count: 25, stored: 25, cap: 81, pt: [] });
        case '/api/command': gc(body); return done({ ok: true });
        case '/api/zero': {
          const ax = q.get('axis');
          if (ax === 'xy') { wco.x = state.mx; wco.y = state.my; }
          else if (ax === 'z') wco.z = state.mz;
          return done({ ok: true });
        }
        case '/api/jog': gc(`$J=G91 ${String(q.get('axis') || 'x').toUpperCase()}${q.get('d')} F${q.get('feed')}`); return done({ ok: true });
        case '/api/realtime': return done({ ok: true });
        case '/api/seq': {
          if (req.method !== 'POST') return done({ ok: false, msg: 'POST only' });
          const lines = plan(q.get('name') || '', q);
          if (lines === null) return done({ ok: false, msg: 'unknown sequence' });
          if (state.state !== 'Idle') return done({ ok: false, msg: 'machine not idle' });
          for (const l of lines) {
            if (state.state !== 'Idle') break;          // the firmware tick stops on an alarm
            if (l !== null && l.probeGate === 'g10') {
              // "this touch IS the surface" - never on a miss
              if (state.probe_ok) gc('G10 L20 P1 Z0');
              continue;
            }
            if (l !== null && l.probeGate === 'retract') {
              const t = clearanceTarget();
              if (state.probe_ok) {
                if (state.mz < t - 0.02) gc(`G90 G53 G0 Z${t.toFixed(3)} F300`);
              } else
                gc(`G91 G0 Z${UI_PROBE_SEARCH_MM.toFixed(3)} F300`);   // a miss: back by the window
              continue;
            }
            if (l === null) {
              const t = clearanceTarget();
              if (state.mz < t - 0.02) gc(`G90 G53 G0 Z${t.toFixed(3)} F300`);
              continue;
            }
            gc(l);
          }
          return done({ ok: true });
        }
        case '/api/job':
          if (req.method === 'DELETE') { state.job = { state: 'idle', line: 0, total: 0, percent: 0 }; return done({ ok: true, job: state.job }); }
          if (q.get('action')) return done({ ok: true, job: state.job });
          state.job = { state: 'running', file: q.get('path'), line: 1, total: 10, percent: 10 };
          return done({ ok: true, job: state.job });
        case '/api/toolchange': return done({ ok: true, mode: 1, opts: 3, has_g30: true, x: -169.449, y: -87.314, z: -2.0, tool: 0, pending: -1 });
        case '/api/fw/status': return done({ ok: true, running: 'a', version: 'v', state: 2, fallback: { label: 'b', version: 'v', date: 'd', state: 2 } });
        case '/api/fw/rollback': return done({ ok: true });
        default: return done({ ok: true });
      }
    });
  });

  return {
    state, wco, cmds, reqs, gc, plan, poll,
    listen: () => new Promise(r => server.listen(0, '127.0.0.1', () => r(`http://127.0.0.1:${server.address().port}`))),
    close: () => server.close(),
  };
}
