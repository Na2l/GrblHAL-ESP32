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


if __name__ == "__main__":
    unittest.main(verbosity=2)
