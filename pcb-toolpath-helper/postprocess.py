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


def parse_excellon_tools(text):
    """{tool_number: diameter_mm} from an Excellon drill file."""
    return {int(m.group(1)): float(m.group(2)) for m in TOOL_DEF_RE.finditer(text)}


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

    if text != original:
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(text)
    return changes
