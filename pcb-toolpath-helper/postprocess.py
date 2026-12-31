#!/usr/bin/env python3
"""Post-process FlatCAM G-code into the PCB wizard contract.

FlatCAM emits valid G-code but not the contract's extras
(see docs/pcb-wizard.md): modal words can be missing from the header, and drill
files carry no SmartPCB tool-change markers, so the wizard cannot build its
tool-change dialogs.

Everything here is a pure text transform - no FlatCAM import - so it can be
tested on any machine.
"""
import re

# Excellon tool table: "T1C0.800" (optionally spaced).
TOOL_DEF_RE = re.compile(r"^\s*T(\d+)\s*C\s*([0-9.]+)", re.I | re.M)
# A tool selection line on its own: "T1"
TOOL_LINE_RE = re.compile(r"^\s*T(\d+)\s*$", re.I)
M6_RE = re.compile(r"^\s*M0?6\b", re.I)
XY_RE = re.compile(r"[XY]\s*-?[0-9.]+", re.I)
MARKER_TAG = "(MSG, Change to Tool Dia"
# Tool description written into the header: the wizard shows it verbatim, so the operator
# reads the bit the CAM actually used instead of inferring one from a diameter.
TOOL_TAG_RE = re.compile(r"^\s*\(TOOL:", re.I | re.M)

HEADER_WORDS = ("G21", "G90", "G94")


def strip_comments(gcode):
    """Drop G-code comments: ``( ... )`` blocks and ``;`` to end of line.

    A mode word that only appears in a comment is not a mode word - the
    controller never executes it.
    """
    text = re.sub(r"\([^)]*\)", " ", gcode)
    return re.sub(r";[^\n]*", " ", text)


def _has_word(gcode, word):
    return re.search(r"\b%s\b" % word, strip_comments(gcode), re.I) is not None


def ensure_header(gcode, words=HEADER_WORDS):
    """Insert missing modal words before the first motion command.

    Returns (new_text, missing_words). Words already present anywhere in the
    file are left alone - rewriting them mid-file risks changing semantics.
    """
    missing = [w for w in words if not _has_word(gcode, w)]
    if not missing:
        return gcode, []

    lines = gcode.splitlines(keepends=True)
    idx = 0
    # Keep leading comments/blank lines first; the modes go after them.
    while idx < len(lines) and (not lines[idx].strip() or lines[idx].lstrip().startswith("(")):
        idx += 1
    block = "".join(w + "\n" for w in missing)
    lines.insert(idx, block)
    return "".join(lines), missing


def ensure_tool_header(gcode, tool):
    """Insert ``(TOOL: ...)`` before the first block, unless the file already has one.

    The description comes from the parameters the job was generated with (V-bit angle and
    tip, drill diameters from the Excellon table, cutout tool), never from a guess.
    """
    if not tool or TOOL_TAG_RE.search(gcode):
        return gcode, False

    lines = gcode.splitlines(keepends=True)
    idx = 0
    while idx < len(lines) and (not lines[idx].strip() or lines[idx].lstrip().startswith("(")):
        idx += 1
    lines.insert(idx, "(TOOL: %s)\n" % tool)
    return "".join(lines), True


def ensure_num_of_lines(gcode):
    """F8: insert ``(NumOfLines: N)`` right after the ``(Y range: ...)`` comment.

    The firmware reads the X/Y range comments to size the heightmap and jog
    limits, and NumOfLines for the progress display.  FlatCAM emits the ranges
    but not the line count, so add it here; N is the file's line count.  No-op
    when a NumOfLines comment is already present or there is no Y range comment.
    """
    if re.search(r"\(NumOfLines:", gcode, re.I):
        return gcode, False
    lines = gcode.splitlines(keepends=True)
    n = len(lines)
    for i, line in enumerate(lines):
        if re.search(r"\(Y range:", line, re.I):
            lines.insert(i + 1, "(NumOfLines: %d)\n" % n)
            return "".join(lines), True
    return gcode, False


def parse_excellon_tools(text):
    """{tool_number: diameter_mm} from an Excellon drill file."""
    return {int(m.group(1)): float(m.group(2)) for m in TOOL_DEF_RE.finditer(text)}


def collapse_diameters(diameters, tol=0.1):
    """F6 drill discipline: merge near-identical drill diameters onto one nominal.

    0.8/0.85 -> 0.8 and 1.0/1.1 -> 1.0: diameters within `tol` mm collapse onto
    the smallest (nominal) value of the group, so a single collet serves them and
    the tool table stays short.  Returns the sorted list of nominal diameters.
    """
    nominals = []
    for d in sorted(set(diameters)):
        if nominals and d - nominals[-1] <= tol + 1e-9:
            continue  # same nominal group as the previous diameter
        nominals.append(d)
    return nominals


def count_drills(gcode):
    """{tool_number: XY moves} for each tool block in a drill G-code file."""
    counts, current = {}, None
    for line in gcode.splitlines():
        sel = TOOL_LINE_RE.match(line)
        if sel:
            current = int(sel.group(1))
            counts.setdefault(current, 0)
            continue
        stripped = line.strip()
        if current is not None and stripped and not stripped.startswith("(") and XY_RE.search(stripped):
            counts[current] += 1
    return counts


def tool_marker(tool, diameter, drills):
    return "%s = %.4f ||| Total drills for tool T%d = %d)" % (MARKER_TAG, diameter, tool, drills)


def has_markers(gcode):
    return MARKER_TAG in gcode


def inject_markers(gcode, tools, counts=None):
    """Add one SmartPCB marker after each first tool selection.

    ``tools`` maps tool number -> diameter (mm); ``counts`` maps tool number ->
    drill count, computed from the G-code when omitted. Files that already have
    markers are returned unchanged.
    """
    if has_markers(gcode):
        return gcode

    counts = count_drills(gcode) if counts is None else counts
    out, seen = [], set()
    lines = gcode.splitlines()

    i = 0
    while i < len(lines):
        line = lines[i]
        out.append(line)
        sel = TOOL_LINE_RE.match(line)
        if sel:
            tool = int(sel.group(1))
            # "T1" + "M6" on the next line is one change; put the marker after it.
            if i + 1 < len(lines) and M6_RE.match(lines[i + 1]):
                i += 1
                out.append(lines[i])
            if tool not in seen:
                seen.add(tool)
                out.append(tool_marker(tool, tools.get(tool, 0.0), counts.get(tool, 0)))
        i += 1

    text = "\n".join(out)
    return text + ("\n" if gcode.endswith(("\n", "\r\n")) else "")


M0_LINE_RE = re.compile(r"^\s*M0\s*$", re.I)
NUMOFLINES_RE = re.compile(r"\(NumOfLines:[^)]*\)", re.I)


def strip_m0(gcode):
    """Drop the M0 FlatCAM emits after every M6.

    The tool-change dialog already stops the job at each M6; the M0 that follows
    stops it a second time as a plain job pause the wizard never explains. One
    stop per change is the dialog's job.
    """
    return "".join(ln for ln in gcode.splitlines(keepends=True) if not M0_LINE_RE.match(ln))


def collapse_drill_pecks(gcode):
    """Collapse the 4-peck drill cycle to a single plunge at the same Z feed.

    Operator call, 2026-12-23: one down at the file's existing F-feed (slow, so the
    bit is fed at the proven rate) and one rapid up, instead of four down/up pecks.
    The cost is mid-hole chip clearing; the peck depths were -0.5/-1.0/-1.5/-1.7 on
    this fixture, and the collapse keeps the final depth verbatim. Returns
    (text, n_collapsed); n==0 when the file has no peck cycle.
    """
    pat = re.compile(
        r"(G00 X[\d.]+ Y[\d.]+[ \t]*\n)"
        r"(G01 Z-[\d.]+\nG01 Z0\nG00 Z[\d.]+\n){3}"
        r"G01 Z-(?P<final>[\d.]+)\nG01 Z0\nG00 Z[\d.]+\n")
    n = 0
    def sub(m):
        nonlocal n
        n += 1
        return "%sG01 Z-%s\nG00 Z2.0000\n" % (m.group(1), m.group("final"))
    return pat.sub(sub, gcode), n


def process_file(path, tools=None, counts=None, tool=None):
    """Apply the contract fixes in place; returns a list of change descriptions."""
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        original = fh.read()

    text, missing = ensure_header(original)
    changes = ["added " + " ".join(missing)] if missing else []

    text, added_tool = ensure_tool_header(text, tool)
    if added_tool:
        changes.append("added the tool header")

    if tools is not None and not has_markers(text):
        text = inject_markers(text, tools, counts)
        if has_markers(text):
            changes.append("added tool-change markers")

    text, added_nol = ensure_num_of_lines(text)
    if added_nol:
        changes.append("added NumOfLines")

    if text != original:
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(text)
    return changes
