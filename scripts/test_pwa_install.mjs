#!/usr/bin/env node
/*
  test_pwa_install.mjs - check "Install app" preconditions for the CNC web UI.

  The controller serves plain HTTP. Chrome/Edge only treat an origin as a
  secure context (required for service workers + PWA install) when it is
  HTTPS or localhost, unless the origin is whitelisted with
  --unsafely-treat-insecure-origin-as-secure. This script launches Chromium
  twice against the board:

    * with the flag    -> everything installability depends on must pass
    * without the flag -> must be non-installable (proves the flag is needed)

  It cannot click the browser's "Install app" menu entry (that is chrome UI,
  not page UI). It verifies every machine-checkable precondition Chrome uses
  for installability, via CDP Page.getInstallabilityErrors / Page.getAppManifest.

  Usage:
    PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
      node scripts/test_pwa_install.mjs [http://192.168.1.66]

  Requires: npm i playwright  &&  npx playwright install chromium
*/

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

// Resolve playwright from the local install, or from PLAYWRIGHT_MODULE when the
// test lives outside a node project (ESM ignores NODE_PATH).
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');

const BASE = (process.argv[2] || process.env.CNC_URL || 'http://192.168.1.66').replace(/\/$/, '');
const ORIGIN = new URL(BASE).origin;
const FLAG = `--unsafely-treat-insecure-origin-as-secure=${ORIGIN}`;

const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
};

async function probe(useFlag, tag) {
  const args = ['--no-sandbox', '--disable-gpu'];
  if (useFlag) args.push(FLAG);

  // A persistent profile is required: Chrome never installs PWAs from an
  // incognito context ("in-incognito" installability error).
  const userDataDir = fs.mkdtempSync(path.join(os.tmpdir(), `cnc-pwa-${tag}-`));
  // Default: Playwright's Chromium (Chrome-for-Testing). Set PWA_EXECUTABLE to
  // point at another Chromium build (e.g. Edge) to check parity.
  const exe = process.env.PWA_EXECUTABLE;
  const context = await chromium.launchPersistentContext(userDataDir, {
    channel: exe ? undefined : 'chromium',
    executablePath: exe || undefined,
    headless: true, args, viewport: { width: 1280, height: 900 },
  });
  const page = context.pages()[0] || await context.newPage();
  const cdp = await context.newCDPSession(page);

  // Capture beforeinstallprompt before any navigation.
  await page.addInitScript(() => {
    window.__bip = false;
    window.addEventListener('beforeinstallprompt', () => { window.__bip = true; });
  });

  const resp = await page.goto(BASE + '/', { waitUntil: 'domcontentloaded', timeout: 20000 });
  await page.waitForTimeout(2500); // let the page register its service worker

  const state = await page.evaluate(async () => {
    const out = { secure: window.isSecureContext, swSupported: 'serviceWorker' in navigator };
    try {
      const reg = await navigator.serviceWorker.getRegistration();
      out.swRegistered = !!reg;
      out.swActive = !!(reg && reg.active);
      out.swScope = reg ? reg.scope : null;
      out.swController = !!navigator.serviceWorker.controller;
      if (!reg && 'serviceWorker' in navigator) {
        // force a registration attempt so we can report the actual error
        try {
          await navigator.serviceWorker.register('/sw.js');
          out.swRegistered = true;
        } catch (e) { out.swError = String(e && e.message || e); }
      }
    } catch (e) { out.swError = String(e && e.message || e); }
    const link = document.querySelector('link[rel="manifest"]');
    out.manifestHref = link ? link.href : null;
    try {
      const r = await fetch('/manifest.webmanifest');
      out.manifestStatus = r.status;
      out.manifestType = r.headers.get('content-type');
      out.manifest = await r.json();
    } catch (e) { out.manifestError = String(e && e.message || e); }
    out.bip = !!window.__bip;
    return out;
  });

  // Icon reachability + intrinsic size, from the page origin.
  const icons = (state.manifest && state.manifest.icons) || [];
  const iconChecks = [];
  for (const ic of icons) {
    const ic1 = await page.evaluate(async (src) => {
      const r = await fetch(src);
      if (!r.ok) return { src, ok: false, status: r.status };
      const blob = await r.blob();
      const bmp = await createImageBitmap(blob);
      return { src, ok: true, w: bmp.width, h: bmp.height, bytes: blob.size };
    }, ic.src);
    iconChecks.push({ ...ic1, purpose: ic.purpose || 'any' });
  }

  let manifestInfo = null, installability = null;
  try {
    await cdp.send('Page.enable');
    manifestInfo = await cdp.send('Page.getAppManifest');
    installability = await cdp.send('Page.getInstallabilityErrors');
  } catch (e) {
    installability = { error: String(e && e.message || e) };
  }

  const title = await page.title().catch(() => '');
  await context.close();
  fs.rmSync(userDataDir, { recursive: true, force: true });
  return { status: resp ? resp.status() : null, title, state, iconChecks, manifestInfo, installability };
}

const localhostLike = /^(localhost|127\.0\.0\.1|\[::1\])$/.test(new URL(BASE).hostname);

console.log(`\n== with flag: ${FLAG} ==`);
const on = await probe(true, 'on');
check('page served over HTTP 200', on.status === 200, `status=${on.status}`);
check('origin is a secure context', on.state.secure === true, localhostLike ? 'localhost is exempt' : 'flag applied');
check('manifest linked and parsed', !!on.state.manifest && on.state.manifestStatus === 200,
  `content-type=${on.state.manifestType}`);
const m = on.state.manifest || {};
check('manifest has name + short_name', !!(m.name && m.short_name), `${m.name} / ${m.short_name}`);
check('manifest display is standalone', m.display === 'standalone', String(m.display));
check('manifest start_url + scope', !!m.start_url && !!m.scope, `${m.start_url} scope=${m.scope}`);
const sizes = on.iconChecks.map(i => i.w).filter(Boolean);
check('icon 192x192 reachable', on.iconChecks.some(i => i.ok && i.w === 192));
check('icon 512x512 reachable', on.iconChecks.some(i => i.ok && i.w === 512));
check('maskable icon present', on.iconChecks.some(i => i.purpose === 'maskable' && i.ok));
console.log('      icons:', JSON.stringify(on.iconChecks.map(i => `${i.src}:${i.w}x${i.h}${i.purpose === 'maskable' ? ' maskable' : ''}`)));
check('service worker registered', on.state.swRegistered === true, on.state.swError || '');
check('service worker active', on.state.swActive === true);
const errs = on.installability && on.installability.installabilityErrors;
check('CDP installability errors empty', Array.isArray(errs) && errs.length === 0,
  errs ? JSON.stringify(errs.map(e => e.errorId)) : JSON.stringify(on.installability));
check('CDP manifest has no parse errors', on.manifestInfo && Array.isArray(on.manifestInfo.errors) && on.manifestInfo.errors.length === 0);
console.log(`      beforeinstallprompt fired (soft): ${on.state.bip}`);

console.log(`\n== without flag (negative control) ==`);
const off = await probe(false, 'off');
check('without flag: not a secure context', off.state.secure === false);
check('without flag: service worker blocked', off.state.swRegistered !== true,
  off.state.swError || 'registration did not complete');
const errs2 = off.installability && off.installability.installabilityErrors;
check('without flag: installability errors reported', Array.isArray(errs2) && errs2.length > 0,
  errs2 ? JSON.stringify(errs2.map(e => e.errorId)) : '');

const hard = results.filter(r => !r.name.includes('(soft)'));
const failed = hard.filter(r => !r.ok);
console.log(`\n${hard.length - failed.length}/${hard.length} checks passed`);
if (failed.length) {
  console.log('failed:', failed.map(f => f.name).join(', '));
  process.exit(1);
}
console.log('PWA install preconditions OK with the insecure-origin flag.');
