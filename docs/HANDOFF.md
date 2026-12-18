# Handoff / current state (DLC32 MAX, 3018-Pro)

Last updated: 2026-11-25. Branch: `3018-pro` of
https://github.com/Na2l/GrblHAL-ESP32 (fork of `grblHAL/ESP32`).

## Board & network

- MKS DLC32 MAX V1.0/V1.2, ESP32-S3 rev v0.2, 8 MB flash, 4 axes (X,Y,Z,A).
- WiFi STA `192.168.1.66` (SSID/password stored in the controller's NVS,
  **not** in this repo). AP fallback `grblHAL_AP` / `192.168.5.1`.
- Running: grblHAL ESP32 driver + our UI; A/B OTA (`ota_0`/`ota_1`,
  oradata states VALID), health gate + rollback enabled.
- Slot contents after the 2026-11-25 UI work: current build
  `3018-pro-f4cd2dc` (alternating slots on each OTA), other slot holds the
  previous valid build; health gate state 2.
- OTA endpoint: `POST http://<ip>:8080/ota` with `X-OTA-Password`.

## Secrets

- OTA password is **not** in the repo: `main/ota_secret.h` (gitignored),
  generate with `python3 scripts/make_ota_secret.py`.
- WiFi credentials: set via `$74`/`$75` or `tools/set_wifi.py`.

## Current controller settings (snapshot)

See `docs/board-settings-20261125.json` (full `/api/settings` dump). Summary:

| Axis | steps/mm | max rate | accel mm/s2 | travel mm |
|---|---|---|---|---|
| X | 796.79 | 800 | 100 | 300 |
| Y | 798.45 | 800 | 100 | 180 |
| Z | 641.03 | 800 | 200 | 200 (modified Z, measure again) |
| A | 250 | 500 | 10 | 200 |

- `$3=7` (X/Y/Z direction inverted), `$5=15` (limit polarity, NO switches
  to GND), hard limits ON, soft limits OFF, homing ON.
- Homing: dir mask 0, pull-off 2 mm, feed 100, seek 2000, debounce 250.
- Machine homes at the max end; work moves are negative.
- Home switches are at the min end after inversion config; both Z switches
  are wired to the Z input (parallel).

## Build / flash

```sh
git clone -b 3018-pro --recursive https://github.com/Na2l/GrblHAL-ESP32.git
cd GrblHAL-ESP32
python3 scripts/patch_submodules.py     # N_AXIS 4 + ftpd SD-mount fix
python3 scripts/make_ota_secret.py 'pw' # if you need to OTA the same board
pio run -e dlc32-max
# app: .pio/build/dlc32-max/dlc32-max.bin
```

- **After every flash, validate what the board actually sends**:
  `node scripts/api_json_check.mjs http://<ip>` parses every endpoint and checks the fields
  the page reads. The page tests all run against a JavaScript mock, so a malformed firmware
  JSON (e.g. a missing brace in `/api/poll`) is invisible to them.
- Recovery: `esptool.py --chip esp32s3 -p /dev/ttyUSB0 write_flash 0x10000 dlc32-max.bin`
  (or full image at `0x0`; stock 8 MB image + full dump in `backups/`, not in git).
- A/B: keep the other slot on a known-good build; `$RS` reports slots,
  `$RB` rolls back.

## Recently fixed (2026-11-25)

- **431 on every real browser**: `CONFIG_HTTPD_MAX_REQ_HDR_LEN` was 512, so any
  Chrome/Edge request (≈1 kB of headers) got 431 and the page never loaded.
  Raised to 2048 in `sdkconfig_s3_8m` and `sdkconfig.dlc32_max`; verified on
  the board (200 up to 2048 bytes, 431 above).
- **Clean build was broken**: `scripts/gen_assets.py` refused to run under
  SCons (`__main__` guard), so `main/app_assets.h` was never generated on a
  fresh clone. Now runs standalone and as a pre-script.
- PWA install verified in Chrome 131 and Edge 142 (16/16 checks,
  `beforeinstallprompt` fired) - see `docs/PWA_INSTALL.md` and
  `scripts/test_pwa_install.mjs`.
- `/api/info` reported a stale version (the ESP app descriptor is baked at CMake
  configure time, so incremental builds lied). It now reports the same
  `branch-commit[-dirty]` stamp the UI header shows.
- The main page printed the firmware version as an unstyled line that sat on
  the tile grid and duplicated the header pill. The pill now shows
  `commit[-dirty] · built <stamp>` (ellipsised, full text in the tooltip); the
  body line is gone.
- `build_stamp.py` counted its own generated header, the always-patched
  submodules and untracked dirs as dirty, so every build advertised `-dirty`.
  It now counts tracked changes in this repo only, so the flag means "the
  driver sources differ from the commit".
- Calibration wizard step 1 printed `state: undefined` because the template was
  built before the first `/api/poll` answer; it now updates live.
- UI page is now gzipped: `scripts/gen_assets.py` bakes the build stamp into the
  page, emits plain + `gzip.compress(..., mtime=0)` blobs, and `ui_root_handler`
  answers `Accept-Encoding: gzip` with `Content-Encoding: gzip` (108,348 B ->
  31,307 B, 71 % less; identity fallback byte-identical). `main/index_html.h`
  is gone - the page comes from the generated `main/app_assets.h`.

## UI consistency pass (2026-12-05)

The web page is one design language again; the walkthrough is 159/159 plus the 12
heightmap checks, and no browser dialog may be used anywhere.

- **One dialog.** `alert()`/`confirm()`/`prompt()` are gone from `main/index.html`
  (32 call sites). Everything goes through `#dlg` - `dialogAlert`, `dialogConfirm`,
  `dialogChoose` - with one question on screen at a time and `Esc` meaning cancel.
  The browser's own dialog cannot be styled, queues behind itself and cannot show the
  machine state, which is why the same app had two ways to ask one question.
- **HALT is a dialog.** The floating `#haltfab`, the Move page's HALT and the wizard
  footer control are removed; `#workdlg` is the only halt control, it opens by itself
  for Run/Homing and for every blocking operation (Return to WCS, trace, probe), names
  what is running, and never doubles with another dialog. `Hide` dismisses it until the
  machine is idle; a new operation re-opens it. Jog is excluded on purpose.
- **One clearance, and it is a floor.** `ensureClear()` keeps the head `PCB_RETRACT_MM`
  (2 mm) above the surface this side was probed on (live `WIZ.wosZ`, else the saved origin's
  machine Z) and does **nothing** when the head is already there. Machine coordinates,
  clamped to `home_z`, never `G90 G0 Z5` (with no work zero that is an absolute move to +5,
  i.e. through the top switch - the "zero and trace went all the way up" report).
  Nothing moves before a probe: no approach lift, no XY jog. A 5 mm "approach" lift was
  added on 12-05 and removed the same day - it made Probe Z probe from 5 mm too high and
  end in `ALARM:5` (no contact), and the heightmap step then lifted the head again on top
  of the probe's own retract.
- **Return to WCS** decides on a live poll instead of the cached one (a stale "Alarm" a
  moment after Unlock made it refuse), offers **Unlock ($X) and continue** in a real
  alarm, names the step that failed, retries the `/wcs.json` read for ~40 s and again
  after "Mount SD", and descends the last 5 mm with `G1 F200` (grbl ignores `F` on `G0`).
  The tile is dimmed but **clickable** with no stored origin: it explains and offers a
  retry or the wizard instead of silently ignoring taps (`pointer-events:none`).
- **Heightmap view**: matrix and 3D are in work coordinates (X right, +Y away, far row at
  the top) and the matrix is updated in place instead of cleared and rebuilt every poll.
- **Page consistency**: the Job page's Resume/Pause/Stop now use the same handlers as the
  Run card (`rt('7e')` stalls a pending tool change), the wizard's Resume tile opens the
  PCB wizard instead of the Files page, the Job tile shows the job on the main page, the
  `${ico('play')}` literal on the Job page is gone, and the help modal is a body child
  (inside a hidden page it could not render).

## On the SD card (2026-11-25)

- `/relay4/` is a real project folder from the FlatCAM helper:
  `top.nc` (384,116 B), `drills.nc` (6,529 B, 3 tools), `profile.nc`
  (6,117 B), `project.json`. Uploaded byte-exact; `verify.py` passes locally.
  It is the first folder the PCB wizard can be pointed at.
- New endpoint: `POST /api/files?path=/<dir>&dir=1` creates a folder
  (idempotent). No UI button yet.
- Older generations still on the card: `/pcb1`, `/proj1`, `/proj_test`, and a
  0-byte `/top.nc` + `/drills.nc` at the root - left untouched.

## Test tooling (browser)

Playwright + Chromium live outside the repo (`.tools/`, gitignored). To run the
checks against a board:

```sh
cd .tools/pwa-test && npm i playwright && npx playwright install chromium
PLAYWRIGHT_MODULE="$PWD/node_modules/playwright/index.mjs" \
PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
  node /workspace/scripts/test_pwa_install.mjs http://192.168.1.66
# screenshots (hash navigation only - never commands motion):
PLAYWRIGHT_MODULE=... PLAYWRIGHT_BROWSERS_PATH=... \
  node /workspace/scripts/capture_screens.mjs http://192.168.1.66
python3 /workspace/scripts/gen_screens_gallery.py   # rebuild docs/README.md
```

`PWA_EXECUTABLE=<path>` points the PWA test at another Chromium build (used to
verify Edge).

## Known issues / notes

- **Heightmap compensation is applied, with limits.** The plugin chains
  `grbl.mc_line` (enabled via `CUTTER_COMP_ENABLE`) and adds the interpolated
  surface offset to the Z of every G0/G1; the interpolation lives in
  `heightmap_math.c` and is host-tested (`tests/run_host_tests.sh`). Not
  compensated: arcs (G2/G3) and anything that bypasses `mc_line`. The map is
  discarded when the work zero changes (`on_wco_changed`) and must be re-probed
  after a flip, so a stale map cannot be used against a new setup. A tool
  change without re-zeroing Z invalidates the reference - the wizard's flip
  step forces a re-zero for that reason.
- **The map is published live while probing.** `GET /api/heightmap` returns the
  points measured so far and `null` for the cells the probe has not reached, so
  the matrix and the wizard's canvas fill in as the probe walks the grid
  (`heightmap_get_live()` + `heightmap_json()`). This is reporting only:
  `heightmap_get()`/`heightmap_offset()` still refuse anything but a complete map.

- `docs/screens/` screenshots are partly **stale** (some show old breadcrumbs,
  old diagram, old wizard buttons). Regenerate after flow validation.
- The service worker is network-first and pre-caches nothing, so the installed
  app is **not** offline-capable (blank page with the controller off).
- The manifest is static, so every board installs as the same `CNC 3018-PRO`.
- The main page shows "A = 250 default - not calibrated" on every boot even
  though the A axis is unused; the reminder only checks A's default value.
- `docs/README.md` still points at the old flat captures in `docs/`; the new
  set in `docs/screens/` is **not committed yet** - re-run
  `scripts/capture_screens.mjs` (hash navigation only, no motion) and
  `scripts/gen_screens_gallery.py` once the UI edits in progress settle.
- Job page is a placeholder: SD job streaming (P2) not implemented yet.
- Heightmap import/export and per-project persistence: not implemented.
- Wizard job flows (PCB/flatten/run) are not implemented; setup and calibration
  wizards are.
- `/api/fw/status` still reports the other slot's `esp_app_desc` version, which
  is baked at CMake configure time and therefore lags incremental builds (the
  firmware page can show an older version than the header stamp). `/api/info`
  was fixed to use `BUILD_*`; the running slot in `fw/status` should follow.
- `Na2l/3018-Pro` still has an older `dlc32max-ui` branch (backup only).

## Next steps

1. Re-capture screenshots into `docs/screens/` and regenerate `docs/README.md`
   with `scripts/gen_screens_gallery.py` (tooling is ready; wait for the UI
   edits in progress to land first).
2. P2: SD job streaming (start/pause/stop, progress), then wizard run flows.
3. Heightmap import/export + per-project persistence.
4. Fork `grblHAL/core` and `grblHAL/Plugin_networking`, apply `patches/*.patch`,
   open PRs; then drop `scripts/patch_submodules.py`.
5. Rotate the OTA password (it was exposed in an early commit, history was
   rewritten; rotation makes it moot).
