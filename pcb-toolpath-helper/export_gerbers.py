#!/usr/bin/env python3
"""F1 — export a KiCad board to Gerbers + Excellon in the machine work frame.

The machine frame ("machine wins"): origin at the board's bottom-left (the
front-left WCS corner the wizard zeroes), +X right, +Y away, all coordinates
positive.  KiCad's default top-left / negative-Y frame must NOT be shipped.

Two things make the export land in that frame:

  1. The board's drill/place (aux) origin is set to the bottom-left corner of
     Edge_Cuts.  In KiCad: PCB editor -> "Origin/Place File" is not it; use
     the Aux Origin tool (or Board Settings -> the origin), snapping to the
     bottom-left vertex of the Edge.Cuts outline.  A board exported from
     ``gerbers_to_kicad.py`` or a fresh layout may default to top-left.

  2. Every layer is exported with that origin via ``--use-drill-file-origin``
     (copper, Edge_Cuts and the Excellon drill file all share one origin), so
     the plotted coordinates are measured from the bottom-left corner and Y runs
     0..H instead of -H..0.

This script wraps ``kicad-cli`` for that.  It needs a KiCad install (the CI/agent
container here has none), so use ``--dry-run`` to inspect the commands, or run it
on a machine with ``kicad-cli`` on PATH.  After a real export it re-runs
``check_frame.py`` so a wrong frame fails the build instead of shipping.

    python3 export_gerbers.py board.kicad_pcb --out gerbers/ --dry-run
    python3 export_gerbers.py board.kicad_pcb --out gerbers/
"""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

# Layers the machine frame must cover: copper, the outline, and (via the drill
# export) the Excellon file.  Edge_Cuts is the profile the wizard cuts.
GERBER_LAYERS = "F.Cu,B.Cu,Edge.Cuts"

# The origin flag the requirements name.  kicad-cli option names drift between
# releases; override with --origin-flag if your build spells it differently.
DEFAULT_ORIGIN_FLAG = "--use-drill-file-origin"

# KiCad 10 renamed the drill export's origin flag to --drill-origin
# {absolute,plot}.  "plot" plots relative to the board's drill/place (aux)
# origin when one is set, and is identical to "absolute" when none is - so
# the studio's normalised boards and unprepared boards both export in the
# machine frame.
DRILL_ORIGIN = "plot"


def _cli_help(*args):
    """stdout of `kicad-cli <args> --help`, or "" when kicad-cli is absent."""
    try:
        proc = subprocess.run(["kicad-cli"] + list(args) + ["--help"],
                              capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return ""
    return proc.stdout if proc.returncode == 0 else ""


def gerber_subcommand():
    """"gerbers" on KiCad 10+, "gerber" on 7-9."""
    if _cli_help("pcb", "export", "gerbers"):
        return "gerbers"
    return "gerber"


def drill_origin_args():
    """The origin flag for the drill export, per the installed kicad-cli."""
    if "--drill-origin" in _cli_help("pcb", "export", "drill"):
        return ["--drill-origin", DRILL_ORIGIN]
    return [DEFAULT_ORIGIN_FLAG]


def build_commands(board, out_dir, origin_flag=None, layers=GERBER_LAYERS):
    """The kicad-cli commands that export in the machine frame."""
    os.makedirs(out_dir, exist_ok=True)
    if origin_flag is None:
        origin_flag = DEFAULT_ORIGIN_FLAG
    return [
        ["kicad-cli", "pcb", "export", gerber_subcommand(),
         "--output", out_dir, "--layers", layers, origin_flag, board],
        ["kicad-cli", "pcb", "export", "drill",
         "--output", out_dir] + drill_origin_args() + [board],
    ]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("board", help="KiCad board (.kicad_pcb)")
    ap.add_argument("--out", required=True, help="output folder for Gerbers + Excellon")
    ap.add_argument("--layers", default=GERBER_LAYERS, help="copper/outline layers to plot")
    ap.add_argument("--origin-flag", default=DEFAULT_ORIGIN_FLAG,
                    help="kicad-cli origin flag (default %s)" % DEFAULT_ORIGIN_FLAG)
    ap.add_argument("--dry-run", action="store_true", help="print the commands and stop")
    ap.add_argument("--no-verify", action="store_true", help="skip the post-export frame check")
    args = ap.parse_args()

    if not os.path.isfile(args.board):
        sys.exit("not a board file: %s" % args.board)

    cmds = build_commands(args.board, args.out, args.origin_flag, args.layers)
    for c in cmds:
        print(" ".join(c))

    if args.dry_run:
        print("\n(dry run: nothing executed. Set the board's aux origin to the bottom-left "
              "corner of Edge_Cuts, then run this for real on a KiCad machine.)")
        return 0

    if shutil.which("kicad-cli") is None:
        sys.exit("kicad-cli not found on PATH: run this on a machine with KiCad installed, "
                 "or use --dry-run to inspect the commands")

    for c in cmds:
        print("running:", " ".join(c))
        r = subprocess.run(c)
        if r.returncode != 0:
            sys.exit("export step failed: %s" % " ".join(c))

    if not args.no_verify:
        checker = os.path.join(HERE, "check_frame.py")
        print("\nverifying the exported frame ...")
        r = subprocess.run([sys.executable, checker, args.out])
        if r.returncode != 0:
            sys.exit("exported folder is NOT in the machine frame (see check_frame.py above)")
        print("frame verified.")
    return 0


if __name__ == "__main__":
    sys.exit(main())