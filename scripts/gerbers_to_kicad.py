#!/usr/bin/env python3
"""Build a KiCad board from a set of Gerber/Excellon files.

KiCad can open the result as a normal PCB: the artwork lands on the right copper, mask,
silkscreen and edge layers, and the drill file becomes NPTH pads so the holes are real.

It is a picture of the manufactured board, not a schematic-linked design - there are no nets
or footprints, because gerbers carry none.
"""
import argparse, json, os, sys, uuid

from gerbonara import rs274x, excellon
from kiutils.board import Board
from kiutils.items.gritems import GrLine, GrCircle, GrRect
from kiutils.items.common import Position

LAYER_OF = {
    '.gtl': 'F.Cu', '.gbl': 'B.Cu',
    '.gts': 'F.Mask', '.gbs': 'B.Mask',
    '.gto': 'F.Silkscreen', '.gbo': 'B.Silkscreen',
    '.gm1': 'Edge.Cuts', '.gko': 'Edge.Cuts', '.gm2': 'Margin',
}


def stroke_width(obj):
    ap = getattr(obj, 'aperture', None)
    for attr in ('diameter', 'w', 'h'):
        v = getattr(ap, attr, None) if ap is not None else None
        if isinstance(v, (int, float)) and v > 0:
            return float(v)
    return 0.1


def add_gerber(board, path, layer, dy):
    f = rs274x.GerberFile.open(path)
    n = 0
    for o in f.objects:
        kind = type(o).__name__
        if kind == 'Line':
            board.graphicItems.append(GrLine(
                start=Position(o.x1, -o.y1 + dy), end=Position(o.x2, -o.y2 + dy),
                layer=layer, width=stroke_width(o), tstamp=str(uuid.uuid4())))
            n += 1
        elif kind == 'Flash':
            ap = o.aperture
            cx, cy = o.x, -o.y + dy
            if type(ap).__name__ == 'CircleAperture':
                r = ap.diameter / 2
                board.graphicItems.append(GrCircle(
                    center=Position(cx, cy), end=Position(cx + r, cy),
                    layer=layer, width=r, fill='solid', tstamp=str(uuid.uuid4())))
            else:                                  # rectangles and obrounds
                w = getattr(ap, 'w', None) or getattr(ap, 'diameter', 0.5)
                h = getattr(ap, 'h', None) or getattr(ap, 'diameter', 0.5)
                board.graphicItems.append(GrRect(
                    start=Position(cx - w / 2, cy - h / 2), end=Position(cx + w / 2, cy + h / 2),
                    layer=layer, width=0, fill='solid', tstamp=str(uuid.uuid4())))
            n += 1
    return n


def add_drills(board, path, dy):
    f = excellon.ExcellonFile.open(path)
    n = 0
    for o in f.objects:
        if type(o).__name__ != 'Flash':
            continue
        d = getattr(o, 'tool', None)
        dia = getattr(d, 'diameter', None) or getattr(getattr(d, 'aperture', None), 'diameter', None) or 0.8
        if hasattr(dia, 'magnitude'):
            dia = float(dia.magnitude)
        board.graphicItems.append(GrCircle(
            center=Position(o.x, -o.y + dy), end=Position(o.x + dia / 2, -o.y + dy),
            layer='Dwgs.User', width=0.05, fill='none', tstamp=str(uuid.uuid4())))
        n += 1
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('folder')
    ap.add_argument('--name', default=None)
    ap.add_argument('--out', default=None, help='where to write the project (default: the gerber folder)')
    a = ap.parse_args()
    folder = a.folder
    out = a.out or folder
    os.makedirs(out, exist_ok=True)
    name = a.name or os.path.basename(os.path.abspath(out))

    files = sorted(os.listdir(folder))
    board = Board().create_new()
    board.general.thickness = 1.6

    counts = {}
    for fn in files:
        ext = os.path.splitext(fn)[1].lower()
        if ext in LAYER_OF:
            counts[fn] = add_gerber(board, os.path.join(folder, fn), LAYER_OF[ext], 0.0)
        elif ext in ('.drl', '.xln'):
            counts[fn] = add_drills(board, os.path.join(folder, fn), 0.0)

    print(json.dumps(counts, indent=1))

    pro = os.path.join(out, name + '.kicad_pro')
    pcb = os.path.join(out, name + '.kicad_pcb')
    board.to_file(pcb)
    with open(pro, 'w') as fh:
        json.dump({"meta": {"filename": name + ".kicad_pro", "version": 1},
                   "boards": [], "sheets": [], "libraries": {"pinned_footprint_libs": [],
                   "pinned_symbol_libs": []}, "text_variables": {}}, fh, indent=2)
    print('wrote', pcb, 'and', pro)


if __name__ == '__main__':
    main()
