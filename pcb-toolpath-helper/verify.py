#!/usr/bin/env python3
"""Validate a project folder against docs/pcb-wizard.md before uploading it.

    python3 verify.py ./projects/3018-board

Checks per phase file:
  - it exists (top.nc is required; the others are required for their job type)
  - it is plain text and not empty            (fatal - the wizard refuses it)
  - it uses mm (G21), absolute mode (G90) and units/min feed (G94)   (warning)
  - how many SmartPCB tool-change markers it carries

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


def check_file(path):
    """Return (fatal_errors, warnings, marker_count)."""
    text, problem = read_text(path)
    if problem:
        return [problem], [], 0
    if not text.strip():
        return ["file is empty"], [], 0

    warnings = []
    upper = strip_comments(text).upper()
    for word, why in (("G21", "units: mm"), ("G90", "absolute mode"), ("G94", "units/min feed")):
        if not re.search(r"\b%s\b" % word, upper):
            warnings.append("missing %s (%s)" % (word, why))

    return [], warnings, len(MARKER_RE.findall(text))


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "."
    if not os.path.isdir(folder):
        sys.exit("not a folder: %s" % folder)

    print("project: %s" % os.path.abspath(folder))
    found, errors = {}, []
    total_markers = 0

    for phase in PHASES:
        path = find_phase(folder, phase)
        if not path:
            if phase in REQUIRED:
                errors.append("missing required phase: %s.nc" % phase)
            continue

        fatal, warnings, tool_changes = check_file(path)
        errors.extend("%s: %s" % (phase, e) for e in fatal)
        found[phase] = path
        total_markers += tool_changes
        size = os.path.getsize(path)
        status = "FAIL" if fatal else ("WARN" if warnings else "ok")
        print("  %-8s %-14s %8s B  tool changes: %-3d %s"
              % (phase, os.path.basename(path), format(size, ","), tool_changes, status))
        for p in fatal + warnings:
            print("           - %s" % p)

    if not found:
        errors.append("no phase files found (.nc/.gcode/.tap)")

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
