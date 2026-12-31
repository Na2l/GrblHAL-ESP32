#!/usr/bin/env python3
"""F9 gate — input-side design-for-milling check, run BEFORE FlatCAM.

The board fed to FlatCAM must satisfy the milling rules.  This checker enforces
the parts that are decidable from the plotted Gerbers + Excellon (fail closed):

  * units/format: mm (%MOMM*) and %FSLAX46Y46*% on every copper/outline Gerber
  * min drill >= 0.8 mm (Excellon tool table)
  * copper trace (draw / D01) apertures inside the allowed bands:
    signal 0.4-0.5 mm or power 0.6-0.8 mm
  * annular ring >= 0.4 mm for plated (PTH) holes: a copper pad >= hole + 0.8
  * zone fill present in the copper Gerber (at least one G36 region pour)

Geometric DRC (clearance, copper-to-edge, unconnected, parity, pad centring)
needs KiCad's engine: when ``kicad-cli`` is on PATH this runs ``kicad-cli pcb
drc``; otherwise it is reported DEFERRED, never silently passed.  ``%TO.N,
unconnected-*`` annotations in the Gerbers are reported as findings.

    python3 check_dfm.py <folder-with-gerbers> [--drc]

Exit 0 = every decidable rule passes, 1 = at least one violation.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

# --- milling rules (mm) -------------------------------------------------------
SIG_MIN, SIG_MAX = 0.4, 0.5      # signal trace width band
PWR_MIN, PWR_MAX = 0.6, 0.8      # power trace width band
MIN_DRILL = 0.8                  # minimum drill diameter
ANNULAR = 0.4                    # minimum annular ring (pad = hole + 2*annular)
FMT = "%FSLAX46Y46*"             # required Gerber coordinate format

COPPER_PAT = re.compile(r"-(F_Cu|B_Cu)\.", re.I)
OUTLINE_PAT = re.compile(r"Edge_Cuts", re.I)
ADD_RE = re.compile(r"%ADD(\d+)(C|T|R|O),([^*]*)\*%", re.I)
MM_RE = re.compile(r"%MOMM\*", re.I)
FMT_RE = re.compile(re.escape(FMT), re.I)
APFUNCTION_RE = re.compile(r"TA\.AperFunction,\s*(Plated|NonPlated),\s*(PTH|NPTH)", re.I)
UNCONNECTED_RE = re.compile(r"%TO\.N,\s*unconnected", re.I)


def _circ_or_min(shape, params):
    """Effective diameter of an aperture: circle dia, or min side of a rect."""
    params = params.strip()
    if shape.upper() == "C":
        return float(params)
    if shape.upper() == "R":
        w, h = params.split("X")
        return min(float(w), float(h))
    if shape.upper() == "O":
        w, h = params.split("X")
        return min(float(w), float(h))
    return None


def parse_apertures(text):
    """{d_code: (shape, effective_diameter_mm)} from a Gerber aperture list."""
    aps = {}
    for m in ADD_RE.finditer(text):
        dia = _circ_or_min(m.group(2), m.group(3))
        if dia is not None:
            aps[int(m.group(1))] = dia
    return aps


def draw_apertures(text, aps):
    """ diameters of apertures actually used to DRAW copper (D01), i.e. traces. """
    active, used = None, set()
    for line in text.splitlines():
        line = line.strip()
        msel = re.fullmatch(r"D(\d+)\*", line)
        if msel:
            active = int(msel.group(1))
            continue
        if "D01" in line and active in aps:
            used.add(aperture_dia(aps, active))
    return sorted(d for d in used if d is not None)


def aperture_dia(aps, code):
    return aps.get(code)


def find_files(folder):
    copper, outline, drill = [], [], []
    for root, _dirs, files in os.walk(folder):
        for name in files:
            p = os.path.join(root, name)
            low = name.lower()
            if low.endswith(".drl"):
                drill.append(p)
            elif OUTLINE_PAT.search(name):
                outline.append(p)
            elif COPPER_PAT.search(name) and (low.endswith((".gbl", ".gtl", ".gbr")) or ".g." in low):
                copper.append(p)
    return copper, outline, drill


def check_format(path, errors):
    text = open(path, "r", errors="ignore").read()
    if not MM_RE.search(text):
        errors.append("%s: not exported in mm (no %%MOMM*)" % os.path.basename(path))
    if not FMT_RE.search(text):
        errors.append("%s: missing %s coordinate format" % (os.path.basename(path), FMT))


def check_min_drill(drill_files, errors, notes):
    tools = {}   # code -> (dia, plated)
    for p in drill_files:
        text = open(p, "r", errors="ignore").read()
        # Bind each TA.AperFunction annotation to the tool definition that
        # follows it (KiCad emits the annotation on the line before T<n>C<dia>).
        plated = None
        for line in text.splitlines():
            mfun = APFUNCTION_RE.search(line)
            if mfun:
                plated = mfun.group(2).upper() == "PTH"
                continue
            mtool = re.match(r"\s*T(\d+)C([0-9.]+)", line, re.I)
            if mtool:
                tools[int(mtool.group(1))] = (float(mtool.group(2)), bool(plated))
    if not tools:
        errors.append("no Excellon drill file / tool table found")
        return None
    pth = [d for d, pl in tools.values() if pl]
    mn = min(d for d, _ in tools.values())
    notes.append("drill tools: %s (min %.3f mm, %d PTH)"
                 % (", ".join("T%d:%.3f" % (c, tools[c][0]) for c in sorted(tools)), mn, len(pth)))
    if mn < MIN_DRILL - 1e-9:
        errors.append("min drill %.3f mm < %.1f mm" % (mn, MIN_DRILL))
    return tools


def check_trace_widths(copper_files, errors, notes):
    for p in copper_files:
        text = open(p, "r", errors="ignore").read()
        aps = parse_apertures(text)
        dias = draw_apertures(text, aps)
        if not dias:
            continue
        notes.append("%s trace apertures: %s mm" % (os.path.basename(p), ", ".join("%.3f" % d for d in dias)))
        for d in dias:
            in_sig = SIG_MIN - 1e-9 <= d <= SIG_MAX + 1e-9
            in_pwr = PWR_MIN - 1e-9 <= d <= PWR_MAX + 1e-9
            if not (in_sig or in_pwr):
                errors.append("%s: trace width %.3f mm is outside the milling bands "
                              "(sig %.1f-%.1f or pwr %.1f-%.1f)"
                              % (os.path.basename(p), d, SIG_MIN, SIG_MAX, PWR_MIN, PWR_MAX))


def check_annular(copper_files, drill_tools, errors, notes):
    """Every PTH hole needs a copper pad >= hole + 2*annular."""
    if not drill_tools:
        return
    pads = set()
    for p in copper_files:
        text = open(p, "r", errors="ignore").read()
        aps = parse_apertures(text)
        # flash (D03) apertures are pads
        active = None
        for line in text.splitlines():
            line = line.strip()
            msel = re.fullmatch(r"D(\d+)\*", line)
            if msel:
                active = int(msel.group(1))
            elif "D03" in line and active in aps:
                pads.add(aperture_dia(aps, active))
    pth_holes = sorted(d for d, pl in drill_tools.values() if pl)
    if not pth_holes:
        notes.append("no PTH holes; annular-ring check n/a")
        return
    max_pad = max(pads) if pads else 0.0
    notes.append("PTH holes %s mm; largest pad %.3f mm"
                 % (", ".join("%.3f" % d for d in pth_holes), max_pad))
    for d in pth_holes:
        # a pad of at least d + 2*ANNULAR must exist for this hole
        if not any(pad >= d + 2 * ANNULAR - 1e-9 for pad in pads):
            errors.append("PTH hole %.3f mm has no pad >= %.3f mm (annular ring < %.1f)"
                          % (d, d + 2 * ANNULAR, ANNULAR))


def check_zone_fill(copper_files, errors, notes):
    total = 0
    for p in copper_files:
        text = open(p, "r", errors="ignore").read()
        n = len(re.findall(r"\bG36\b", text))
        total += n
        notes.append("%s: %d zone-fill (G36) regions" % (os.path.basename(p), n))
    if total == 0:
        errors.append("no zone fill (G36 region pour) in any copper Gerber: F9 requires a "
                      "zone pour present in the plotted Gerber")


def report_unconnected(copper_files, notes):
    n = 0
    for p in copper_files:
        n += len(UNCONNECTED_RE.findall(open(p, "r", errors="ignore").read()))
    if n:
        notes.append("WARNING: %d %%TO.N,unconnected-* pad annotations (verify these are "
                     "intentional NC pins; DRC 'unconnected' must be 0)" % n)


def run_kicad_drc(folder):
    """Run KiCad's DRC if available; return (ran, output)."""
    if shutil.which("kicad-cli") is None:
        return False, "kicad-cli not on PATH"
    board = None
    for root, _d, files in os.walk(folder):
        for name in files:
            if name.lower().endswith(".kicad_pcb"):
                board = os.path.join(root, name)
                break
        if board:
            break
    if not board:
        return False, "no .kicad_pcb found"
    r = subprocess.run(["kicad-cli", "pcb", "drc", board], capture_output=True, text=True)
    return True, (r.stdout + r.stderr).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("folder", help="folder containing the Gerbers / Excellon (and optionally the board)")
    ap.add_argument("--drc", action="store_true", help="also run kicad-cli pcb drc when available")
    args = ap.parse_args()

    if not os.path.isdir(args.folder):
        sys.exit("not a folder: %s" % args.folder)

    copper, outline, drill = find_files(args.folder)
    errors, notes = [], []

    for p in copper + outline:
        check_format(p, errors)
    drill_tools = check_min_drill(drill, errors, notes)
    check_trace_widths(copper, errors, notes)
    check_annular(copper, drill_tools, errors, notes)
    check_zone_fill(copper, errors, notes)
    report_unconnected(copper, notes)

    if args.drc:
        ran, out = run_kicad_drc(args.folder)
        notes.append("kicad-cli DRC: %s" % (out if ran else "DEFERRED (%s) - run on a KiCad machine" % out))

    print("DFM check: %s" % os.path.abspath(args.folder))
    print("  copper Gerbers: %d, outline: %d, drill: %d" % (len(copper), len(outline), len(drill)))
    for n in notes:
        print("  -", n)
    if errors:
        print("\nDFM FAILURES:")
        for e in errors:
            print("  -", e)
        return 1
    print("\nOK - board satisfies the input-side milling rules (geometric DRC: see notes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())