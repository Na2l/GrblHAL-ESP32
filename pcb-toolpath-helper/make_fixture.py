#!/usr/bin/env python3
"""Create a minimal, DRC-clean KiCad project for studio end-to-end tests.

A 40 x 25 mm board: a closed Edge.Cuts rectangle, one net ("SIG") with two
vias and the track between them.  No zones, no annotations: KiCad DRC passes
clean (0 errors).

Machine frame: KiCad plots Gerbers with Y flipped, so the board is drawn in
the negative-Y region of KiCad's Y-down file space (the pcb-test-gen house
convention).  The export then lands at X 0..W, Y 0..H - the machine frame -
even without an aux origin (kicad-cli falls back to (0, 0)).

    python3 make_fixture.py <folder> [name]
"""
import json
import os
import sys
import uuid

from kiutils.board import Board, Net
from kiutils.items.brditems import Segment, Via
from kiutils.items.common import Position
from kiutils.items.gritems import GrLine

W, H = 40.0, 25.0          # board size (mm)
VIA_X = (10.0, 30.0)       # via positions on the track
VIA_Y = -12.5              # negative: machine frame after the Gerber Y flip
TRACE_W = 0.25


def make_board():
    board = Board().create_new()
    board.general.thickness = 1.6

    board.nets.append(Net(number=1, name="SIG"))

    # Edge.Cuts rectangle, closed: every segment shares its endpoints.
    corners = [(0.0, 0.0), (W, 0.0), (W, -H), (0.0, -H)]
    for i, (x1, y1) in enumerate(corners):
        x2, y2 = corners[(i + 1) % len(corners)]
        board.graphicItems.append(GrLine(
            start=Position(x1, y1), end=Position(x2, y2),
            layer="Edge.Cuts", width=0.05, tstamp=str(uuid.uuid4())))

    # Net 1: two vias plus the track that connects them (>= 2 mm from any
    # edge, so clearance-to-edge DRC checks pass with room to spare).
    for x in VIA_X:
        board.traceItems.append(Via(
            position=Position(x, VIA_Y), size=1.6, drill=0.8,
            layers=["F.Cu", "B.Cu"], net=1, tstamp=str(uuid.uuid4())))
    board.traceItems.append(Segment(
        start=Position(VIA_X[0], VIA_Y), end=Position(VIA_X[1], VIA_Y),
        width=TRACE_W, layer="F.Cu", net=1, tstamp=str(uuid.uuid4())))
    return board


def main():
    if len(sys.argv) < 2:
        sys.exit("usage: make_fixture.py <folder> [name]")
    folder = sys.argv[1]
    name = sys.argv[2] if len(sys.argv) > 2 else "studio-test"
    os.makedirs(folder, exist_ok=True)

    board = make_board()
    pcb = os.path.join(folder, name + ".kicad_pcb")
    board.to_file(pcb)

    pro = os.path.join(folder, name + ".kicad_pro")
    with open(pro, "w") as fh:
        json.dump({"meta": {"filename": name + ".kicad_pro", "version": 1},
                   "boards": [], "sheets": [],
                   "libraries": {"pinned_footprint_libs": [],
                                 "pinned_symbol_libs": []},
                   "text_variables": {}}, fh, indent=2)
    print("wrote", pcb, "and", pro)


if __name__ == "__main__":
    main()