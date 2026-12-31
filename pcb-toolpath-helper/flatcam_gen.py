#!/usr/bin/env python3
"""Generate the PCB wizard project folder (top/bottom/drills/profile .nc)
from Gerber + Excellon files using FlatCAM, then post-process and validate it.

    python3 flatcam_gen.py --top F_Cu.gbr --bottom B_Cu.gbr \
        --drill board.drl --outline Edge_Cuts.gbr --out ./projects/3018-board

The output contract is docs/pcb-wizard.md.

FlatCAM is driven the way it is actually usable headless - the Tcl shell:

    flatcam.py --headless --shellfile=<script>

and the script is written into the project folder as `run_flatcam.tcl`, so it
can be inspected, edited and re-run. Two runners are supported:

  * `--runner local`  - a FlatCAM install on this machine
                        (`--flatcam /opt/flatcam/flatcam.py`, default `flatcam`)
  * `--runner docker` - the FlatCAM Evo image (default `flatcam:latest`),
                        files copied in/out with `docker cp` so it also works
                        against a daemon that does not share the filesystem

`--runner auto` (default) picks local if a FlatCAM binary is found, else docker
if the image exists, else just writes the script.

FlatCAM option names differ between builds; the ones used here were verified
against FlatCAM Evo v1.09 (the `flatcam:latest` image) - see
`docs/pcb-wizard.md` and the notes in pcb-toolpath-helper/README.md.
"""
import argparse
import math
import os
import shutil
import subprocess
import sys
import uuid

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import postprocess  # noqa: E402  (local helper module)

PHASES = ("top", "bottom", "drills", "profile")

# ---- toolpath check (FlatCAM milledcheck) -------------------------------------------------
# After each isolation job, FlatCAM sweeps the job's real cutter over the copper and reports,
# per net (from the Gerber's X2 %TO.N labels), what the milled board would look like. These
# kinds fail the run - nothing is shipped. sliver / source_conflict fire on clean boards too
# and are reported but never gate.
MILLCHECK_FAIL = ("short", "open", "cut_copper", "copper_removed", "thin_neck")
MILLCHECK_REPORT = "milledcheck_%s.txt"


def gerber_has_nets(path):
    """True if the Gerber carries X2 net labels (%TO.N): without them the short check is blind."""
    if not path:
        return False
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return "%TO.N," in fh.read()
    except OSError:
        return False


def parse_milledcheck(text):
    """(counts, failures) from a milledcheck report. failures is a list of finding lines that
    gate; a report without a 'Findings:' line counts as a failure (nothing was verified)."""
    import re
    counts = {}
    m = re.search(r"^Findings:\s*(.*)$", text or "", re.M)
    if not m:
        return counts, ["milledcheck produced no Findings line"]
    for kind, n in re.findall(r"(\w+)=(\d+)", m.group(1)):
        counts[kind] = int(n)
    failures = []
    for kind in MILLCHECK_FAIL:
        if counts.get(kind, 0):
            lines = [ln for ln in text.splitlines() if ln.startswith(kind + " at ")]
            failures.append("%s=%d" % (kind, counts[kind]))
            failures.extend("  " + ln for ln in lines[:15])
            if len(lines) > 15:
                failures.append("  ... %d more %s" % (len(lines) - 15, kind))
    return counts, failures


def vbit_diameter(tip_dia, angle_deg, depth):
    """Cut width of a V-bit at `depth`: tip + 2 * |depth| * tan(angle/2).

    The width depends on the depth, so a diameter computed for one depth is
    wrong for another (a 30 deg bit with a 0.1 mm tip is 0.1536 mm wide at
    -0.1 mm and 0.1804 mm at -0.15 mm). Always derive it from the depth the
    job actually cuts.
    """
    return tip_dia + 2 * abs(depth) * math.tan(math.radians(angle_deg / 2))


def gerber_draws(path):
    """Number of draw/flash commands (D01/D02/D03) plus region fills."""
    if not path:
        return 0
    try:
        text = open(path, "r", errors="ignore").read()
    except OSError:
        return 0
    return len(__import__("re").findall(r"D0[123]\*", text)) + text.count("G36")


def is_single_sided(top_draws, bottom_draws, forced=None):
    """Decide whether the board has copper on one side only.

    A THT board still carries pads on both layers, so "top has commands" is not
    the test: the copper side is the one with the tracks. When one layer has less
    than a quarter of the other's draw commands, it is pads only - a one-sided
    board. `forced` (True/False) overrides the guess.
    """
    if forced is not None:
        return forced
    if top_draws <= 0:
        return True
    if bottom_draws <= 0:
        return False
    return top_draws * 4 < bottom_draws


def tcl_script(paths, out_dir, opts):
    """FlatCAM Tcl for the four phases.

    ``paths``/``out_dir`` are paths *inside* whichever runner executes this, so
    the same builder serves both the local and the container case.
    """
    lines = ["# FlatCAM Tcl generated by pcb-toolpath-helper/flatcam_gen.py",
             "# Contract: docs/pcb-wizard.md. Edit and re-run if a step fails.",
             ""]

    # main() decides this once (single vs two sided, which layer has the copper);
    # fall back to computing it here if the module is used directly.
    single = getattr(opts, "single_used", None)
    copper = getattr(opts, "copper_used", None)
    if single is None or copper is None:
        top_draws = gerber_draws(paths.get("top"))
        bottom_draws = gerber_draws(paths.get("bottom"))
        single = is_single_sided(top_draws, bottom_draws,
                                 True if getattr(opts, "single_sided", False)
                                 else (False if getattr(opts, "two_sided", False) else None)) \
                 or not paths.get("bottom")
        want = getattr(opts, "copper", "auto")
        copper = "top"
        if single and paths.get("bottom") and (want == "bottom" or
                                              (want == "auto" and bottom_draws > top_draws * 2)):
            copper = "bottom"

    if paths.get("top"):
        lines += ["open_gerber %s -outname top" % paths["top"]]
    if paths.get("bottom"):
        lines += ["open_gerber %s -outname bottom" % paths["bottom"]]
    if paths.get("drill"):
        lines += ["open_excellon %s -outname drills" % paths["drill"]]
    if paths.get("outline"):
        lines += ["open_gerber %s -outname profile" % paths["outline"]]
    lines.append("")

    if single and copper == "top" and paths.get("bottom"):
        # the bottom object is the copper side but is machined first: keep it
        # unmirrored, exactly as the Gerber plots it
        pass

    if paths.get("bottom") and opts.mirror_bottom and not single:
        # Bottom copper is machined after the board is flipped about X.
        box = " -box profile" if paths.get("outline") else ""
        lines += ["mirror bottom -axis X%s" % box]
        if opts.mirror_drills:
            lines += ["mirror drills -axis X%s" % box]

    src = copper if single else "top"

    lines += [
        "",
        "isolate %(src)s %(isotool)s -passes %(passes)s -overlap %(overlap)s -iso_type 2 "
        "-clear_leftovers 1 -combine 1 -outname %(src)s_iso",
        "cncjob %(src)s_iso -dia %(isodia)s -z_cut %(zcut)s -z_move %(zmove)s -feedrate %(feed)s "
        "-feedrate_z %(feedz)s -pp default -outname %(src)s_cnc",
        "write_gcode %%(src)s_cnc %s/top.nc" % out_dir,
    ] + _milledcheck_tcl("%(src)s", "%(src)s_cnc", out_dir, "top")

    if paths.get("bottom") and not single:
        lines += [
            "isolate bottom %(isotool)s -passes %(passes)s -overlap %(overlap)s -iso_type 2 "
            "-clear_leftovers 1 -combine 1 -outname bottom_iso",
            "cncjob bottom_iso -dia %(isodia)s -z_cut %(zcut)s -z_move %(zmove)s -feedrate %(feed)s "
            "-feedrate_z %(feedz)s -pp default -outname bottom_cnc",
            "write_gcode bottom_cnc %s/bottom.nc" % out_dir,
        ] + _milledcheck_tcl("bottom", "bottom_cnc", out_dir, "bottom")

    if paths.get("drill"):
        lines += [
            "drillcncjob drills -drillz %(drillz)s -dpp %(dpp)s -travelz %(travelz)s "
            "-feedrate_z %(feedz)s -spindlespeed %(rpm)d -toolchange 1 -toolchangez %(toolchangez)s "
            "-endxy 0,0 -outname drills_cnc",
            "write_gcode drills_cnc %s/drills.nc" % out_dir,
        ]
        if not single:
            # Two-sided alignment pass (F3): adrills.nc is run BEFORE the flip so the
            # bottom side registers to the top.  The wizard treats it as an extra
            # (its Alignment page is not implemented yet - see docs/TODO.md page 9).
            lines += ["write_gcode drills_cnc %s/adrills.nc" % out_dir]

    if paths.get("outline"):
        lines += [
            "cutout profile -dia %(cutdia)s -margin %(margin)s -gapsize %(gapsize)s -gaps tb "
            "-outname profile_cutout",
            "cncjob profile_cutout -dia %(cutdia)s -z_cut %(cutz)s -dpp %(cutdpp)s -z_move %(zmove)s "
            "-feedrate %(feed)s -feedrate_z %(feedz)s -startz 2 -endz 25 -pp default -outname profile_cnc",
            "write_gcode profile_cnc %s/profile.nc" % out_dir,
        ]

    body = "\n".join(lines) % opts.__dict__
    return body + "\n"


def _milledcheck_tcl(gerber, cncjob, out_dir, phase):
    """Tcl that checks one isolation job and writes its report. The written NC file is read
    back (open_gcode), so the check covers the exact file that ships, not FlatCAM's in-memory
    job. The report is the record; pass/fail is decided in Python (parse_milledcheck)."""
    path = "%s/%s" % (out_dir, MILLCHECK_REPORT % phase)
    shipped = "%s_shipped" % cncjob
    return [
        "open_gcode %s/%s.nc -outname %s" % (out_dir, phase, shipped),
        "set mc_r [milledcheck %s -cncjobs %s -slivers false]" % (gerber, shipped),
        "set mc_f [open %s w]" % path,
        "puts $mc_f $mc_r",
        "close $mc_f",
    ]


def _run(cmd, **kw):
    return subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)


def _docker_available():
    return shutil.which("docker") is not None


def _image_present(image):
    try:
        out = _run(["docker", "images", "-q", image]).stdout.strip()
        return bool(out)
    except Exception:
        return False


def run_local(script, flatcam, out_dir):
    """Run the Tcl script with a FlatCAM install on this machine."""
    interpreter = flatcam if os.access(flatcam, os.X_OK) else sys.executable
    cmd = [interpreter, flatcam, "--headless", "--shellfile=%s" % script] \
        if flatcam.endswith(".py") else [flatcam, "--headless", "--shellfile=%s" % script]
    print("running:", " ".join(cmd))
    return _run(cmd, cwd=out_dir)


def run_docker(script, inputs, out_dir, image):
    """Run the Tcl script in the FlatCAM image, copying files in and out.

    Bind mounts are not used: they silently fail (empty dir) when the docker
    daemon does not share this filesystem, which is the case in some CI/agent
    setups. `docker cp` always works.
    """
    name = "pcb-flatcam-%s" % uuid.uuid4().hex[:8]
    try:
        _run(["docker", "run", "-d", "--name", name, "--entrypoint", "sleep", image, "600"])
        _run(["docker", "exec", name, "mkdir", "-p", "/in", "/out"])

        for src in inputs.values():
            if src:
                _run(["docker", "cp", src, "%s:/in/" % name])
        # Keep the script outside /out so copying the results does not overwrite
        # the (host-path) copy we just wrote next to the project.
        _run(["docker", "exec", "-i", name, "sh", "-c", "cat > /tmp/run_flatcam.tcl"],
             input=script)
        print("running FlatCAM in %s" % image)
        return _run(["docker", "exec", "-e", "HOME=/tmp", name,
                     "/opt/flatcam/venv/bin/python", "/opt/flatcam/flatcam.py",
                     "--headless", "--shellfile=/tmp/run_flatcam.tcl"])
    finally:
        # Copy results out before removing the container.
        try:
            _run(["docker", "cp", "%s:/out/." % name, out_dir])
        except Exception as exc:
            print("WARN could not copy results out of %s: %s" % (name, exc))
        subprocess.run(["docker", "rm", "-f", name], capture_output=True)


def _print_tail(*streams, lines=20):
    for stream in streams:
        if not stream:
            continue
        tail = [ln for ln in stream.splitlines() if ln.strip()][-lines:]
        if tail:
            print("\n".join(tail))


def drill_tools(args):
    """Tool diameters from the source Excellon file, else the single --drill-tool."""
    tools = {}
    if args.drill:
        try:
            with open(args.drill, "r", encoding="utf-8", errors="replace") as fh:
                tools = postprocess.parse_excellon_tools(fh.read())
        except OSError as exc:
            print("WARN cannot read drill file for tool diameters: %s" % exc)
    tools = tools or {1: args.drill_tool}
    # F6 drill discipline: near-identical diameters should be collapsed onto one
    # nominal (one collet each) before export - 0.8/0.85 -> 0.8, 1.0/1.1 -> 1.0.
    dias = sorted(set(tools.values()))
    nominals = postprocess.collapse_diameters(dias)
    if len(nominals) < len(dias):
        print("WARN drill diameters %s contain near-identical values: collapse to %s "
              "(one collet each) in the Excellon before exporting" % (dias, nominals))
    return tools


def tool_descriptions(args, tools):
    """What each phase cuts with, from the parameters this job is generated with.

    Written into the G-code as ``(TOOL: ...)`` so the wizard can show the operator the bit
    the CAM actually used - the V-bit angle included, not just the derived diameter.
    """
    if getattr(args, "isolation_tool", None):
        iso = "flat endmill %.4f mm" % args.isolation_tool
    else:
        iso = ("V-bit %.1f deg, tip %.3f mm, cut %.2f mm deep -> %.4f mm wide"
               % (args.vbit_angle, args.vbit_tip, abs(args.z_cut),
                  vbit_diameter(args.vbit_tip, args.vbit_angle, args.z_cut)))

    if tools:
        drills = ", ".join("%.3f mm" % d for d in sorted(set(tools.values())))
    else:
        drills = "%.3f mm" % args.drill_tool

    profile = "cutout endmill %.3f mm, %.2f mm deep" % (args.cutout_tool, abs(args.cutout_depth))

    return {"top": iso, "bottom": iso, "flip": iso,
            "drills": "drill " + drills, "adrills": "drill " + drills,
            "profile": profile}


def postprocess_outputs(args):
    """Apply the wizard contract (mode words, tool header, SmartPCB markers)."""
    tools = drill_tools(args)
    desc = tool_descriptions(args, tools)
    for phase in PHASES + ("flip", "adrills"):
        path = os.path.join(args.out, phase + ".nc")
        if not os.path.exists(path):
            continue
        changes = postprocess.process_file(path, tools=tools if phase in ("drills", "adrills") else None,
                                           tool=desc.get(phase))
        if phase == "drills":
            # One stop per tool change: FlatCAM puts an M0 after every M6 and the wizard's
            # dialog already stops at the M6, so the M0 is a second, unexplained pause.
            with open(path, "r", encoding="utf-8", errors="replace") as fh:
                text = fh.read()
            stripped = postprocess.strip_m0(text)
            if stripped != text:
                changes.append("stripped M0 double-stops")
                text = stripped
            collapsed, npeck = postprocess.collapse_drill_pecks(text)
            if npeck:
                changes.append("collapsed %d peck cycles to single plunges" % npeck)
                text = collapsed
            if text != open(path, "r", encoding="utf-8", errors="replace").read():
                with open(path, "w", encoding="utf-8") as fh:
                    fh.write(text)
        print("post-processed %s%s" % (path, (": " + ", ".join(changes)) if changes else " (already OK)"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--top", help="top copper Gerber (F_Cu)")
    ap.add_argument("--bottom", help="bottom copper Gerber (B_Cu)")
    ap.add_argument("--two-sided", dest="two_sided", action="store_true",
                    help="machine both copper layers even if one looks pads-only")
    ap.add_argument("--single-sided", dest="single_sided", action="store_true",
                    help="only one copper side: machine the layer that actually has the "
                         "artwork (usually the bottom on a THT board) and skip the flip")
    ap.add_argument("--copper", choices=("auto", "top", "bottom"), default="auto",
                    help="which layer is the copper for a single-sided job (default: "
                         "whichever has more draw commands)")
    ap.add_argument("--drill", help="Excellon drill file")
    ap.add_argument("--outline", help="board outline Gerber (Edge_Cuts)")
    ap.add_argument("--out", required=True, help="project folder to create (the PCB wizard contract)")

    ap.add_argument("--runner", choices=("auto", "local", "docker", "none"), default="auto")
    ap.add_argument("--flatcam", default="flatcam", help="local FlatCAM executable/flatcam.py")
    ap.add_argument("--docker", dest="image", default="flatcam:latest", help="FlatCAM docker image")

    ap.add_argument("--vbit-tip", type=float, default=0.1,
                    help="V-bit tip diameter in mm (FlatCAM derives the cut width)")
    ap.add_argument("--vbit-angle", type=float, default=30.0, help="V-bit angle in degrees")
    ap.add_argument("--isolation-tool", type=float, default=None,
                    help="override: use this flat tool diameter instead of the V-bit geometry")
    ap.add_argument("--passes", type=int, default=2, help="1-2; extra passes only widen the cut")
    ap.add_argument("--overlap", type=float, default=22.0,
                    help="PERCENT of the tool diameter (0-99.99), not a fraction")
    ap.add_argument("--z-cut", type=float, default=-0.1, help="isolation cut depth (mm)")
    ap.add_argument("--drill-depth", type=float, default=-1.7, help="drill depth (mm)")
    ap.add_argument("--drill-tool", type=float, default=0.8, help="fallback drill diameter")
    ap.add_argument("--cutout-tool", type=float, default=3.0, help="outline cutter diameter")
    ap.add_argument("--cutout-depth", type=float, default=-1.8)
    ap.add_argument("--margin", type=float, default=1.0, help="outline margin (mm)")
    ap.add_argument("--feeds", type=float, default=400.0, help="XY feed (mm/min)")
    ap.add_argument("--feed-z", type=float, default=90.0, help="Z feed (mm/min)")
    ap.add_argument("--speed", type=float, default=10000.0, help="spindle RPM")
    ap.add_argument("--travel-z", type=float, default=2.0)
    ap.add_argument("--toolchange-z", type=float, default=25.0)
    ap.add_argument("--mirror-bottom", dest="mirror_bottom", action="store_true", default=True)
    ap.add_argument("--no-mirror-bottom", dest="mirror_bottom", action="store_false")
    ap.add_argument("--mirror-drills", action="store_true", default=False)
    ap.add_argument("--dry-run", action="store_true", help="write run_flatcam.tcl and stop")
    args = ap.parse_args()

    # V-bit geometry: FlatCAM derives the isolation width from the tool shape;
    # cncjob still wants a diameter, so use the width at the actual cut depth
    # (tip + 2 * |z_cut| * tan(angle/2)) - never a value computed for another depth.
    if args.isolation_tool:
        iso_dia = args.isolation_tool
        iso_tool = "-dia %s" % iso_dia
    else:
        iso_dia = vbit_diameter(args.vbit_tip, args.vbit_angle, args.z_cut)
        iso_tool = ("-tool_shape V -vtipdia %s -vtipangle %s -cutz %s"
                    % (args.vbit_tip, args.vbit_angle, args.z_cut))

    if args.overlap < 5:
        print("WARN --overlap is a PERCENTAGE of the tool diameter (0-99.99): %.2f means "
              "%.2f%% - passes will barely touch. 20-25 is the usual value." % (args.overlap, args.overlap))
    if args.passes > 2:
        print("WARN %d passes widen the cut without improving isolation; 1-2 is the "
              "recommended range." % args.passes)


    os.makedirs(args.out, exist_ok=True)
    paths = {k: (os.path.abspath(getattr(args, k)) if getattr(args, k) else None)
             for k in ("top", "bottom", "drill", "outline")}

    # Which layer is the copper that gets machined (single-sided jobs).
    top_draws, bottom_draws = gerber_draws(paths.get("top")), gerber_draws(paths.get("bottom"))
    forced = True if args.single_sided else (False if args.two_sided else None)
    single = is_single_sided(top_draws, bottom_draws, forced) or not paths.get("bottom")
    if single and forced is None and bottom_draws and top_draws * 4 < bottom_draws:
        print("WARN only the bottom copper carries the tracks (%d vs %d draw commands): "
              "treating this as a single-sided board and machining B_Cu as the first side. "
              "Use --two-sided to machine both." % (top_draws, bottom_draws))
    copper = "top"
    if single:
        if args.copper == "bottom" or (args.copper == "auto" and bottom_draws > top_draws * 2):
            copper = "bottom" if paths.get("bottom") else "top"
    args.copper_used = copper
    args.single_used = single



    # Tcl template placeholders
    args.__dict__.update({
        "isotool": iso_tool, "isodia": iso_dia, "zcut": args.z_cut, "zmove": 0.8,
        "feed": args.feeds, "feedz": args.feed_z, "drillz": args.drill_depth,
        "dpp": 0.5, "travelz": args.travel_z, "rpm": int(args.speed),
        "toolchangez": args.toolchange_z, "cutdia": args.cutout_tool,
        "cutz": args.cutout_depth, "margin": args.margin, "gapsize": 3,
        "overlap": args.overlap, "passes": args.passes,
        "src": args.copper_used,
        # F5: the profile is cut multidepth on 1.6 mm FR4 (0.6 mm per pass),
        # distinct from the drill job's depth-per-pass.
        "cutdpp": 0.6,
    })

    if not any([args.top, args.bottom, args.drill, args.outline]):
        sys.exit("give at least one of --top/--bottom/--drill/--outline")

    if single:
        print("single-sided: copper = %s layer (%d vs %d draw commands)"
              % (copper, top_draws if copper == "top" else bottom_draws,
                 bottom_draws if copper == "top" else top_draws))

    runner = args.runner
    if runner == "auto":
        runner = "local" if shutil.which(args.flatcam) else ("docker" if _docker_available() and _image_present(args.image) else "none")

    if runner == "docker":
        script = tcl_script({k: "/in/" + os.path.basename(v) if v else None for k, v in paths.items()},
                            "/out", args)
    else:
        script = tcl_script(paths, os.path.abspath(args.out), args)

    script_path = os.path.join(args.out, "run_flatcam.tcl")
    with open(script_path, "w", encoding="utf-8") as fh:
        fh.write(script)
    print("wrote", script_path)
    print("runner:", runner)

    if args.dry_run or runner == "none":
        if runner == "none":
            print("No FlatCAM found (local binary nor %s image). Run the script where "
                  "FlatCAM is installed:\n  flatcam.py --headless --shellfile=%s"
                  % (args.image, script_path))
        return 0

    try:
        if runner == "docker":
            proc = run_docker(script, paths, os.path.abspath(args.out), args.image)
        else:
            proc = run_local(script_path, args.flatcam, os.path.abspath(args.out))
    except subprocess.CalledProcessError as exc:
        print("FlatCAM failed (exit %s)" % exc.returncode)
        _print_tail(exc.stdout, exc.stderr)
        print("(the script is at %s - edit and re-run it)" % script_path)
        return 1

    # FlatCAM's Tcl shell exits 0 even when a command failed, so the output
    # files are the real success criterion.
    expected = [p for p, src in (("top", args.top), ("bottom", args.bottom),
                                 ("drills", args.drill), ("profile", args.outline)) if src]
    if single:
        # one job: the copper is written as top.nc whatever layer it came from
        expected = [p for p in expected if p != "bottom"]
        if args.top or args.bottom:
            if "top" not in expected:
                expected.insert(0, "top")
    elif args.drill:
        # two-sided: the alignment pass (adrills.nc) is produced alongside drills.nc
        expected.append("adrills")
    missing = [p for p in expected if not os.path.exists(os.path.join(args.out, p + ".nc"))]
    if missing:
        print("FlatCAM did not produce: %s" % ", ".join(p + ".nc" for p in missing))
        _print_tail(proc.stdout, proc.stderr)
        print("(the script is at %s - edit and re-run it)" % script_path)
        return 1

    # Toolpath check: the milled copper must keep every net separate and every net whole.
    # Gate BEFORE anything is post-processed or verified; a failure deletes the NC files so
    # a bad toolpath can never be picked up and cut.
    iso_phases = ["top"] if single else ["top"] + (["bottom"] if args.bottom else [])
    iso_src = {"top": paths.get(copper if single else "top"), "bottom": paths.get("bottom")}
    gate_fail = []
    for phase in iso_phases:
        if not gerber_has_nets(iso_src.get(phase)):
            gate_fail.append("%s: the copper Gerber has no X2 net labels (%%TO.N) - the short check "
                             "would be blind; export with X2 attributes (KiCad default, no --no-x2)" % phase)
            continue
        rpath = os.path.join(args.out, MILLCHECK_REPORT % phase)
        try:
            with open(rpath, "r", encoding="utf-8", errors="replace") as fh:
                rtext = fh.read()
        except OSError:
            gate_fail.append("%s: no milledcheck report (%s)" % (phase, rpath))
            continue
        counts, failures = parse_milledcheck(rtext)
        print("toolpath check %s: %s" % (phase, ", ".join("%s=%d" % kv for kv in sorted(counts.items()))
                                         or "no findings line"))
        gate_fail += ["%s: %s" % (phase, f) if not f.startswith("  ") else f for f in failures]
    if gate_fail:
        print("TOOLPATH CHECK FAILED - the milled board would not match the design:")
        print("\n".join(gate_fail))
        for name in os.listdir(args.out):
            if name.endswith(".nc"):
                os.remove(os.path.join(args.out, name))
        print("no NC files were kept (the reports %s are in %s)" % (MILLCHECK_REPORT % "*", args.out))
        return 1

    postprocess_outputs(args)

    helper = os.path.dirname(os.path.abspath(__file__))
    return subprocess.call([sys.executable, os.path.join(helper, "verify.py"), args.out])


if __name__ == "__main__":
    sys.exit(main())
