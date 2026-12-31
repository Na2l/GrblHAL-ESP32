#!/usr/bin/env python3
"""Tests for the PCB toolpath helper that do not need FlatCAM installed.

    python3 test_helper.py        (or: python3 -m unittest discover -p 'test_*.py')

Covers the parts that are pure text: header normalisation, Excellon tool
parsing, drill counting, SmartPCB marker injection, and verify.py's verdicts.
The FlatCAM automation itself cannot be tested here (FlatCAM is GPLv3 and not a
dependency of this repo); run the generated run_flatcam.py where it is
installed.
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import flatcam_gen  # noqa: E402
import postprocess  # noqa: E402
import verify  # noqa: E402

EXCELLON = """M48
;DRILL file {KiCad}
FMAT,2
METRIC
T1C0.800
T2C1.000
%
T1
X1.0Y2.0
X3.0Y4.0
T2
X5.0Y6.0
M30
"""

DRILL_GCODE = """G90
G05
T1
M6
X1.0Y2.0
X3.0Y4.0
T2
M6
X5.0Y6.0
M30
"""


class TestVbit(unittest.TestCase):
    """The cut width depends on depth - the old wrapper's bug."""

    def test_width_at_0_1mm(self):
        self.assertAlmostEqual(flatcam_gen.vbit_diameter(0.1, 30, -0.1), 0.15359, places=5)

    def test_width_at_0_15mm_is_wider(self):
        # Same bit, deeper cut: 0.1804 mm, not 0.1536 - the case that broke the
        # hand-computed diameter.
        self.assertAlmostEqual(flatcam_gen.vbit_diameter(0.1, 30, -0.15), 0.180385, places=6)

    def test_depth_sign_does_not_matter(self):
        self.assertAlmostEqual(flatcam_gen.vbit_diameter(0.1, 30, -0.1),
                               flatcam_gen.vbit_diameter(0.1, 30, 0.1))

    def test_flat_tool_is_its_tip(self):
        self.assertAlmostEqual(flatcam_gen.vbit_diameter(0.2, 0, -0.1), 0.2)


class TestHeader(unittest.TestCase):
    def test_adds_missing_modes_after_comments(self):
        text, missing = postprocess.ensure_header("(comment)\nG0 X1\n")
        self.assertEqual(missing, ["G21", "G90", "G94"])
        self.assertTrue(text.startswith("(comment)\nG21\nG90\nG94\nG0 X1\n"))

    def test_keeps_existing_modes(self):
        src = "G21\nG90\nG94\nG0 X1\n"
        text, missing = postprocess.ensure_header(src)
        self.assertEqual(missing, [])
        self.assertEqual(text, src)

    def test_word_inside_comment_does_not_count(self):
        text, missing = postprocess.ensure_header("(units are G21)\nG0 X1\n")
        self.assertIn("G21", missing)
        self.assertEqual(text.count("G21"), 2)  # the comment plus the added line


class TestToolHeader(unittest.TestCase):
    def test_written_before_the_first_block(self):
        g = "(TOOL DIAMETER: 0.1536 mm)\n\nG21\nG90\nG00 Z0.8\n"
        out, added = postprocess.ensure_tool_header(g, "V-bit 30.0 deg, tip 0.100 mm")
        self.assertTrue(added)
        self.assertLess(out.index("(TOOL:"), out.index("G21"))
        self.assertIn("V-bit 30.0 deg", out)

    def test_not_written_twice(self):
        g = "(TOOL: V-bit 30.0 deg)\nG21\nG90\n"
        out, added = postprocess.ensure_tool_header(g, "V-bit 30.0 deg")
        self.assertFalse(added)
        self.assertEqual(out, g)

    def test_empty_description_is_a_no_op(self):
        g = "G21\nG90\n"
        self.assertEqual(postprocess.ensure_tool_header(g, None), (g, False))

    def test_process_file_reports_it(self):
        import tempfile, os
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "top.nc")
            with open(path, "w") as fh:
                fh.write("G21\nG90\nG94\nG00 Z0.8\n")
            changes = postprocess.process_file(path, tool="V-bit 30.0 deg")
            self.assertIn("added the tool header", changes)
            with open(path) as fh:
                self.assertIn("(TOOL: V-bit 30.0 deg)", fh.read())


class TestExcellon(unittest.TestCase):
    def test_parse_tools(self):
        self.assertEqual(postprocess.parse_excellon_tools(EXCELLON), {1: 0.8, 2: 1.0})

    def test_parse_tools_spaces(self):
        self.assertEqual(postprocess.parse_excellon_tools("T3 C 0.5\n"), {3: 0.5})

    def test_count_drills_per_tool(self):
        self.assertEqual(postprocess.count_drills(DRILL_GCODE), {1: 2, 2: 1})

    def test_count_ignores_comments(self):
        text = "T1\n(X1 Y1 in a comment)\nX1Y1\n"
        self.assertEqual(postprocess.count_drills(text), {1: 1})


class TestMarkers(unittest.TestCase):
    def test_markers_inserted_after_tool_change(self):
        out = postprocess.inject_markers(DRILL_GCODE, {1: 0.8, 2: 1.0})
        self.assertIn("(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 2)", out)
        self.assertIn("(MSG, Change to Tool Dia = 1.0000 ||| Total drills for tool T2 = 1)", out)
        # marker follows the M6 line, not the bare T line
        lines = out.splitlines()
        i = lines.index("M6")
        self.assertTrue(lines[i + 1].startswith("(MSG, Change to Tool Dia = 0.8000"))

    def test_marker_only_once_per_tool(self):
        src = "T1\nM6\nX1Y1\nT1\nX2Y2\n"
        out = postprocess.inject_markers(src, {1: 0.8})
        self.assertEqual(out.count("Change to Tool Dia"), 1)

    def test_existing_markers_untouched(self):
        src = "(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 1)\nT1\nX1Y1\n"
        self.assertEqual(postprocess.inject_markers(src, {1: 0.8}), src)

    def test_tool_t_selector_without_m6(self):
        out = postprocess.inject_markers("T1\nX1Y1\n", {1: 0.8})
        self.assertEqual(out.splitlines()[1], "(MSG, Change to Tool Dia = 0.8000 ||| Total drills for tool T1 = 1)")

    def test_unknown_tool_diameter_is_zero(self):
        out = postprocess.inject_markers("T9\nX1Y1\n", {1: 0.8})
        self.assertIn("Tool Dia = 0.0000", out)


class TestProcessFile(unittest.TestCase):
    def test_roundtrip(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "drills.nc")
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(DRILL_GCODE)
            changes = postprocess.process_file(path, tools={1: 0.8, 2: 1.0})
            self.assertTrue(any("G21" in c for c in changes))
            self.assertTrue(any("markers" in c for c in changes))
            with open(path, encoding="utf-8") as fh:
                text = fh.read()
            self.assertIn("G21", text)
            self.assertIn("Change to Tool Dia", text)

    def test_second_pass_is_noop(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "top.nc")
            with open(path, "w", encoding="utf-8") as fh:
                fh.write("G21\nG90\nG94\nG0 X1\n")
            self.assertEqual(postprocess.process_file(path, tools=None), [])


class TestVerify(unittest.TestCase):
    def _run(self, folder):
        return subprocess.run([sys.executable, os.path.join(HERE, "verify.py"), folder],
                              capture_output=True, text=True)

    def _folder(self, files):
        d = tempfile.mkdtemp()
        for name, content in files.items():
            mode = "wb" if isinstance(content, bytes) else "w"
            with open(os.path.join(d, name), mode) as fh:
                fh.write(content)
        return d

    def test_valid_folder_passes(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG0 X1\n",
            "drills.nc": "G21\nG90\nG94\n" + DRILL_GCODE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("tool changes across the folder: 0", r.stdout)

    def test_missing_top_fails(self):
        d = self._folder({"profile.nc": "G21\nG90\nG94\nG0 X1\n"})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("missing required phase: top.nc", r.stdout)

    def test_empty_file_fails(self):
        d = self._folder({"top.nc": ""})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("file is empty", r.stdout)

    def test_binary_file_fails(self):
        d = self._folder({"top.nc": b"G21\x00\x90binary"})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("not plain text", r.stdout)

    def test_missing_modes_only_warn(self):
        d = self._folder({"top.nc": "G0 X1\n"})
        r = self._run(d)
        self.assertEqual(r.returncode, 0)
        self.assertIn("WARN", r.stdout)
        self.assertIn("missing G21", r.stdout)

    def test_comment_only_mode_does_not_count(self):
        d = self._folder({"top.nc": "G90\nG94\n(units: G21)\nG0 X1\n"})
        r = self._run(d)
        self.assertEqual(r.returncode, 0)
        self.assertIn("missing G21", r.stdout)

    def test_markers_counted(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\n",
            "drills.nc": "G21\nG90\nG94\n" + postprocess.inject_markers(DRILL_GCODE, {1: 0.8, 2: 1.0}),
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("tool changes across the folder: 2", r.stdout)

    def test_multitool_file_is_contract_shape(self):
        # The contract wants ONE drills.nc with all drills grouped by tool;
        # the wizard stops at each change marker, so multi-tool is normal.
        d = self._folder({
            "top.nc": "G21\nG90\nG94\n",
            "drills.nc": "G21\nG90\nG94\n" + postprocess.inject_markers(DRILL_GCODE, {1: 0.8, 2: 1.0}),
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0)
        self.assertNotIn("multi-tool file", r.stdout)
        self.assertIn("tool changes across the folder: 2", r.stdout)

    def test_single_tool_not_flagged_multitool(self):
        one = postprocess.inject_markers("T1\nM6\nX1Y1\n", {1: 0.8})
        d = self._folder({
            "top.nc": "G21\nG90\nG94\n",
            "drills.nc": "G21\nG90\nG94\n" + one,
        })
        r = self._run(d)
        self.assertNotIn("multi-tool file", r.stdout)

    def test_negative_frame_copper_fails(self):
        # F1/F10: copper below 0 is a fatal frame violation - the gate fails closed.
        d = self._folder({"top.nc": "G21\nG90\nG94\nG1 X10 Y-5\n"})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("machine frame", r.stdout)

    def test_profile_must_extend_beyond_copper(self):
        # F10: a profile cutout inside the copper extent is flagged (warning, not fatal).
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X10 Y10\nG1 X20 Y20\n",
            "profile.nc": "G21\nG90\nG94\nG1 X12 Y12\nG1 X18 Y18\n",
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0)
        self.assertIn("does not extend beyond the copper", r.stdout)

    def test_path_counts_reported(self):
        # F10: feed-move (path) counts are reported for the progress/heightmap sanity check.
        d = self._folder({"top.nc": "G21\nG90\nG94\nG1 X1 Y1\nG1 X2 Y2\n"})
        r = self._run(d)
        self.assertIn("feed (G1) moves", r.stdout)


class TestSingleSided(unittest.TestCase):
    """A one-sided board carries its copper on one layer; the wrapper must pick it."""

    def setUp(self):
        import tempfile, os
        import flatcam_gen
        self.gen = flatcam_gen
        self.dir = tempfile.mkdtemp()
        self.top = os.path.join(self.dir, "F_Cu.gtl")
        self.bottom = os.path.join(self.dir, "B_Cu.gbl")
        # 2 pads vs 2 pads + 40 traces
        open(self.top, "w").write("%FSLAX46Y46*%\n" + "X1000000Y1000000D03*\n" * 2)
        open(self.bottom, "w").write("%FSLAX46Y46*%\n" + "X1000000Y1000000D03*\n" * 2
                                     + "X1000000Y1000000D02*X2000000Y2000000D01*\n" * 40)

    def test_counts_draws(self):
        self.assertEqual(self.gen.gerber_draws(self.top), 2)
        self.assertEqual(self.gen.gerber_draws(self.bottom), 82)

    def test_auto_picks_the_layer_with_the_artwork(self):
        self.assertGreater(self.gen.gerber_draws(self.bottom), self.gen.gerber_draws(self.top) * 2)

    def test_auto_detects_a_one_sided_board(self):
        f = self.gen.is_single_sided
        self.assertTrue(f(96, 668))        # ours: pads vs pads+tracks
        self.assertTrue(f(0, 668))
        self.assertFalse(f(668, 668))      # real two-sided
        self.assertFalse(f(500, 900))
        self.assertTrue(f(96, 668, forced=True))
        self.assertFalse(f(96, 668, forced=False))

    def test_missing_file_counts_zero(self):
        self.assertEqual(self.gen.gerber_draws(os.path.join(self.dir, "nope.gtl")), 0)


GOOD_OUTLINE = (
    "%FSLAX46Y46*\n%MO*M*\nG04 outline*\n"
    "X0Y0D02*\nX78000000Y0D01*\nX78000000Y70000000D01*\n"
    "X0Y70000000D01*\nX0Y0D01*\nM02*\n"
)
NEG_Y_OUTLINE = (
    "%FSLAX46Y46*\n%MO*M*\nG04 negative-Y frame*\n"
    "X0Y0D02*\nX78000000Y0D01*\nX78000000Y-70000000D01*\n"
    "X0Y-70000000D01*\nX0Y0D01*\nM02*\n"
)


class TestFrameCheck(unittest.TestCase):
    """F1 gate: the folder must be in the machine work frame (bottom-left, +X/+Y, positive)."""

    def _run(self, folder):
        return subprocess.run([sys.executable, os.path.join(HERE, "check_frame.py"), folder],
                              capture_output=True, text=True)

    def _folder(self, files):
        d = tempfile.mkdtemp()
        for name, content in files.items():
            path = os.path.join(d, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(content)
        return d

    def test_good_frame_passes(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X3.6Y1.1\nG1 X76.1Y61.4\n",
            "Edge_Cuts.gm1": GOOD_OUTLINE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("machine work frame", r.stdout)

    def test_negative_y_outline_fails(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X3.6Y1.1\n",
            "Edge_Cuts.gm1": NEG_Y_OUTLINE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("negative-Y frame", r.stdout)

    def test_negative_copper_fails(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X10.0Y-5.0\n",
            "Edge_Cuts.gm1": GOOD_OUTLINE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("negative coordinates", r.stdout)

    def test_profile_margin_ring_is_allowed(self):
        # profile.nc may sit ~margin outside the board, so a small negative is fine.
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X3.6Y1.1\n",
            "profile.nc": "G21\nG90\nG94\nG1 X-2.5Y-2.5\nG1 X80.5Y72.5\n",
            "Edge_Cuts.gm1": GOOD_OUTLINE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("margin ring", r.stdout)

    def test_copper_past_outline_fails(self):
        d = self._folder({
            "top.nc": "G21\nG90\nG94\nG1 X3.6Y1.1\nG1 X200.0Y61.4\n",
            "Edge_Cuts.gm1": GOOD_OUTLINE,
        })
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("past the outline", r.stdout)


# --- F9 DFM fixtures ---------------------------------------------------------
# A minimal conforming copper Gerber: mm + FSLAX46Y46, 0.4/0.8 trace draws,
# a G36 zone pour, and a 1.6 pad flash.
CONFORMING_COPPER = """%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.400000*%
%ADD11C,0.800000*%
%ADD12C,1.600000*%
G04 copper*%
D10*
X1000000Y1000000D02*
X2000000Y2000000D01*
D11*
X3000000Y3000000D02*
X4000000Y4000000D01*
G36*
X5000000Y5000000D02*
X6000000Y5000000D01*
X6000000Y6000000D01*
X5000000Y6000000D01*
X5000000Y5000000D01*
G37*
D12*
X7000000Y7000000D03*
M02*
"""
CONFORMING_DRILL = """M48
METRIC
; #@! TA.AperFunction,Plated,PTH,ComponentDrill
T1C0.800
%
G90
T1
X1000000Y1000000
M30
"""


class TestDfm(unittest.TestCase):
    """F9 gate: the input-side DFM checker must enforce the milling rules."""

    def _run(self, folder):
        return subprocess.run([sys.executable, os.path.join(HERE, "check_dfm.py"), folder],
                              capture_output=True, text=True)

    def _folder(self, files):
        d = tempfile.mkdtemp()
        for name, content in files.items():
            with open(os.path.join(d, name), "w", encoding="utf-8") as fh:
                fh.write(content)
        return d

    def test_conforming_folder_passes(self):
        d = self._folder({"board-B_Cu.gbl": CONFORMING_COPPER, "board.drl": CONFORMING_DRILL})
        r = self._run(d)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("satisfies the input-side milling rules", r.stdout)

    def test_missing_zone_fill_fails(self):
        copper = CONFORMING_COPPER.replace("G36*", "").replace("G37*", "")
        d = self._folder({"board-B_Cu.gbl": copper, "board.drl": CONFORMING_DRILL})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("zone fill", r.stdout)

    def test_min_drill_too_small_fails(self):
        drill = CONFORMING_DRILL.replace("T1C0.800", "T1C0.500")
        d = self._folder({"board-B_Cu.gbl": CONFORMING_COPPER, "board.drl": drill})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("min drill", r.stdout)

    def test_non_mm_format_fails(self):
        copper = CONFORMING_COPPER.replace("%MOMM*%", "%MOIN*%")
        d = self._folder({"board-B_Cu.gbl": copper, "board.drl": CONFORMING_DRILL})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("not exported in mm", r.stdout)

    def test_thin_trace_fails(self):
        copper = CONFORMING_COPPER.replace("%ADD10C,0.400000*%", "%ADD10C,0.300000*%")
        d = self._folder({"board-B_Cu.gbl": copper, "board.drl": CONFORMING_DRILL})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("trace width", r.stdout)

    def test_thin_annular_ring_fails(self):
        # 0.8 hole with only a 1.4 pad -> annular (1.4-0.8)/2 = 0.3 < 0.4
        copper = CONFORMING_COPPER.replace("%ADD12C,1.600000*%", "%ADD12C,1.400000*%")
        d = self._folder({"board-B_Cu.gbl": copper, "board.drl": CONFORMING_DRILL})
        r = self._run(d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("annular ring", r.stdout)


def _tscript_opts(single, copper):
    """A flatcam_gen opts namespace with the Tcl template placeholders filled."""
    import argparse
    o = argparse.Namespace()
    o.single_used = single
    o.copper_used = copper
    o.single_sided = single
    o.two_sided = not single
    o.copper = copper
    o.mirror_bottom = True
    o.mirror_drills = False
    o.isotool = "-tool_shape V -vtipdia 0.1 -vtipangle 30 -cutz -0.1"
    o.isodia = 0.1536
    o.zcut = -0.1
    o.zmove = 0.8
    o.feed = 400
    o.feedz = 90
    o.drillz = -1.7
    o.dpp = 0.5
    o.cutdpp = 0.6
    o.travelz = 2.0
    o.rpm = 10000
    o.toolchangez = 25.0
    o.cutdia = 3.0
    o.cutz = -1.8
    o.margin = 1.0
    o.gapsize = 3
    o.overlap = 22
    o.passes = 2
    o.src = copper
    return o


_TSCRIPT_PATHS = {
    "top": "/in/F_Cu.gtl", "bottom": "/in/B_Cu.gbl",
    "drill": "/in/board.drl", "outline": "/in/Edge_Cuts.gm1",
}


class TestFileSetAndMirror(unittest.TestCase):
    """F2 mirroring + F3 file set, at the Tcl level (no FlatCAM needed)."""

    def _tcl(self, single, copper):
        return flatcam_gen.tcl_script(_TSCRIPT_PATHS, "/out", _tscript_opts(single, copper))

    def test_two_sided_mirrors_bottom_about_x_once(self):
        tcl = self._tcl(single=False, copper="top")
        self.assertEqual(tcl.count("mirror bottom -axis X"), 1)  # no double-mirror

    def test_two_sided_emits_bottom_and_adrills(self):
        tcl = self._tcl(single=False, copper="top")
        self.assertIn("write_gcode bottom_cnc /out/bottom.nc", tcl)
        self.assertIn("write_gcode drills_cnc /out/adrills.nc", tcl)
        self.assertIn("write_gcode top_cnc /out/top.nc", tcl)
        self.assertIn("write_gcode drills_cnc /out/drills.nc", tcl)
        self.assertIn("write_gcode profile_cnc /out/profile.nc", tcl)

    def test_single_sided_no_mirror_no_bottom_no_adrills(self):
        tcl = self._tcl(single=True, copper="bottom")
        self.assertNotIn("mirror", tcl)
        self.assertNotIn("/out/bottom.nc", tcl)
        self.assertNotIn("adrills", tcl)

    def test_single_sided_top_nc_holds_the_bottom_copper(self):
        # one-sided board with the tracks on B_Cu: the bottom layer is machined
        # as top.nc, unmirrored
        tcl = self._tcl(single=True, copper="bottom")
        self.assertIn("isolate bottom", tcl)
        self.assertIn("write_gcode bottom_cnc /out/top.nc", tcl)


class TestMilledCheckGate(unittest.TestCase):
    """The toolpath gate: FlatCAM milledcheck findings that fail the run, and the ones that don't."""

    BAD = ("Milled Check: verified\n"
           "Findings: short=13, open=0, cut_copper=0, copper_removed=0, thin_neck=0, sliver=0, source_conflict=21\n"
           "short at (14.54, 36) mm; net='/BASE1', net='/DRV2'\n"
           "short at (6.2447094, 28.873126) mm; net='/DRV1', net='/GND'\n")
    GOOD = ("Milled Check: verified\n"
            "Findings: short=0, open=0, cut_copper=0, copper_removed=0, thin_neck=0, sliver=4, source_conflict=21\n")

    def test_shorts_fail_with_the_nets_named(self):
        counts, failures = flatcam_gen.parse_milledcheck(self.BAD)
        self.assertEqual(counts["short"], 13)
        self.assertTrue(failures and failures[0] == "short=13")
        self.assertTrue(any("/DRV1" in f and "/GND" in f for f in failures))

    def test_clean_board_passes_noise_does_not_gate(self):
        counts, failures = flatcam_gen.parse_milledcheck(self.GOOD)
        self.assertEqual(failures, [])
        self.assertEqual((counts["sliver"], counts["source_conflict"]), (4, 21))

    def test_every_gating_kind_fails(self):
        for kind in flatcam_gen.MILLCHECK_FAIL:
            text = "Findings: " + ", ".join("%s=%d" % (k, 1 if k == kind else 0)
                                            for k in flatcam_gen.MILLCHECK_FAIL) + "\n"
            self.assertTrue(flatcam_gen.parse_milledcheck(text)[1], kind)

    def test_missing_report_line_fails_closed(self):
        self.assertTrue(flatcam_gen.parse_milledcheck("")[1])
        self.assertTrue(flatcam_gen.parse_milledcheck("Traceback ...")[1])

    def test_net_labels_required(self):
        with tempfile.TemporaryDirectory() as d:
            with_nets, no_nets = os.path.join(d, "a.gbl"), os.path.join(d, "b.gbl")
            open(with_nets, "w").write("%TO.N,/GND*%\nX0Y0D02*\n")
            open(no_nets, "w").write("X0Y0D02*\n")
            self.assertTrue(flatcam_gen.gerber_has_nets(with_nets))
            self.assertFalse(flatcam_gen.gerber_has_nets(no_nets))
            self.assertFalse(flatcam_gen.gerber_has_nets(None))

    def test_script_checks_the_shipped_file_of_every_isolation_job(self):
        single = flatcam_gen.tcl_script(_TSCRIPT_PATHS, "/out", _tscript_opts(True, "bottom"))
        self.assertIn("open_gcode /out/top.nc", single)
        self.assertIn("milledcheck bottom -cncjobs bottom_cnc_shipped -slivers false", single)
        two = flatcam_gen.tcl_script(_TSCRIPT_PATHS, "/out", _tscript_opts(False, "top"))
        self.assertIn("milledcheck top -cncjobs top_cnc_shipped", two)
        self.assertIn("milledcheck bottom -cncjobs bottom_cnc_shipped", two)


class TestDrillDiscipline(unittest.TestCase):
    """F5 profile cutout flags + F6 drill-diameter collapse."""

    def _tcl(self):
        return flatcam_gen.tcl_script(_TSCRIPT_PATHS, "/out", _tscript_opts(False, "top"))

    def test_collapse_08_085_to_08(self):
        self.assertEqual(postprocess.collapse_diameters([0.8, 0.85]), [0.8])

    def test_collapse_10_11_to_10(self):
        self.assertEqual(postprocess.collapse_diameters([1.0, 1.1]), [1.0])

    def test_collapse_leaves_distinct_diameters(self):
        self.assertEqual(postprocess.collapse_diameters([0.8, 1.0, 2.7]), [0.8, 1.0, 2.7])

    def test_collapse_27_npth_stays_separate(self):
        # 2.7 NPTH must not collapse into the PTH sizes
        self.assertEqual(postprocess.collapse_diameters([0.8, 1.0, 2.7]), [0.8, 1.0, 2.7])

    def test_profile_cutout_flags(self):
        line = [l for l in self._tcl().splitlines() if l.startswith("cutout profile")][0]
        self.assertIn("-dia 3.0", line)
        self.assertIn("-margin 1.0", line)
        self.assertIn("-gapsize 3", line)
        self.assertIn("-gaps tb", line)

    def test_profile_cnc_uses_multidepth_dpp_06(self):
        line = [l for l in self._tcl().splitlines() if "cncjob profile_cutout" in l][0]
        self.assertIn("-dpp 0.6", line)
        self.assertIn("-dia 3.0", line)

    def test_drill_job_keeps_its_own_dpp(self):
        line = [l for l in self._tcl().splitlines() if "drillcncjob" in l][0]
        self.assertIn("-dpp 0.5", line)


class TestNumOfLines(unittest.TestCase):
    """F8: (NumOfLines: N) is emitted right after the (Y range: ...) comment."""

    def test_inserted_after_y_range(self):
        g = "(X range: 1.0 ... 10.0 mm)\n(Y range: 2.0 ... 20.0 mm)\nG1 X1 Y1\n"
        out, added = postprocess.ensure_num_of_lines(g)
        self.assertTrue(added)
        lines = out.splitlines()
        yi = next(i for i, l in enumerate(lines) if "(Y range:" in l)
        self.assertIn("(NumOfLines:", lines[yi + 1])

    def test_no_op_when_already_present(self):
        g = "(Y range: 2.0 ... 20.0 mm)\n(NumOfLines: 5)\nG1 X1 Y1\n"
        out, added = postprocess.ensure_num_of_lines(g)
        self.assertFalse(added)
        self.assertEqual(out, g)

    def test_no_op_without_y_range(self):
        g = "G21\nG90\nG1 X1 Y1\n"
        out, added = postprocess.ensure_num_of_lines(g)
        self.assertFalse(added)
        self.assertEqual(out, g)

    def test_process_file_adds_num_of_lines(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "drills.nc")
            with open(path, "w") as fh:
                fh.write("G21\nG90\nG94\n(Y range: 2.0 ... 20.0 mm)\nG1 X1 Y1\n")
            changes = postprocess.process_file(path)
            self.assertIn("added NumOfLines", changes)
            with open(path) as fh:
                self.assertIn("(NumOfLines:", fh.read())


class TestStudioProject(unittest.TestCase):
    """studio.py project mode: board discovery, DRC parsing, arg building."""

    def setUp(self):
        import studio
        self.studio = studio

    def _tmp_board(self, d, stem="board", with_pro=True):
        board = os.path.join(d, stem + ".kicad_pcb")
        with open(board, "w") as fh:
            fh.write("(kicad_pcb (version 20211014))\n")
        if with_pro:
            with open(os.path.join(d, stem + ".kicad_pro"), "w") as fh:
                fh.write("{}\n")
        return board

    def test_folder_with_one_board_and_pro(self):
        with tempfile.TemporaryDirectory() as d:
            board = self._tmp_board(d)
            b, p = self.studio.find_project(d)
            self.assertEqual(b, board)
            self.assertEqual(p, os.path.join(d, "board.kicad_pro"))

    def test_folder_without_pro_returns_none_project(self):
        with tempfile.TemporaryDirectory() as d:
            board = self._tmp_board(d, with_pro=False)
            b, p = self.studio.find_project(d)
            self.assertEqual(b, board)
            self.assertIsNone(p)

    def test_direct_board_file(self):
        with tempfile.TemporaryDirectory() as d:
            board = self._tmp_board(d)
            b, p = self.studio.find_project(board)
            self.assertEqual(b, board)
            self.assertIsNotNone(p)

    def test_kicad_pro_argument_uses_sibling_board(self):
        with tempfile.TemporaryDirectory() as d:
            board = self._tmp_board(d)
            pro = os.path.join(d, "board.kicad_pro")
            b, p = self.studio.find_project(pro)
            self.assertEqual(b, board)
            self.assertEqual(p, pro)

    def test_kicad_pro_without_board_fails(self):
        with tempfile.TemporaryDirectory() as d:
            pro = os.path.join(d, "board.kicad_pro")
            with open(pro, "w") as fh:
                fh.write("{}")
            with self.assertRaises(SystemExit):
                self.studio.find_project(pro)

    def test_folder_with_several_boards_fails(self):
        with tempfile.TemporaryDirectory() as d:
            self._tmp_board(d, "a")
            self._tmp_board(d, "b")
            with self.assertRaises(SystemExit):
                self.studio.find_project(d)

    def test_folder_without_board_fails(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(SystemExit):
                self.studio.find_project(d)


class TestDrcReport(unittest.TestCase):
    """The DRC gate parses the kicad-cli json report and counts severities."""

    def setUp(self):
        import studio
        self.studio = studio

    REPORT = {
        "date": "2026-12-26",
        "pcbs": [{"src": "board.kicad_pcb",
                  "domains": {"PCB": [
                      {"type": "secrule", "severity": "error",
                       "description": "Clearance violation"},
                      {"type": "connection", "severity": "error",
                       "description": "Unconnected item"},
                      {"type": "misc", "severity": "warning",
                       "description": "Netlist issue"},
                  ]}}],
    }

    def test_counts_errors_and_warnings(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "drc.json")
            with open(path, "w") as fh:
                import json
                json.dump(self.REPORT, fh)
            errors, warnings = self.studio.parse_drc_report(path)
            self.assertEqual(len(errors), 2)
            self.assertEqual(len(warnings), 1)
            self.assertIn("Clearance violation", errors)

    def test_clean_report_has_no_violations(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "drc.json")
            with open(path, "w") as fh:
                import json
                json.dump({"pcbs": []}, fh)
            errors, warnings = self.studio.parse_drc_report(path)
            self.assertEqual((errors, warnings), ([], []))

    def test_drc_command_is_fail_closed_shape(self):
        cmd = self.studio.drc_command("board.kicad_pcb", "/tmp/drc.json")
        self.assertEqual(cmd[:3], ["kicad-cli", "pcb", "drc"])
        self.assertIn("--format", cmd)
        self.assertEqual(cmd[cmd.index("--format") + 1], "json")
        self.assertIn("--severity-all", cmd)
        # the target is the normalised board, refilled and saved by normalize_origin.py:
        # an in-memory refill (--refill-zones without --save-board) checked a different
        # fill than the one exported
        self.assertNotIn("--refill-zones", cmd)
        self.assertIn("--output", cmd)
        self.assertEqual(cmd[-1], "board.kicad_pcb")


class TestExportedFiles(unittest.TestCase):
    """Locating the exported gerbers/drill and the flatcam argv built from them."""

    def setUp(self):
        import studio
        self.studio = studio

    def test_finds_all_four(self):
        with tempfile.TemporaryDirectory() as d:
            for name in ("board-F_Cu.gtl", "board-B_Cu.gbl",
                         "board-Edge_Cuts.gm1", "board.drl"):
                open(os.path.join(d, name), "w").close()
            files = self.studio.exported_files(d)
            self.assertTrue(files["top"].endswith("board-F_Cu.gtl"))
            self.assertTrue(files["bottom"].endswith("board-B_Cu.gbl"))
            self.assertTrue(files["outline"].endswith("board-Edge_Cuts.gm1"))
            self.assertTrue(files["drill"].endswith("board.drl"))

    def test_missing_outline_fails(self):
        with tempfile.TemporaryDirectory() as d:
            open(os.path.join(d, "board-F_Cu.gtl"), "w").close()
            open(os.path.join(d, "board.drl"), "w").close()
            with self.assertRaises(SystemExit):
                self.studio.exported_files(d)

    def test_no_copper_at_all_fails(self):
        with tempfile.TemporaryDirectory() as d:
            open(os.path.join(d, "board-Edge_Cuts.gm1"), "w").close()
            open(os.path.join(d, "board.drl"), "w").close()
            with self.assertRaises(SystemExit):
                self.studio.exported_files(d)

    def test_flatcam_argv_omits_missing_bottom(self):
        files = {"top": "/g/F_Cu.gtl", "bottom": None,
                 "outline": "/g/Edge.gm1", "drill": "/g/b.drl"}
        argv = self.studio.build_flatcam_args(files, "/out", [])
        self.assertIn("--top", argv)
        self.assertNotIn("--bottom", argv)
        self.assertIn("/out", argv)

    def test_flatcam_argv_passthrough(self):
        files = {"top": "/g/F_Cu.gtl", "bottom": "/g/B_Cu.gbl",
                 "outline": "/g/Edge.gm1", "drill": "/g/b.drl"}
        argv = self.studio.build_flatcam_args(files, "/out", ["--passes", "1"])
        self.assertIn("--bottom", argv)
        self.assertEqual(argv[-2:], ["--passes", "1"])


class TestDrcGate(unittest.TestCase):
    """run_drc aborts the run on any error violation (fail-closed).

    kicad-cli is stubbed: the gate writes a json report and returns 0, exactly
    like the real tool; only studio.py's verdict is under test.
    """

    def setUp(self):
        import studio
        self.studio = studio

    def _fake_run(self, report):
        import json

        def fake_run(cmd, **kw):
            with open(cmd[cmd.index("--output") + 1], "w") as fh:
                json.dump(report, fh)

            class P:
                returncode = 0
                stdout = ""
                stderr = ""
            return P()
        return fake_run

    def test_errors_abort_the_run(self):
        report = {"pcbs": [{"domains": {"PCB": [
            {"severity": "error", "description": "clearance violation"}]}}]}
        orig = self.studio.subprocess.run
        self.studio.subprocess.run = self._fake_run(report)
        try:
            with tempfile.TemporaryDirectory() as d:
                with self.assertRaises(SystemExit):
                    self.studio.run_drc("board.kicad_pcb", d)
        finally:
            self.studio.subprocess.run = orig

    def test_clean_board_continues(self):
        report = {"pcbs": [{"domains": {"PCB": [
            {"severity": "warning", "description": "via dangling"}]}}]}
        orig = self.studio.subprocess.run
        self.studio.subprocess.run = self._fake_run(report)
        try:
            with tempfile.TemporaryDirectory() as d:
                errors, warnings = self.studio.run_drc("board.kicad_pcb", d)
                self.assertEqual(errors, [])
                self.assertEqual(len(warnings), 1)
        finally:
            self.studio.subprocess.run = orig

    def test_kicad_cli_failure_aborts(self):
        orig = self.studio.subprocess.run

        def fake_run(cmd, **kw):
            class P:
                returncode = 3
                stdout = ""
                stderr = "Failed to load board"
            return P()
        self.studio.subprocess.run = fake_run
        try:
            with tempfile.TemporaryDirectory() as d:
                with self.assertRaises(SystemExit):
                    self.studio.run_drc("board.kicad_pcb", d)
        finally:
            self.studio.subprocess.run = orig


class TestMachineFrameOrigin(unittest.TestCase):
    """The studio computes the aux origin from the plotted outline extent."""

    def setUp(self):
        import studio
        self.studio = studio

    def _gerber(self, d, x0, y0, x1, y1):
        """A minimal RS-274X file spanning the given integer-coordinate range."""
        path = os.path.join(d, "board-Edge_Cuts.gm1")
        with open(path, "w") as fh:
            fh.write("G04 test*\n"
                     "%FSLAX46Y46*%\n"
                     "%MOMM*\n"
                     "G01X{}Y{}D02*\n"
                     "G01X{}Y{}D01*\n".format(x0, y0, x1, y1))
        return path

    def test_positive_y_board_gets_bottom_left_origin(self):
        # posboard-style: plotted X 25..65, Y -51..-26 (KiCad file Y 26..51)
        # -> file-space bottom-left is (25, 51).
        with tempfile.TemporaryDirectory() as d:
            path = self._gerber(d, 25_000_000, -51_000_000, 65_000_000, -26_000_000)
            ox, oy = self.studio.outline_origin(path)
            self.assertAlmostEqual(ox, 25.0, places=6)
            self.assertAlmostEqual(oy, 51.0, places=6)

    def test_house_convention_board_origin_is_zero(self):
        # pcb-test-gen style: plotted X 0..40, Y 0..25 -> origin (0, 0).
        with tempfile.TemporaryDirectory() as d:
            path = self._gerber(d, 0, 0, 40_000_000, 25_000_000)
            ox, oy = self.studio.outline_origin(path)
            self.assertAlmostEqual(ox, 0.0, places=6)
            self.assertAlmostEqual(oy, 0.0, places=6)

    def test_origin_nm_is_exact_at_gerber_precision(self):
        import normalize_origin
        self.assertEqual(normalize_origin.origin_nm(25.0, 89.5),
                         (25_000_000, 89_500_000))
        self.assertEqual(normalize_origin.origin_nm(0.000001, -0.000002),
                         (1, -2))


class TestPathResolution(unittest.TestCase):
    """-p/-o: absolute paths pass through, relative ones hang off the root."""

    def setUp(self):
        import studio
        self.studio = studio

    def test_absolute_passes_through(self):
        self.assertEqual(self.studio.resolve("/in/board.kicad_pcb"),
                         "/in/board.kicad_pcb")

    def test_relative_uses_project_root(self):
        old = os.environ.get("STUDIO_ROOT")
        os.environ["STUDIO_ROOT"] = "/srv/proj"
        try:
            self.assertEqual(self.studio.resolve("board.kicad_pro"),
                             "/srv/proj/board.kicad_pro")
            self.assertEqual(self.studio.resolve("gerber"), "/srv/proj/gerber")
        finally:
            if old is None:
                del os.environ["STUDIO_ROOT"]
            else:
                os.environ["STUDIO_ROOT"] = old

    def test_container_default_root_is_in(self):
        # inside the image /in exists -> the one-mount contract
        if os.path.isdir("/in"):
            self.assertEqual(self.studio.project_root(), "/in")


class TestExportCommands(unittest.TestCase):
    """export_gerbers.py builds kicad-cli commands (legacy shape on hosts
    without kicad-cli; the image probes the real install at runtime)."""

    def test_legacy_shape_without_kicad_cli(self):
        import export_gerbers
        cmds = export_gerbers.build_commands("/b/board.kicad_pcb", "/tmp/xyz")
        self.assertEqual(len(cmds), 2)
        self.assertIn("gerber", cmds[0])
        self.assertIn(export_gerbers.DEFAULT_ORIGIN_FLAG, cmds[0])
        self.assertIn("drill", cmds[1])
        self.assertIn(export_gerbers.DEFAULT_ORIGIN_FLAG, cmds[1])


if __name__ == "__main__":
    unittest.main(verbosity=2)
