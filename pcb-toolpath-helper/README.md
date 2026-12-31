# pcb-toolpath-helper

Turns a KiCad project (or PCB fabrication data: Gerbers, drill file, outline)
into the **project folder** consumed by the PCB wizard. In the container image
that includes KiCad headless, so a `.kicad_pcb` in is all it takes: DRC gate →
export → toolpath → verify.

The output contract is defined in [`docs/pcb-wizard.md`](../docs/pcb-wizard.md)
— read it first; this helper exists to satisfy it.

## What it does

1. Renders a FlatCAM **Tcl script** (`run_flatcam.tcl`) into the project folder
   and runs it headless (`flatcam.py --headless --shellfile=...`).
2. Produces the phase files: `top.nc` (copper isolation; on a one-sided board the
   layer that carries the tracks), `bottom.nc` (B_Cu, mirrored about X for the
   two-sided flip), `adrills.nc` (two-sided alignment pass, run before the flip),
   `drills.nc` (Excellon → drill job with tool changes) and `profile.nc`
   (Edge.Cuts → multidepth cutout).
3. Post-processes them ([`postprocess.py`](postprocess.py)): ensures `G21`/
   `G90`/`G94`, adds `(NumOfLines: N)` after the Y-range comment, and adds the
   SmartPCB tool-change markers **only if the CAM tool did not**. FlatCAM Evo's
   default Excellon preprocessor already emits
   `(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 10)`, so
   normally this step changes little.
4. Validates the folder with [`verify.py`](verify.py) — a fail-closed gate (frame,
   modes, markers, profile extents, path counts) — and exits non-zero on a failing
   folder, so it refuses to ship one.

## Conformance gates (F1–F10)

Beyond generation, the helper ships checkers that gate the pipeline (the contract
is [`docs/pcb-wizard.md`](../docs/pcb-wizard.md)):

- [`export_gerbers.py`](export_gerbers.py) — F1: export the KiCad board in the
  machine frame (aux origin at the bottom-left of `Edge_Cuts`,
  `--use-drill-file-origin`), then re-check the frame.
- [`check_frame.py`](check_frame.py) — F1: a finished folder is in the machine
  work frame (copper `X,Y >= 0`, outline `0..H`); fails closed.
- [`check_dfm.py`](check_dfm.py) — F9: the input board satisfies the milling
  rules (trace/clearance bands, min drill 0.8, annular 0.4, zone fill, mm
  `%FSLAX46Y46*%`); geometric DRC via `kicad-cli` with `--drc`.
- [`verify.py`](verify.py) — F10: the pre-upload validation gate.

```sh
python3 check_frame.py <folder>     # machine frame
python3 check_dfm.py <folder>       # input DFM (add --drc with KiCad)
python3 verify.py <folder>          # wizard-contract gate
python3 test_helper.py              # unit tests for all of the above
```

## Requirements

- Python 3.8+
- FlatCAM Evo, either installed locally or as the `flatcam:latest` image.
  FlatCAM is **not bundled** (GPLv3): it is called as an external tool.

## Usage

```sh
# local FlatCAM install
python3 flatcam_gen.py --top board-F_Cu.gbr --bottom board-B_Cu.gbr \
  --drill board.drl --outline board-Edge_Cuts.gbr --out ./projects/3018-board

# FlatCAM in Docker (files are copied in/out with docker cp)
python3 flatcam_gen.py ... --runner docker --docker flatcam:latest

# only render the Tcl script (no FlatCAM needed)
python3 flatcam_gen.py ... --dry-run

# validate an existing folder
python3 verify.py ./projects/3018-board
```

`--runner auto` (default) uses a local `flatcam` if found, else the Docker image
if present, else only writes the script and tells you how to run it.

## Self-contained image (PCB studio)

[Dockerfile](Dockerfile) builds `pcb-toolpath:latest` on top of `flatcam:latest`
and adds **KiCad headless** (the official 10.0.9 lite AppImage, extracted at
build time — `kicad-cli` on PATH, no GUI, no FUSE). Two modes:

**Project mode** — one mount: the project root at `/in`, then `-p`/`-o`.
Relative `-p`/`-o` resolve against `/in`, so `-o gerber` writes the wizard
folder *inside* the mounted project on the host. `-u "$(id -u):$(id -g)"`
runs it as you, so the output files are yours:

```sh
docker build -t pcb-toolpath:latest .

docker run --rm -u "$(id -u):$(id -g)" \
  -v /path/to/project:/in \
  pcb-toolpath:latest -p board.kicad_pro -o gerber
# -p: a .kicad_pcb, a .kicad_pro, or a folder holding exactly one board
#    (relative to /in);  -o: created relative to the project root
```

Pipeline, fail-closed at every step:

1. **DRC gate** — `kicad-cli pcb drc --format json --severity-all --refill-zones`.
   Any *error* violation aborts before anything is exported (warnings are
   reported but do not block).
2. **Machine frame** — the outline is probed in absolute coordinates, its
   bottom-left corner becomes the board's drill/place (aux) origin in a
   scratch copy of the board (`normalize_origin.py`, via KiCad's python —
   your file is never touched), and the Gerbers + drill are exported
   relative to that origin. Any board lands in the machine frame; no manual
   "set the aux origin" prep in the KiCad GUI. `check_frame.py` re-checks
   the result before anything is machined.
3. **Toolpath** — FlatCAM generates the wizard files; 1- vs 2-layer is
   auto-detected from the copper draw counts (`--single-sided` / `--two-sided`
   override, any other `flatcam_gen.py` flag passes through).
4. **Verify** — `verify.py` runs last; its exit code is the container's.

KiCad plots Gerbers with Y flipped; the normalisation above handles whatever
frame your board was drawn in (positive or negative coordinates, any origin).

**Gerber mode (legacy)** — pre-exported Gerbers go straight to FlatCAM:

```sh
docker run --rm -u "$(id -u):$(id -g)" -v gerbers:/in:ro -v outdir:/out pcb-toolpath:latest \
  --top /in/board-F_Cu.gtl --bottom /in/board-B_Cu.gbl \
  --drill /in/board.drl --outline /in/board-Edge_Cuts.gm1 --out /out
```

On daemons whose bind mounts do not share the filesystem (they appear empty),
drive either mode with `docker cp`:

```sh
./docker_run.sh pcb-toolpath:latest outdir \
  --top board-F_Cu.gtl --bottom board-B_Cu.gbl \
  --drill board.drl --outline board-Edge_Cuts.gm1
```

`docker_run.sh` moves files with `docker cp` instead and fails loudly if the
inputs did not arrive.

Verified 2026-12-26 end-to-end in the image (FlatCAM Evo v1.15 headless +
kicad-cli 10.0.9): the clean `pcb-studio-test` fixture ran project mode to
`STUDIO-RC=0` — DRC 0 errors, machine-frame export, `top.nc`/`bottom.nc`/
`adrills.nc`/`drills.nc` (one file, all drills grouped by tool — the wizard
stops at each change marker)/`profile.nc`, `verify.py` reporting
*OK - folder matches the PCB wizard contract*; `--single-sided` on the same
fixture emits only `top.nc` (+ drills/profile). The machine-frame
auto-normalisation was verified on a positive-coordinate board (aux origin
auto-set from the outline, RC=0) and the negative-coordinate house-convention
fixture (origin (0,0), RC=0). The single-sided
`XIAO_Relay4_THT_1L` fixture had verified earlier the same day via gerber
mode (one WARN: 3 drill tools — the wizard cannot re-probe mid-file; the
per-tool splits are the workaround).

Defaults follow the cutting rules in the FlatCAM notes: **V-bit tool shape**
(`--vbit-tip 0.1 --vbit-angle 30`) so FlatCAM derives the isolation width,
**`--passes 2`**, **`--overlap 22`** (percent), `--z-cut -0.1`,
`--drill-depth -1.7`, `--cutout-tool 3.0`, `--feeds 400`, `--feed-z 90`,
`--speed 10000`. Extras: `--no-mirror-bottom`, `--mirror-drills`, and
`--isolation-tool <dia>` to override the V-bit with a flat tool.

## Verified against

FlatCAM **Evo v1.09** (`flatcam:latest`), with the KiCad demo board
`ecc83-pp_v2` exported to Gerbers/Excellon:

| file | size | notes |
|---|---|---|
| `top.nc` | 94,902 B | 2 passes at 22 % overlap, 68 paths |
| `bottom.nc` | 131,702 B | mirrored about the outline |
| `drills.nc` | 5,308 B | 5 tools (T1,T2,T4,T5,T6), one `M6` each, markers emitted by FlatCAM |
| `profile.nc` | 9,169 B | cutout, extents outside the board by tool radius + margin |

`verify.py` reports `tool changes across the folder: 5` and exits 0.

## Gotchas (all found by running it)

- FlatCAM's Tcl shell **exits 0 even when a command fails** (`ERROR Report: ...`
  goes to the log). The helper therefore treats a missing `.nc` as failure and
  prints the tail of the FlatCAM log.
- `drillcncjob` takes `-feedrate_z`, not `-feedrate`, and `-spindlespeed` must
  be an **integer** (`10000`, not `10000.0`).
- `-combine` is boolean: `-combine 1`.
- **`-overlap` is a percentage of the tool diameter, 0–99.9999** — FlatCAM's own
  help says "for a 25% overlap use -overlap 25". A value of `0.04` therefore
  means 0.04 %, not 4 %: the passes end up one diameter apart and the isolation
  is worthless. The helper warns below 5.
- **V-bit width depends on depth**: `tip + 2·|z_cut|·tan(angle/2)`. A 30° bit
  with a 0.1 mm tip is 0.1536 mm wide at −0.1 mm but **0.1804 mm at −0.15 mm**,
  so a diameter computed for one depth is wrong for another. `isolate` gets the
  tool shape, and the `-dia` handed to `cncjob` is derived from the depth the
  job actually cuts (`vbit_diameter()` in flatcam_gen.py, covered by tests).
- `mirror bottom -axis X` flips **Y** coordinates about the outline bounding
  box (FlatCAM's axis naming), which is what the flip step expects.
- Docker is driven with `docker cp`, not bind mounts: a daemon that does not
  share this filesystem silently mounts an empty directory, which looks like
  "FlatCAM produced nothing".
- Copper on the bottom side is mirrored in X (the wizard expects the file in
  board coordinates; check the preview before running).
- **Single-sided boards are detected**: a layer that has less than a quarter of
  the other's draw commands is pads only, so the board is treated as one-sided and
  the layer with the tracks is machined as `top.nc` (no flip). `--two-sided`
  forces both sides, `--copper top|bottom` picks the layer by hand. This matters
  because the copper is not always on
  F_Cu - on a THT board the traces are on **B_Cu** and F_Cu holds only the pads,
  so isolating "top" produces a plot of loose pads and no tracks. The wrapper
  counts the draw commands in each layer, machines the one that actually has the
  artwork (override with `--copper top|bottom`) and writes it as `top.nc`, i.e.
  the side you machine first. Nothing is mirrored and the wizard asks for no
  flip.
- FlatCAM defaults are conservative; tune `--isolation-tool` and the feeds for
  your machine before cutting.

## Tests

```sh
python3 test_helper.py
```

Covers the text-level parts (header words, Excellon tool parsing, drill
counting, marker fallback, `verify.py` verdicts). The FlatCAM run itself needs
FlatCAM/Docker and is exercised by the command above, not by unit tests.
