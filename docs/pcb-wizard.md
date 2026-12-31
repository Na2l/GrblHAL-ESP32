# PCB wizard — project folder contract

This is the interface between the **toolpath helper** (`pcb-toolpath-helper/`,
runs on a PC with FlatCAM) and the **PCB wizard** in the web UI (runs on the
controller). The wizard does not generate G-code; it consumes a project folder
that matches this contract.

## Machine work frame (F1)

The machine wins: toolpaths are emitted in the **machine's work frame** — origin
at the board's **bottom-left** (the front-left WCS corner the wizard zeroes),
**+X right, +Y away, every coordinate positive**. KiCad's default top-left /
negative-Y frame is **not** shipped, and the machine is not expected to adapt.

To land in that frame, the KiCad board's drill/place (**aux**) origin is set to
the bottom-left corner of `Edge_Cuts`, and **every** layer (copper, `Edge_Cuts`,
Excellon) is exported with that origin:

```sh
# on a KiCad machine — plots copper + outline + drill from the one bottom-left origin
python3 pcb-toolpath-helper/export_gerbers.py board.kicad_pcb --out gerbers/
```

`pcb-toolpath-helper/check_frame.py <folder>` verifies a finished folder is in the
frame (copper `X,Y >= 0`, outline reads `0..H`, not `-H..0`) and fails closed.

## Creating the folder

The project folder is created through the UI's file API (the FAT layer cannot
create a directory implicitly from a file path):

```sh
curl -X POST "http://<ip>/api/files?path=/relay4&dir=1"     # idempotent
curl --data-binary @top.nc "http://<ip>/api/files?path=/relay4/top.nc"
```

`/api/files?path=/<dir>&dir=1` answers `{"ok":true}` for a new folder *and* for
one that already exists.

## Folder layout

The project folder lives on the controller's SD card (`/sdcard/<project>/`).
Phase files are read in this fixed order: **top → flip → bottom → drills → profile**.

```
<project>/
  top.nc        top copper isolation (required)
  flip.nc       optional: board flip / registration moves
  bottom.nc     bottom copper isolation (mirrored in X)
  adrills.nc    two-sided alignment drills, run before the flip (extra: the wizard
                ignores it as a phase - its Alignment page is not implemented yet)
  drills.nc     all drills, grouped by tool (required for drilling jobs)
  profile.nc    board outline / cutout (required for profile jobs)
  project.json  optional metadata (name, material, tool table)
```

Rules:

- Extensions: `.nc` is canonical; `.gcode` / `.tap` are accepted as aliases.
- Units: **mm**, `G21` present in the header.
- Distance mode: absolute `G90`.
- Feed mode: `G94` (units/min).
- Coordinates are relative to the work origin touched at wizard step 2;
  Z=0 is the probed surface (heightmap compensation applied by the controller).
- File names are case-insensitive; the phase list is fixed, extra files are ignored
  (`run_flatcam.tcl` from the helper is one of those).

## Tool-change markers (SmartPCB)

The wizard builds its tool-change dialogs from the G-code. A tool change is a
`T<n>` / `M6` followed by a comment in this exact form:

```
(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 64)
```

- `Dia` is the tool diameter in **mm** (used for the dialog title).
- `Total`/`tool` is informational (drill count for that tool).
- Files without markers still run; the wizard then asks for a manual tool change.

FlatCAM Evo's default Excellon preprocessor already emits exactly this line, so
a job produced with `pcb-toolpath-helper/` normally carries the markers without
extra work; `postprocess.py` only adds them when a CAM tool did not.

## Range and line-count comments (F8)

Each `.nc` carries, after its header:

```
(X range:    1.6500 ...   76.3500  mm)
(Y range:    1.6500 ...   68.3500  mm)
(NumOfLines: 1370)
```

The firmware reads the X/Y ranges to size the heightmap grid and jog limits, and
`NumOfLines` for the progress display. The ranges are in the bottom-left positive
frame (F1), so the heightmap grid matches the copper. FlatCAM emits the ranges;
`postprocess.py` adds `NumOfLines`.

## Validation (wizard step 1) and the pre-upload gate (F10)

When the folder is selected the wizard:

1. Lists the phase files it found and flags missing required phases.
2. Rejects files that are empty or not plain text.
3. Warns if `G21`/`G90` are missing.
4. Reports the total number of tool changes parsed from the markers, and flags a
   multi-tool file (the wizard cannot re-probe mid-file).

The same checks — plus a **fail-closed** machine-frame check (copper `X,Y >= 0`),
profile extents, path counts and mirrored ranges — live in
`pcb-toolpath-helper/verify.py`. `flatcam_gen.py` runs it last and exits non-zero
on a failing folder, so the helper **refuses to ship** one. Two companion gates
run before FlatCAM ever sees the board:

- `pcb-toolpath-helper/check_frame.py <folder>` — the folder is in the machine
  work frame (F1).
- `pcb-toolpath-helper/check_dfm.py <folder>` — the input board satisfies the
  milling rules (F9: trace/clearance bands, min drill 0.8, annular 0.4, zone
  fill, mm `%FSLAX46Y46*%`); geometric DRC via `kicad-cli` with `--drc`.

## Example

```
3018-board/
  top.nc        12,345 bytes
  bottom.nc      9,876 bytes
  drills.nc      3,210 bytes   (+ 2 tool markers)
  profile.nc     1,234 bytes
```
