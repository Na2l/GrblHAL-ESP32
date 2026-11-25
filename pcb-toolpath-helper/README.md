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

Useful options: `--isolation-tool 0.2` (V-bit cut width at `--z-cut`),
`--passes 1`, `--overlap 20` (percent), `--z-cut -0.1`, `--drill-depth -1.7`,
`--cutout-tool 3.0`, `--feeds 400`, `--feed-z 90`, `--speed 10000`,
`--no-mirror-bottom`, `--mirror-drills`.

## Verified against

FlatCAM **Evo v1.09** (`flatcam:latest`), with the KiCad demo board
`ecc83-pp_v2` exported to Gerbers/Excellon:

| file | size | notes |
|---|---|---|
| `top.nc` | 47,892 B | isolation, 34 paths |
| `bottom.nc` | 69,393 B | mirrored about the outline |
| `drills.nc` | 5,308 B | 5 tools (T1,T2,T4,T5,T6), one `M6` each, markers emitted by FlatCAM |
| `profile.nc` | 9,169 B | cutout, extents outside the board by tool radius + margin |

`verify.py` reports `tool changes across the folder: 5` and exits 0.

## Gotchas (all found by running it)

- FlatCAM's Tcl shell **exits 0 even when a command fails** (`ERROR Report: ...`
  goes to the log). The helper therefore treats a missing `.nc` as failure and
  prints the tail of the FlatCAM log.
- `drillcncjob` takes `-feedrate_z`, not `-feedrate`, and `-spindlespeed` must
  be an **integer** (`10000`, not `10000.0`).
- `-combine` is boolean: `-combine 1`. `-overlap` is a percentage.
- `mirror bottom -axis X` flips **Y** coordinates about the outline bounding
  box (FlatCAM's axis naming), which is what the flip step expects.
- Docker is driven with `docker cp`, not bind mounts: a daemon that does not
  share this filesystem silently mounts an empty directory, which looks like
  "FlatCAM produced nothing".
- Copper on the bottom side is mirrored in X (the wizard expects the file in
  board coordinates; check the preview before running).
- FlatCAM defaults are conservative; tune `--isolation-tool` and the feeds for
  your machine before cutting.

## Tests

```sh
python3 test_helper.py
```

Covers the text-level parts (header words, Excellon tool parsing, drill
counting, marker fallback, `verify.py` verdicts). The FlatCAM run itself needs
FlatCAM/Docker and is exercised by the command above, not by unit tests.
