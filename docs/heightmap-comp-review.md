# Heightmap Z-compensation: uneven cut depth — code review request

Plain-English brief for a second reviewer. No hypotheses dressed as facts; verified
things and unverified things are separated.

## What the system is

ESP32-S3 CNC controller (grblHAL fork, MKS DLC32 MAX board) that mills PCBs.

- The PCB wizard probes the board surface on a grid (6×6 or 5×5 points, ~12–17 mm
  spacing) into a "heightmap": machine Z per grid cell, stored as deviations from a
  reference touch (`ref_z`).
- During a cut, every G0/G1 move passes through a hook, `hm_mc_line`, that adds
  `offset = surface(wx,wy) − ref_z` to the machine Z target, so the tool follows the
  board's tilt instead of cutting flat.
- A job verdict line reports moves compensated, moves skipped, and the offset range.

## Code under review

| File | What |
|---|---|
| `main/heightmap_plugin.c` | `hm_mc_line` (~L479) the hook; `hm_install_hook` (~L538); `hm_start_probe` (~L660) probe run; `hm_probe_z` (~L305) single probe |
| `main/heightmap.c` | `heightmap_add_point`, `heightmap_offset`, `heightmap_surface_z` |
| `main/heightmap_math.c` | `hm_interp` (bilinear + 1-cell extrapolation), `hm_offset`, `hm_comp_decide` |
| `main/CMakeLists.txt` | L316 `CUTTER_COMP_ENABLE=1` — the switch that routes G0/G1 through `grbl.mc_line` |
| `main/grbl/gcode.c` | L786 assigns the default `mc_line` under the same switch |
| `main/lg_cfg.c`, `main/lg_ring.c` | logger module/level gating (relevant: audit was silently dropped) |

## Symptom

Milled boards show **patchy** cut depth: some traces too shallow (bit barely touches),
some too deep, some perfect. Perfect islands sit inside wrong zones. Observed on two
boards (`relay4`, `garage-doors`), with operator-annotated photos.

### Screen captures

UI heightmap view over the copper (wizard board view, map on): the grid values are the
map the compensation applied; the operator's red arrows mark the shallow zone at the
bottom edge.

![UI heightmap overlay over the copper](img/ui-heightmap-overlay.png)

The milled board after the cut, operator-annotated: **red = too shallow**, **green =
perfect**, **blue = too deep**. Note the perfect islands inside the wrong zones.

![Milled PCB with shallow/deep cuts annotated](img/pcb-shallow-cuts.png)

## Verified, with evidence

1. **Map was fresh.** `HM: ready n=6 cks=0x8be1f7cd` is one log line before
   `JOB start /garage-doors/top.nc … map ready`.
2. **Probe frame == job frame.** Probe point 36/36: machine (−132.851, −65.570) minus
   work (76.15, 62.43) = (−209.001, −128.000) = the job's WCO exactly.
3. **Hook ran, nothing skipped.** Verdict: `compensation on 8939 moves, 0 skipped,
   -0.2360..0.0199 mm`.
4. **Single compensation path.** Install is guarded (`if(grbl.mc_line != hm_mc_line)`);
   `gcode.c:786` assigns the default line, not a second compensation; CMakeLists comment
   documents the single route.
5. **Board was flat and fixed.** Operator: board taped with double-sided tape onto a
   pre-flattened waste board; no mid-job slip claimed.
6. **Perfect islands exist** ⇒ the hook works in those zones ⇒ no global sign/axis bug.
7. **The map is smooth except two cells** (second-difference outliers):
   - (46.4, 1.6) = +0.031 while neighbours are −0.055 and +0.022
   - (61.3, 16.4) = +0.042 while all four neighbours are +0.016…+0.034

## NOT verified

- **Per-move applied offsets in the field.** The audit line
  (`LG_I(LG_MOD_COMP, "comp z: wx=… wy=… off=… mz=…")`) was dropped on every boot
  because the logger's default level is warn and the audit is info. Enabled at runtime
  on 2026-12-27 via `POST /api/log {"id":"comp","on":1,"lvl":3}` (persisted to
  `/cfg/log.json`). **The next cut will log them.** This is the missing instrument.
- **Whether map values equal the physical copper at those cells** (probe contact
  quality). Untestable on an already-milled board.

## Hypotheses considered, and why each died

| Hypothesis | Status | Why |
|---|---|---|
| Mirrored map | rejected | Photo orientation == WCS axes; frame match above; a mirror swaps zones, cannot make perfect islands |
| Doubled offset (double hook wrap) | no mechanism | Install guard + single route; would give smooth axis error, not perfect islands |
| Board slip / warp mid-job | rejected | Operator: taped to flattened waste board |
| Global sign/axis/index bug | rejected | Perfect islands inside wrong zones |
| **Live: a few bad probe touches baked wrong heights into specific cells; tool faithfully follows wrong numbers** | unconfirmed | Spike cells above are the fingerprint; patchiness matches; needs the audit + a triple-touch probe to confirm |

## Questions for the reviewer

1. In `hm_mc_line` / `heightmap_offset` / `hm_interp` / `hm_offset`: any path that
   applies the offset twice, mirrors it, looks up the wrong cell (index order is ix-major
   with stride `HEIGHTMAP_MAX_GRID`), or mixes work vs machine coordinates?
2. Can any move bypass the hook or pass it twice (`mc_arc`, parking motions, seq runner)?
3. Can the hook's lookup frame diverge from the probe frame mid-job (WCO change during
   a job, G92, tool-length offset)?
4. In the probe path (`hm_start_probe`, `hm_probe_z`): any way a touch records the wrong
   machine Z (position sync, steps_per_mm, probe debounce)?
5. Logger: confirm `LG_MOD_COMP` info gating, and that the runtime enable captures all
   comp lines including skips.

## Current machine state

Firmware = local build on top of `f4a4d56` (dirty). Machine idle, homed. Live map is
RAM-only; per-project SD copy at `/<project>/heightmap.map`; audit enabled at runtime.

## Planned fix (pending review)

Triple-touch per grid point, keep the median; reject any touch that spikes against its
neighbours and re-probe it. Optional pre-cut datum check: probe one known point at job
start, abort if it differs from the map by more than ~0.05 mm.