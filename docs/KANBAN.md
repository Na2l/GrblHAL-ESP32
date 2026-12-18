# Kanban

One board for the work this repo carries. Cards move left to right; a card says
what "done" means, so a card that is in **Done** can be checked against the code
and the tests rather than against someone's memory.

Columns: **Backlog** · **Doing** · **Review** · **Done**

Card fields: `id` · `title` · `owner` · `done when` · `evidence`.

---

## Backlog

| id | title | owner | done when |
|---|---|---|---|
| `sprinkler-history-backfill` | Sprinkler adviser: optional archive backfill | standard | `--since <date>` fills the lookback from `archive-api.open-meteo.com` when the forecast API's `past_days` is not deep enough; a test covers it |

## Doing

_(empty)_

## Review

_(empty)_

## Done

### `sprinkler-impl` — lawn sprinkler ON/OFF adviser
- **owner:** standard (delegated)
- **card:** `sprinkler/` — a Python app that reads Open-Meteo forecast + recent
  history and answers "run the sprinkler tonight, or not", with the reason.
- **done when:** one dependency-free command prints a decision with its
  numbers; the decision chain is fixed-precedence `R1..R7`
  (stale → cooldown → recent_rain → forecast_rain → wind → deficit_low →
  deficit_high); the water balance is `sum(Kc*ET0) - sum(effective rain)`;
  offline tests cover every rule and the CLI exit codes.
- **evidence:** `sprinkler/README.md`, `sprinkler/sprinkler.py`,
  `sprinkler/test_sprinkler.py` (run with `python3 -m unittest` in that dir).

### `ui-halt-dialog` — one HALT, as a dialog
- **owner:** lead
- **done when:** no page, header or footer shows a HALT button; the halt
  control lives in the halt dialog, which opens by itself for blocking
  operations (Return to WCS, trace, probes) and for Run/Homing, and never
  doubles with another dialog.
- **evidence:** `main/index.html` (`workSync`, `workShown`, `workHide`, `#workdlg`),
  `scripts/test_wizard_flow.mjs` (160/160, including the "exactly one HALT" and "does not
  stack on another dialog" checks).

### `ui-dialogs` — one dialog, never the browser's
- **owner:** lead
- **done when:** no `alert()`, `confirm()` or `prompt()` remains in the page;
  every message, confirmation and choice goes through the shared dialog.
- **evidence:** `main/index.html` (`dlgOpen` / `dlgAnswer` / `dialogAlert` /
  `dialogConfirm` / `dialogChoose`, `#dlg`), walkthrough checks - the suite installs a
  `page.on('dialog')` trap and fails if the browser is asked to show one.

### `ui-z-lifts` — no more Z driving to the top
- **owner:** lead
- **done when:** every "raise Z" is a machine-coordinate move clamped to the
  homed Z, never an absolute work `G0 Z5`, so an unset work zero cannot send
  the head to the top switch; "Zero XY & trace" and the heightmap step lift
  through the same helper; Probe Z0 lifts the one retract it promises.
- **evidence:** `main/index.html` (`raiseZ`), walkthrough checks that the trace's first
  move is a clamped `G53` move and that no absolute work `G0 Z` is ever sent.

### `ui-wcs-return` — Return to WCS after reset/unlock
- **owner:** lead
- **done when:** the tile stays clickable with no stored origin, reads the live
  state instead of a stale one, offers Unlock when it is in Alarm, and names
  the step that failed instead of doing nothing.
- **evidence:** `main/index.html` (`wcsGo`, `pollNow`, the `.tile.off` rule), walkthrough
  checks for the stale-Alarm, real-Alarm-with-Unlock and no-stored-origin cases.

### `bugfix-probe-frames` — one coordinate rule for the probe plugin
- **owner:** lead
- **done when:** every motion in `heightmap_plugin.c` goes through one helper that converts
  WORK -> MACHINE exactly once (`NAN` = keep an axis), `gc_state.position` is not used as a
  position source, the descent guard's floor comes from the latched `ref_z`, and
  `tests/test_heightmap_plugin_frames.c` passes with a **non-zero** work offset.
- **evidence:** [docs/FIXBUG.md](FIXBUG.md) (12 bugs, 8 fixed, 4 open), `/api/hmlog`.

### `ui-page-audit` — every page checked, no dead ends
- **owner:** lead
- **done when:** each route renders a real page with no JS error and no empty button; a
  route the UI names but does not have says so instead of silently landing on Home;
  the Job page and the Run card agree about which buttons are possible.
- **evidence:** headless walk of all 18 routes (`main`, `move`, `wizards`, `wizard-pcb`,
  `heightmap`, `files`, `motors`, `settings-machine`, `machine-setup`, `calibration`,
  `settings-view`, `console`, `settings`, `job`, `machine-menu`, `firmware`,
  `wizard-flat`, `wizard-simple`), plus the walkthrough checks for the Job page.

### `ui-heightmap-view` — heightmap orientation and repaint
- **owner:** lead
- **done when:** the matrix is drawn in work coordinates (X to the right, +Y
  away from the operator, so the top row is the far side), the wizard's live
  map uses the same orientation, and the grid is updated cell by cell instead
  of being cleared and rebuilt on every poll.
- **evidence:** `main/index.html` (`hmAt`, `hmRender`, `wizHmPaint`),
  `scripts/test_heightmap_live.mjs` (12 checks) and the walkthrough's matrix/canvas
  orientation checks.
