# pcb-toolpath-helper

Turns PCB fabrication data (Gerbers, drill file, outline) into the **project
folder** consumed by the PCB wizard.

The output contract is defined in [`docs/pcb-wizard.md`](../docs/pcb-wizard.md)
— read it first; this helper exists to satisfy it.

## What it does

1. Renders a FlatCAM **Tcl script** (`run_flatcam.tcl`) into the project folder
   and runs it headless (`flatcam.py --headless --shellfile=...`).
2. Produces the four phase files: `top.nc` (F_Cu isolation), `bottom.nc`
   (B_Cu, mirrored about the outline), `drills.nc` (Excellon → drill job with
   tool changes) and `profile.nc` (Edge.Cuts → cutout).
3. Post-processes them ([`postprocess.py`](postprocess.py)): ensures `G21`/
   `G90`/`G94`, and adds the SmartPCB tool-change markers **only if the CAM
   tool did not**. FlatCAM Evo's default Excellon preprocessor already emits
   `(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 10)`, so
   normally this step changes nothing.
4. Validates the folder with [`verify.py`](verify.py).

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
