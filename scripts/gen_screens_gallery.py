#!/usr/bin/env python3
"""Build docs/README.md (the screenshot gallery) from docs/screens/screens.json.

Screens are captured by scripts/capture_screens.mjs; this only lays them out,
so the gallery cannot drift from the files that exist.
"""
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCREENS = os.path.join(ROOT, "docs", "screens", "screens.json")
OUT = os.path.join(ROOT, "docs", "README.md")

# `section` values from capture_screens.mjs, in gallery order.
SECTION_ORDER = [
    "Main page",
    "Move",
    "First-time setup",
    "Calibration",
    "Wizards",
    "Heightmap",
    "Files",
    "Job",
    "Console",
    "Settings & machine",
]

DESIGN = [
    ("webui-current.png", "Stock ESP3D page, before the built-in UI"),
    ("webui-design.png", "Design v1"),
    ("webui-design-v2.png", "Design v2: 3D mesh and matrix"),
    ("webui-design-v3.png", "Design v3: heightmap import, tabs"),
    ("webui-design-v4.png", "Design v4: heightmap page, settings"),
    ("webui-design-v5.png", "Design v5: legacy wizard icons"),
    ("webui-design-v6.png", "Design v6: final information architecture"),
    ("webui-nav-design.png", "Navigation study"),
]


def render():
    with open(SCREENS, encoding="utf-8") as fh:
        data = json.load(fh)
    meta = data.get("meta", {})
    screens = data.get("screens", [])

    out = ["# Screenshots", ""]
    out.append("Captured from the live controller at `%s` on %s, firmware %s."
               % (meta.get("base", "?"), meta.get("captured", "?"), meta.get("build", "?")))
    out.append("")
    out.append("Screens are grouped by the setup flow. Captures navigate by URL hash only, "
               "so no machine motion is ever commanded: pages that need real data "
               "(heightmap grid) are shown in their empty state.")
    out.append("")

    for section in SECTION_ORDER:
        rows = [s for s in screens if s.get("section") == section]
        if not rows:
            continue
        out.append("## %s" % section)
        out.append("")
        for s in rows:
            out.append("### %s" % s["desc"])
            out.append("")
            out.append("![%s](%s)" % (s["desc"], s["file"]))
            out.append("")

    out.append("## Hardware")
    out.append("")
    out.append("MKS DLC32 MAX limit connector pin map.")
    out.append("")
    out.append("![MKS DLC32 MAX limit connector pin map](dlc32max-limit-connectors.png)")
    out.append("")

    out.append("## Design iterations")
    out.append("")
    for name, desc in DESIGN:
        if not os.path.exists(os.path.join(ROOT, "docs", name)):
            continue
        out.append("### %s" % desc)
        out.append("")
        out.append("![%s](%s)" % (desc, name))
        out.append("")

    out.append("## Logo / app icon")
    out.append("")
    out.append("Icon-only favicon, icon+CNC installed-app icon, maskable variants "
               "and the README banner live in [`logo/`](logo/README.md).")
    out.append("")
    out.append("![Installed app icon](logo/preview-512.png)")
    out.append("")

    with open(OUT, "w", encoding="utf-8") as fh:
        fh.write("\n".join(out))
    print("wrote %s (%d screens in %d sections)"
          % (OUT, len(screens), len({s.get("section") for s in screens})))


if __name__ == "__main__":
    render()
