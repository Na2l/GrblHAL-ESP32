# Install the UI as an app (PWA)

Status: **verified 2026-11-25** against the live board, build
`v3018-pro-v1-6-g6592ca2` (`ota_0`, `http://192.168.1.66`), in **Chrome 131**
and **Edge 142** (both 16/16, `beforeinstallprompt` fired).

The controller serves plain HTTP on port 80. Chromium only allows service
workers and "Install app" in a **secure context** (HTTPS, or localhost), so on
desktop the install path needs the
`--unsafely-treat-insecure-origin-as-secure` flag. iOS/Android have no such
flag — phones need real HTTPS.

## What this test found (fixed)

The feature did **not** work before this check:

1. `CONFIG_HTTPD_MAX_REQ_HDR_LEN` was `512`. Real Chrome/Edge requests carry
   ~0.8–1.2 kB of headers, so `esp_http_server` answered **431 Request Header
   Fields Too Large** and the page never loaded — no manifest, no install.
   Raised to `2048` in `sdkconfig_s3_8m` (default) and `sdkconfig.dlc32_max`.
2. `scripts/gen_assets.py` only ran under `if __name__ == "__main__":`, but
   PlatformIO executes pre-scripts with a different `__name__`. On a clean
   checkout `main/app_assets.h` was never generated and `ui.c` failed to
   compile. It now runs both standalone and under SCons.

## Automated check

`scripts/test_pwa_install.mjs` drives Chromium twice — once with the flag,
once without — and asserts what Chrome's own installability engine checks:

```sh
# local Playwright install (not committed; .tools/ is gitignored)
cd .tools/pwa-test
npm i playwright && npx playwright install chromium

PLAYWRIGHT_MODULE="$PWD/node_modules/playwright/index.mjs" \
PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
  node /workspace/scripts/test_pwa_install.mjs http://192.168.1.66

# same checks in another Chromium build, e.g. Edge:
PWA_EXECUTABLE=/workspace/.tools/edge/opt/microsoft/msedge/msedge \
PLAYWRIGHT_MODULE=... PLAYWRIGHT_BROWSERS_PATH=... \
  node /workspace/scripts/test_pwa_install.mjs http://192.168.1.66
```

Result on the board (16/16):

| Check | Result |
|---|---|
| page served (no 431) | 200 |
| `isSecureContext` with flag | true |
| manifest linked, `application/manifest+json` | pass |
| `name` + `short_name`, `display: standalone`, `start_url`/`scope` | pass |
| icons reachable, 192×192, 512×512, maskable 512×512 | pass |
| service worker registered + active | pass |
| `Page.getInstallabilityErrors` | `[]` (empty) |
| `Page.getAppManifest` parse errors | none |
| `beforeinstallprompt` fired | **true** |
| without flag: secure context / SW / installable | all fail (`not-from-secure-origin`) |

An empty `getInstallabilityErrors` plus a firing `beforeinstallprompt` is the
same state that makes Chrome/Edge offer the install UI.

**What is not automated:** clicking the browser's install dialog. `prompt()` is
browser UI, it blocks headless Chrome, and this Chromium build exposes no
`PWA.*` CDP domain. The final click is a human step (below).

## Install on Chrome (desktop)

1. Allow the origin as secure — pick one:
   - `chrome://flags/#unsafely-treat-insecure-origin-as-secure` → add
     `http://192.168.1.66` → **Enabled** → **Relaunch**.
   - or start Chrome with
     `--unsafely-treat-insecure-origin-as-secure=http://192.168.1.66`.
     The flag is **not** persisted by the switch alone; add it to the shortcut
     (`chrome.exe --unsafely-treat-...`) or use the flag page.
2. Open `http://192.168.1.66/`.
3. Install: the install icon in the address bar, or **⋮ → Cast, save and
   share → Install page as app**.
4. The app opens in its own window (`display: standalone`), appears in the
   launcher/Start menu as **CNC** with the icon+CNC artwork. Its tab icon stays
   the icon-only favicon.

Uninstall / inspect: `chrome://apps`, or the app window's **⋮ → Uninstall**.

## Install on Edge (desktop)

Verified with Microsoft Edge 142.0.3595.94 (official `.deb`, unpacked
locally) — same result as Chrome: 16/16, `getInstallabilityErrors` empty,
`beforeinstallprompt` fired. Steps:

1. `edge://flags/#unsafely-treat-insecure-origin-as-secure` → add
   `http://192.168.1.66` → Enabled → relaunch (or the command-line switch).
2. Open the page → **… → Apps → Install this site as an app**.
3. Manage/uninstall in `edge://apps`.

## Limits

- **Flag is per exact origin** `scheme://host:port`, no path, no wildcards, and
  per browser profile. A DHCP address change silently breaks install and the
  service worker until the flag is updated (or a static lease is set).
- **Incognito can never install** (Chrome reports `in-incognito`); this also
  means automated tests must use a persistent profile, which
  `scripts/test_pwa_install.mjs` does.
- **Phones need HTTPS.** iOS Safari has no flag; "Add to Home Screen" there is
  a bookmark that opens in a tab, not a standalone app. Android Chrome may
  expose the flag page, but that is not a supported deployment path — serve
  HTTPS (`esp_https_server` + trusted cert, or a TLS reverse proxy) instead.
- **Not offline-capable.** The service worker is network-first and never
  pre-caches the shell (`caches.match()` has nothing to fall back to), so with
  the controller powered off the installed app shows a blank page. Live
  `/api/*` data is intentionally never cached. Making it offline-capable needs
  a precache step in `scripts/gen_assets.py` — not done.
- **One identity per manifest.** Every board serves the same
  `CNC 3018-PRO` name and `start_url: /`, so multiple controllers look
  identical in the app list until the manifest is parameterised.
- **Firmware updates:** the page is `no-store`, so reopening the installed app
  after an OTA picks up the new UI; nothing to clear.
