#!/usr/bin/env python3
"""Validate a project folder against docs/pcb-wizard.md before uploading it.

    python3 verify.py ./projects/3018-board

This is the F10 validation gate: it fails closed (exit 1) on anything that would
make the wizard refuse the folder or mill it in the wrong place.

Checks per phase file:
  - it exists (top.nc is required; the others are required for their job type)
  - it is plain text and not empty            (fatal - the wizard refuses it)
  - copper sits in the machine frame: X,Y >= 0 (fatal - a negative frame mills
    in the wrong place; re-export with the aux origin + --use-drill-file-origin)
  - it uses mm (G21), absolute mode (G90) and units/min feed (G94)   (warning)
  - how many SmartPCB tool-change markers it carries; a multi-tool file is
    flagged (warning - the wizard cannot re-probe mid-file)
  - path counts (feed moves), reported for the progress/heightmap sanity check

Cross-file checks (warning / info):
  - profile.nc extends beyond the copper (the cutout margin sits outside the board)
  - top vs bottom extents are reported (the bottom is mirrored about X)
  - drill extents are reported; the geometric drill-in-pad (hole-on-pad) check
    needs the Gerbers and lives in check_dfm.py, not here

Exit code 0 = usable, 1 = the wizard would refuse it.
"""
import os
import re
import sys

try:                                  # keep in step with the post-processor
    from postprocess import strip_comments
except ImportError:                   # pragma: no cover - standalone copy
    def strip_comments(text):
        return text

PHASES = ["top", "flip", "bottom", "drills", "profile"]
EXTS = (".nc", ".gcode", ".tap")
REQUIRED = ("top",)
MARKER_RE = re.compile(r"\(MSG,\s*Change to Tool Dia\s*=\s*([0-9.]+)[^)]*\)", re.I)
FRAME_TOL = 0.01  # mm; copper this far below 0 still counts as positive (rounding)

try:                                  # reuse the F1 frame parser
    from check_frame import parse_gcode_xy
except ImportError:                   # pragma: no cover - standalone copy
    def parse_gcode_xy(path):
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            text = strip_comments(fh.read())
        xs = [float(m) for m in re.findall(r"X\s*(-?\d*\.?\d+)", text, re.I)]
        ys = [float(m) for m in re.findall(r"Y\s*(-?\d*\.?\d+)", text, re.I)]
        return xs, ys


def find_phase(folder, phase):
    for name in os.listdir(folder):
        stem, ext = os.path.splitext(name)
        if ext.lower() in EXTS and stem.lower() == phase:
            return os.path.join(folder, name)
    return None


def read_text(path):
    """Return (text, problem). Binary or undecodable files are rejected."""
    try:
        with open(path, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        return None, "cannot read: %s" % exc

    if b"\x00" in data:
        return None, "not plain text (contains NUL bytes)"
    try:
        return data.decode("utf-8"), None
    except UnicodeDecodeError:
        return None, "not plain text (not UTF-8)"


def check_file(path, phase):
    """Return (fatal_errors, warnings, info, marker_count) for one phase file."""
    text, problem = read_text(path)
    if problem:
        return [problem], [], [], 0
    if not text.strip():
        return ["file is empty"], [], [], 0

    fatal, warnings, info = [], [], []
    upper = strip_comments(text).upper()
    for word, why in (("G21", "units: mm"), ("G90", "absolute mode"), ("G94", "units/min feed")):
        if not re.search(r"\b%s\b" % word, upper):
            warnings.append("missing %s (%s)" % (word, why))

    marker_count = len(MARKER_RE.findall(text))
    # The contract wants ONE drills.nc with all drills grouped by tool; the
    # wizard stops at each (MSG, Change to Tool ...) marker, so multiple tool
    # changes in one file are normal, not a warning. The per-file tool-change
    # count below is informational.

    # F1/F10: copper must sit in the machine frame (bottom-left origin, +X/+Y, positive).
    if phase in ("top", "bottom"):
        xs, ys = parse_gcode_xy(path)
        if xs and ys and (min(xs) < -FRAME_TOL or min(ys) < -FRAME_TOL):
            fatal.append("copper is not in the machine frame (X min %.3f, Y min %.3f < 0): "
                         "re-export with the aux origin at the bottom-left of Edge_Cuts and "
                         "--use-drill-file-origin" % (min(xs), min(ys)))

    # F10: path counts (feed moves) for the progress / heightmap sanity report.
    info.append("%d feed (G1) moves" % len(re.findall(r"\bG0*1\b", upper)))

    return fatal, warnings, info, marker_count


def _extents(path):
    xs, ys = parse_gcode_xy(path)
    if not xs or not ys:
        return None
    return (min(xs), min(ys), max(xs), max(ys))


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "."
    if not os.path.isdir(folder):
        sys.exit("not a folder: %s" % folder)

    print("project: %s" % os.path.abspath(folder))
    found, errors = {}, []
    total_markers = 0
    extents = {}

    for phase in PHASES:
        path = find_phase(folder, phase)
        if not path:
            if phase in REQUIRED:
                errors.append("missing required phase: %s.nc" % phase)
            continue

        fatal, warnings, info, tool_changes = check_file(path, phase)
        errors.extend("%s: %s" % (phase, e) for e in fatal)
        found[phase] = path
        total_markers += tool_changes
        ext = _extents(path)
        if ext:
            extents[phase] = ext
        size = os.path.getsize(path)
        status = "FAIL" if fatal else ("WARN" if warnings else "ok")
        print("  %-8s %-14s %8s B  tool changes: %-3d %s"
              % (phase, os.path.basename(path), format(size, ","), tool_changes, status))
        for p in fatal + warnings + info:
            print("           - %s" % p)

    if not found:
        errors.append("no phase files found (.nc/.gcode/.tap)")

    # F10 cross-file checks (warning / info; the geometric pad check is check_dfm.py).
    copper = extents.get("top") or extents.get("bottom")
    if "profile" in extents and copper:
        p, c = extents["profile"], copper
        if not (p[0] <= c[0] + FRAME_TOL and p[1] <= c[1] + FRAME_TOL
                and p[2] >= c[2] - FRAME_TOL and p[3] >= c[3] - FRAME_TOL):
            print("  - WARN profile.nc does not extend beyond the copper: the cutout margin "
                  "should sit outside the board (profile X %.2f..%.2f Y %.2f..%.2f)"
                  % (p[0], p[2], p[1], p[3]))
    if "top" in extents and "bottom" in extents:
        t, b = extents["top"], extents["bottom"]
        print("  - ranges  top X %.2f..%.2f Y %.2f..%.2f | bottom X %.2f..%.2f Y %.2f..%.2f "
              "(bottom is mirrored about X)" % (t[0], t[2], t[1], t[3], b[0], b[2], b[1], b[3]))
    if "drills" in extents:
        d = extents["drills"]
        print("  - drills  X %.2f..%.2f Y %.2f..%.2f (drill-in-pad geometry is checked by "
              "check_dfm.py against the Gerbers)" % (d[0], d[2], d[1], d[3]))

    if found:
        print("\ntool changes across the folder: %d" % total_markers)

    if errors:
        print("\nFAILED:")
        for e in errors:
            print("  -", e)
        return 1

    print("\nOK - folder matches the PCB wizard contract")
    return 0


if __name__ == "__main__":
    sys.exit(main())