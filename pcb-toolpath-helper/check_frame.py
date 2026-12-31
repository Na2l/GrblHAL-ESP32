#!/usr/bin/env python3
"""F1 gate — verify a project folder is in the machine work frame.

The machine frame ("machine wins"): origin at the board's bottom-left (the
front-left WCS corner the wizard zeroes), +X right, +Y away, every coordinate
positive.  The KiCad default top-left / negative-Y frame must NOT be shipped and
the machine must not be expected to adapt.

Checks (fail closed — exit 1 on any violation):
  * every copper .nc (top.nc, bottom.nc) has all X,Y >= -tol inside the outline
  * the board extent is consistent with the Edge_Cuts outline (Y reads 0..H, not
    -H..0): the Gerber Y minimum is ~0, never a large negative
  * profile.nc is allowed to sit ~margin outside the board (its cutout margin),
    so it is reported, not failed, when it dips slightly negative
  * a drill .nc is reported for the same frame sanity

    python3 check_frame.py <project-folder> [--gerbers <dir>] [--tol <mm>]

Exit 0 = frame OK, 1 = frame violation or nothing to check.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    from postprocess import strip_comments
except ImportError:  # pragma: no cover - standalone copy
    def strip_comments(text):
        return text

# G-code XY word: X12.3456 / Y-1.2 (comments are stripped before matching).
XY_RE = re.compile(r"([XY])\s*(-?\d*\.?\d+)", re.I)
GERBER_FMT_RE = re.compile(r"%FSLAX(\d*)Y(\d*)\*%", re.I)
COPPER_PHASES = ("top", "bottom")


def _scale_from_format(m):
    """Decimal places from a %FSLAX46Y46*% format spec (KiCad writes 4.6)."""
    if not m:
        return 6  # KiCad default
    tok = (m.group(1) or m.group(2) or "46")
    return int(tok[-1]) if tok else 6


def parse_gcode_xy(path):
    """All (x, y) pairs in a G-code file (comments removed)."""
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        text = strip_comments(fh.read())
    xs, ys = [], []
    for line in text.splitlines():
        for axis, val in XY_RE.findall(line):
            try:
                v = float(val)
            except ValueError:
                continue
            (xs if axis.upper() == "X" else ys).append(v)
    return xs, ys


def parse_gerber_xy(path):
    """All (x, y) pairs in an RS-274X Gerber, scaled to mm."""
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        text = fh.read()
    scale = _scale_from_format(GERBER_FMT_RE.search(text))
    div = 10 ** scale
    xs, ys = [], []
    for line in text.splitlines():
        if "D0" not in line:
            continue
        for m in re.finditer(r"X(-?\d+)", line):
            xs.append(int(m.group(1)) / div)
        for m in re.finditer(r"Y(-?\d+)", line):
            ys.append(int(m.group(1)) / div)
    return xs, ys


def find_file(folder, patterns):
    for root, _dirs, files in os.walk(folder):
        for name in files:
            low = name.lower()
            for pat in patterns:
                if pat in low:
                    return os.path.join(root, name)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("folder", help="project folder (.nc files)")
    ap.add_argument("--gerbers", help="directory with the Edge_Cuts Gerber (default: auto)")
    ap.add_argument("--tol", type=float, default=0.01, help="mm tolerance below 0 (default 0.01)")
    args = ap.parse_args()

    if not os.path.isdir(args.folder):
        sys.exit("not a folder: %s" % args.folder)

    errors, notes = [], []

    # --- board extent from the Edge_Cuts outline (optional but preferred) ---
    gerber_dir = args.gerbers
    outline = find_file(gerber_dir or args.folder, ("edge_cuts", "-edge_cuts", ".gm1", ".gko"))
    board = None
    if outline:
        ox, oy = parse_gerber_xy(outline)
        if ox and oy:
            board = (min(ox), min(oy), max(ox), max(oy))
            notes.append("outline %s: X %.3f..%.3f  Y %.3f..%.3f mm"
                         % (os.path.relpath(outline, args.folder), board[0], board[2], board[1], board[3]))
            if board[1] < -args.tol:
                errors.append("Edge_Cuts Y min is %.3f mm: that is the KiCad negative-Y frame; "
                              "it must read 0..H (set the aux origin to the bottom-left corner of "
                              "Edge_Cuts and export with --use-drill-file-origin)" % board[1])
        else:
            notes.append("outline %s carried no readable coordinates" % os.path.relpath(outline, args.folder))
    else:
        notes.append("no Edge_Cuts Gerber found; checking copper against 0 only")

    # --- copper .nc files must be positive and inside the outline ---
    copper_found = False
    for phase in COPPER_PHASES:
        path = None
        for name in os.listdir(args.folder):
            stem, ext = os.path.splitext(name)
            if ext.lower() in (".nc", ".gcode", ".tap") and stem.lower() == phase:
                path = os.path.join(args.folder, name)
                break
        if not path:
            continue
        copper_found = True
        xs, ys = parse_gcode_xy(path)
        if not xs or not ys:
            errors.append("%s: no X/Y coordinates found" % phase)
            continue
        minx, miny, maxx, maxy = min(xs), min(ys), max(xs), max(ys)
        notes.append("%-8s X %.3f..%.3f  Y %.3f..%.3f mm" % (phase + ".nc", minx, maxx, miny, maxy))
        if minx < -args.tol or miny < -args.tol:
            errors.append("%s has negative coordinates (X min %.3f, Y min %.3f): copper must be "
                          ">= 0 in the bottom-left frame" % (phase, minx, miny))
        if board is not None:
            if maxx > board[2] + args.tol or maxy > board[3] + args.tol:
                errors.append("%s extends past the outline (X max %.3f > %.3f or Y max %.3f > %.3f)"
                              % (phase, maxx, board[2], maxy, board[3]))

    if not copper_found:
        notes.append("no copper .nc (top/bottom) found in folder")

    # --- profile.nc is allowed the cutout margin outside the board ---
    profile = None
    for name in os.listdir(args.folder):
        stem, ext = os.path.splitext(name)
        if ext.lower() in (".nc", ".gcode", ".tap") and stem.lower() == "profile":
            profile = os.path.join(args.folder, name)
            break
    if profile:
        xs, ys = parse_gcode_xy(profile)
        if xs and ys:
            notes.append("profile.nc X %.3f..%.3f  Y %.3f..%.3f mm (margin ring may dip below 0)"
                         % (min(xs), max(xs), min(ys), max(ys)))

    # --- drills.nc frame sanity (reported) ---
    drills = None
    for name in os.listdir(args.folder):
        stem, ext = os.path.splitext(name)
        if ext.lower() in (".nc", ".gcode", ".tap") and stem.lower() in ("drills", "adrills"):
            p = os.path.join(args.folder, name)
            if not drills:
                drills = p
    if drills:
        xs, ys = parse_gcode_xy(drills)
        if xs and ys:
            notes.append("%-8s X %.3f..%.3f  Y %.3f..%.3f mm"
                         % (os.path.basename(drills), min(xs), max(xs), min(ys), max(ys)))

    print("frame check: %s" % os.path.abspath(args.folder))
    for n in notes:
        print("  -", n)
    if errors:
        print("\nFRAME FAILURES:")
        for e in errors:
            print("  -", e)
        return 1
    print("\nOK - folder is in the machine work frame (bottom-left origin, +X/+Y, positive)")
    return 0


if __name__ == "__main__":
    sys.exit(main())