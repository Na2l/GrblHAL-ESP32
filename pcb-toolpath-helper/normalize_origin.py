#!/usr/bin/env python3
"""Set a board's drill/place (aux) origin and save a normalised copy.

KiCad plots Gerbers and drill files relative to the board's drill/place file
origin (the aux origin) when exported with --use-drill-file-origin (gerbers)
or --drill-origin plot (drill).  The machine frame needs that origin at the
bottom-left of Edge.Cuts; this script sets it programmatically, so any KiCad
board exports into the machine frame without manual GUI preparation.

Needs the KiCad python bindings — run it with KiCad's own interpreter (in the
pcb-toolpath image: /opt/kicad/usr/bin/python3.11):

    normalize_origin.py board.kicad_pcb --origin-x 25 --origin-y 89.5 \
        --out normalized.kicad_pcb

KiCad internal units are nanometres; origins are given in mm and converted
exactly (Gerber coordinates carry 1e-6 mm precision).
"""
import argparse
import sys


def origin_nm(x_mm, y_mm):
    """mm -> KiCad internal nanometres, exact at Gerber precision."""
    return (round(x_mm * 1e6), round(y_mm * 1e6))


def import_pcbnew():
    try:
        import pcbnew
        return pcbnew
    except ImportError:
        pass
    for path in ("/opt/kicad/usr/lib/python3/dist-packages",
                 "/opt/kicad/shared/lib/python3.11/dist-packages"):
        sys.path.insert(0, path)
    try:
        import pcbnew
        return pcbnew
    except ImportError:
        sys.exit("pcbnew python bindings not found - run with KiCad's own "
                 "python (inside the pcb-toolpath image: "
                 "/opt/kicad/usr/bin/python3.11)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("board", help="input .kicad_pcb")
    ap.add_argument("--origin-x", type=float, required=True,
                    help="new aux origin X in mm (KiCad file space)")
    ap.add_argument("--origin-y", type=float, required=True,
                    help="new aux origin Y in mm (KiCad file space)")
    ap.add_argument("--out", required=True, help="where to write the normalised board")
    args = ap.parse_args()

    p = import_pcbnew()
    board = p.LoadBoard(args.board)
    board.GetDesignSettings().SetAuxOrigin(p.VECTOR2I(*origin_nm(args.origin_x,
                                                                   args.origin_y)))
    # Refill every zone with the board's CURRENT rules before saving: the Gerber export
    # plots the stored fill and never refills, so a stale fill (e.g. made at 0.1255 mm
    # clearance, rules now 0.2) would ship gaps the cutter cannot enter - traces stay
    # joined to the pour and get no isolation path. The DRC then checks this same file.
    zones = board.Zones()
    if len(zones):
        p.ZONE_FILLER(board).Fill(zones)
    board.Save(args.out)
    print("zones refilled: %d" % len(zones))
    print("aux origin set to (%.6f, %.6f) mm -> %s"
          % (args.origin_x, args.origin_y, args.out))


if __name__ == "__main__":
    main()