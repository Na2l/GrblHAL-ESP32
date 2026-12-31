#!/usr/bin/env python3
"""PCB studio mode: a KiCad project in, the wizard toolpath folder out.

In the container the project is mounted at /in (one mount) and relative
-p/-o resolve against it, so the output lands inside the mounted project:

    docker run --rm -u "$(id -u):$(id -g)" -v /path/project:/in \\
        pcb-toolpath:latest -p board.kicad_pro -o gerber

Directly (host or docker cp workflow), absolute or relative paths work:

    studio.py -p /in/board.kicad_pcb -o /out/project [flatcam args]
    studio.py -p /in/project-folder -o /out/project --dry-run

Steps, fail-closed (each one stops the run on failure):

  1. locate the board: --project is a .kicad_pcb file or a folder holding
     exactly one .kicad_pcb; a sibling .kicad_pro is reported but the DRC
     runs on the board file (kicad-cli rejects project files).
  2. machine frame: probe the outline's absolute extent, set the board's
     drill/place (aux) origin to its bottom-left corner in a scratch copy
     and REFILL its zones (normalize_origin.py, via KiCad's python).
  3. DRC gate on that scratch copy - the exact file that is exported:
     ``kicad-cli pcb drc --format json --severity-all``. Any *error*
     violation aborts before anything is exported; warnings are printed but
     do not block. Then export Gerbers
     (F.Cu, B.Cu, Edge.Cuts) + one merged Excellon drill relative to that
     origin — any board lands in the machine frame, no GUI prep needed.
     check_frame.py re-checks the result before anything is machined.
  4. toolpath: flatcam_gen.py turns those into the wizard contract
     (top.nc, drills.nc, profile.nc; bottom.nc + adrills.nc on two-sided
     boards). 1- vs 2-layer is auto-detected from the copper draw counts.
  5. verify: flatcam_gen.py ends with verify.py, whose exit code is ours.

Anything studio.py does not recognise is passed through to flatcam_gen.py
(e.g. --passes, --cutout-tool, --dry-run).
"""
import argparse
import glob
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import export_gerbers  # noqa: E402


def find_project(path):
    """Return (board, project) for a --project argument.

    board   = the .kicad_pcb file
    project = the sibling .kicad_pro if there is one, else None

    --project accepts a .kicad_pcb, a .kicad_pro (its sibling board is used)
    or a folder holding exactly one board.
    """
    if os.path.isdir(path):
        boards = sorted(glob.glob(os.path.join(path, "*.kicad_pcb")))
        if not boards:
            sys.exit("no .kicad_pcb board in %s" % path)
        if len(boards) > 1:
            sys.exit("folder %s holds several boards (%s); point --project at one "
                     ".kicad_pcb file" % (path, ", ".join(os.path.basename(b) for b in boards)))
        board = boards[0]
    elif path.endswith(".kicad_pro") and os.path.isfile(path):
        board = path[:-len(".kicad_pro")] + ".kicad_pcb"
        if not os.path.isfile(board):
            sys.exit("no .kicad_pcb board next to %s" % path)
        return board, os.path.abspath(path)
    elif path.endswith(".kicad_pcb") and os.path.isfile(path):
        board = os.path.abspath(path)
    else:
        sys.exit("--project must be a .kicad_pcb or .kicad_pro file, or a folder "
                 "with one board: %s — in the container the project is mounted "
                 "at /in and relative -p/-o resolve against it; if the file "
                 "exists on the host it is not visible inside the container, "
                 "so check the -v mount (a single '-v /path' with no :target "
                 "does NOT bind the host directory)" % path)
    project = board[:-len(".kicad_pcb")] + ".kicad_pro"
    return board, (project if os.path.isfile(project) else None)


def drc_command(target, report_path):
    """The kicad-cli DRC invocation: JSON report, every severity.

    No --refill-zones: the target is the normalised board, whose zones
    normalize_origin.py has already refilled and SAVED - the DRC checks exactly the
    fill that is exported (--refill-zones without --save-board checked an in-memory
    refill and threw it away, while the export shipped the stale stored fill)."""
    return ["kicad-cli", "pcb", "drc",
            "--format", "json", "--severity-all",
            "--output", report_path, target]


def count_violations(node, errors, warnings):
    """Recursively count DRC violations by severity in a kicad-cli JSON report."""
    if isinstance(node, dict):
        sev = node.get("severity")
        if sev == "error":
            errors.append(node.get("description") or node.get("message") or "?")
        elif sev == "warning":
            warnings.append(node.get("description") or node.get("message") or "?")
        for value in node.values():
            count_violations(value, errors, warnings)
    elif isinstance(node, list):
        for item in node:
            count_violations(item, errors, warnings)


def parse_drc_report(path):
    """(errors, warnings) from a kicad-cli json DRC report."""
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        report = json.load(fh)
    errors, warnings = [], []
    count_violations(report, errors, warnings)
    return errors, warnings


def run_drc(target, gerber_dir):
    """Run the DRC gate. Returns (errors, warnings); exits on kicad-cli failure."""
    report_path = os.path.join(gerber_dir, "drc.json")
    cmd = drc_command(target, report_path)
    print("DRC gate:", " ".join(cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.stdout:
        print(proc.stdout, end="")
    if proc.returncode != 0:
        sys.exit("kicad-cli drc failed (rc=%d):\n%s" % (proc.returncode, proc.stderr))
    if not os.path.isfile(report_path):
        sys.exit("kicad-cli drc wrote no report at %s" % report_path)
    errors, warnings = parse_drc_report(report_path)
    print("DRC: %d error(s), %d warning(s)" % (len(errors), len(warnings)))
    for msg in errors[:20]:
        print("  ERROR:", msg)
    for msg in warnings[:10]:
        print("  warn :", msg)
    if len(errors) > 20:
        print("  ... %d more errors (full report: %s)" % (len(errors) - 20, report_path))
    if errors:
        sys.exit("DRC gate FAILED: %d error(s) - fix the board (or the report above) "
                 "and run again; nothing was exported." % len(errors))
    return errors, warnings


def default_gerber_dir():
    for base in ("/work", "/tmp", os.getcwd()):
        cand = os.path.join(base, "gerbers")
        try:
            os.makedirs(cand, exist_ok=True)
            return cand
        except OSError:
            continue
    sys.exit("cannot create a gerbers folder (tried /work/gerbers, /tmp/gerbers "
             "and %s/gerbers)" % os.getcwd())


def exported_files(gerber_dir):
    """Locate the exported copper/outline/drill files by kicad-cli naming."""
    def one(pattern):
        hits = sorted(glob.glob(os.path.join(gerber_dir, pattern)))
        return hits[0] if hits else None

    files = {
        "top": one("*-F_Cu.gtl"),
        "bottom": one("*-B_Cu.gbl"),
        "outline": one("*-Edge_Cuts.gm1"),
        "drill": one("*.drl"),
    }
    missing = [k for k in ("outline", "drill") if not files[k]]
    if missing:
        sys.exit("export incomplete, missing %s in %s" % (", ".join(missing), gerber_dir))
    if not files["top"] and not files["bottom"]:
        sys.exit("export produced no copper Gerber in %s" % gerber_dir)
    return files


def build_flatcam_args(files, out, extra):
    """The sys.argv for flatcam_gen.main() from the exported files (+ passthrough).

    First element is the script path (sys.argv shape, no interpreter), since
    studio.py calls flatcam_gen.main() in-process after setting sys.argv.
    """
    argv = [os.path.join(HERE, "flatcam_gen.py"),
            "--runner", "local", "--flatcam", "/usr/local/bin/flatcam",
            "--drill", files["drill"], "--outline", files["outline"],
            "--out", out]
    if files.get("top"):
        argv += ["--top", files["top"]]
    if files.get("bottom"):
        argv += ["--bottom", files["bottom"]]
    return argv + list(extra)


def outline_origin(gerber_path):
    """(x, y) mm: the bottom-left of the plotted outline in KiCad file space.

    Gerber Y is the KiCad file Y flipped, so a plotted outline spanning
    X x0..x1, Y y0..y1 comes from a file-space outline X x0..x1,
    Y -y1..-y0.  The machine-frame aux origin is that outline's bottom-left
    corner in file space: (x0, -y0).
    """
    import check_frame
    xs, ys = check_frame.parse_gerber_xy(gerber_path)
    if not xs or not ys:
        sys.exit("outline Gerber %s has no plot commands" % gerber_path)
    return min(xs), -min(ys)


def kicad_python():
    """KiCad's own interpreter - it carries the pcbnew bindings."""
    cand = "/opt/kicad/usr/bin/python3.11"
    return cand if os.path.exists(cand) else sys.executable


def project_root():
    """The root the relative -p/-o paths resolve against.

    In the container the project is mounted at /in (the one-mount contract),
    so relative paths mean "inside the project".  On a host without /in, the
    current directory is the root.  STUDIO_ROOT overrides everything.
    """
    root = os.environ.get("STUDIO_ROOT")
    if root:
        return root
    return "/in" if os.path.isdir("/in") else os.getcwd()


def resolve(path):
    """Absolute paths pass through; relative ones hang off the project root."""
    if os.path.isabs(path):
        return path
    return os.path.join(project_root(), path)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 add_help=True)
    ap.add_argument("-p", "--project", required=True,
                    help="KiCad project: a .kicad_pcb/.kicad_pro or a folder "
                         "holding one.  Relative paths resolve against the "
                         "project mount (/in in the container).")
    ap.add_argument("-o", "--out", required=True,
                    help="wizard project folder to create; relative paths "
                         "resolve against the project root, so the output "
                         "lands inside the mounted project (e.g. -o gerber)")
    ap.add_argument("--gerbers-dir", default=None,
                    help="where to export Gerbers/drill (default /work/gerbers)")
    ap.add_argument("--dry-run", action="store_true",
                    help="print the DRC + export commands and the flatcam plan, run nothing")
    args, extra = ap.parse_known_args(argv)

    project_arg = resolve(args.project)
    out = resolve(args.out)
    board, project = find_project(project_arg)
    print("board  :", board)
    print("project:", project or "(none - board-level rules)")
    print("out    :", out)

    gerber_dir = args.gerbers_dir or default_gerber_dir()
    os.makedirs(gerber_dir, exist_ok=True)
    stem = os.path.splitext(os.path.basename(board))[0]

    # kicad-cli pcb drc takes the board file (a .kicad_pro path is rejected
    # with "Unknown file type" on KiCad 10); the project is only reported.
    drc_target = os.path.join(gerber_dir, os.path.basename(board))   # the normalised copy
    if args.dry_run:
        print("(DRC runs after normalisation, on the normalised board)")
        print(" ".join(drc_command(drc_target, os.path.join(gerber_dir, "drc.json"))))
        print("frame probe: kicad-cli pcb export %s --output %s --layers Edge.Cuts %s"
              % (export_gerbers.gerber_subcommand(), gerber_dir, board))
        print("normalise  : %s normalize_origin.py %s --origin-x <outline bottom-left X> "
              "--origin-y <outline bottom-left Y> --out %s"
              % (kicad_python(), board, os.path.join(gerber_dir, os.path.basename(board))))
        for c in export_gerbers.build_commands(board, gerber_dir):
            print(" ".join(c))
        plan = {"top": stem + "-F_Cu.gtl", "bottom": stem + "-B_Cu.gbl",
                "outline": stem + "-Edge_Cuts.gm1", "drill": stem + ".drl"}
        print("toolpath plan:",
              " ".join([sys.executable] +
                       build_flatcam_args({k: os.path.join(gerber_dir, v)
                                            for k, v in plan.items()},
                                           out, ["--dry-run"] + extra)))
        return 0

    # 1. Frame probe: export the outline in absolute coordinates and read its
    #    extent - the board's real placement in KiCad space, whatever the
    #    author's origin happens to be.
    probe = ["kicad-cli", "pcb", "export", export_gerbers.gerber_subcommand(),
             "--output", gerber_dir, "--layers", "Edge.Cuts", board]
    print("frame probe:", " ".join(probe))
    proc = subprocess.run(probe)
    if proc.returncode != 0:
        sys.exit("outline probe export failed (rc=%d)" % proc.returncode)
    ox, oy = outline_origin(os.path.join(gerber_dir, stem + "-Edge_Cuts.gm1"))
    print("machine-frame origin: (%.6f, %.6f) mm (outline bottom-left)" % (ox, oy))

    # 2. Normalise: set the board's drill/place origin to that corner in a
    #    scratch copy (the original is never touched), so kicad-cli plots
    #    relative to the machine frame.
    norm_board = os.path.join(gerber_dir, os.path.basename(board))
    norm_cmd = [kicad_python(), os.path.join(HERE, "normalize_origin.py"), board,
                "--origin-x", repr(ox), "--origin-y", repr(oy), "--out", norm_board]
    print("normalise:", " ".join(norm_cmd))
    proc = subprocess.run(norm_cmd)
    if proc.returncode != 0:
        sys.exit("origin normalisation failed (rc=%d)" % proc.returncode)

    # 2b. DRC gate on the NORMALISED board: the zones it checks are the zones that
    #     are exported (normalize_origin.py refilled and saved them).
    run_drc(norm_board, gerber_dir)

    # 3. Real export from the normalised board: gerbers with
    #    --use-drill-file-origin and drill with --drill-origin plot, both now
    #    relative to the bottom-left corner.
    for c in export_gerbers.build_commands(norm_board, gerber_dir):
        print("export:", " ".join(c))
        proc = subprocess.run(c)
        if proc.returncode != 0:
            sys.exit("export step failed (rc=%d): %s" % (proc.returncode, " ".join(c)))

    # export_gerbers.py runs check_frame.py after a real export; do it here too
    # when build_commands is reused directly.
    print("verifying the exported frame ...")
    frame_rc = subprocess.run([sys.executable, os.path.join(HERE, "check_frame.py"),
                               gerber_dir]).returncode
    if frame_rc != 0:
        sys.exit("exported folder is NOT in the machine frame (see check_frame.py above)")
    print("frame verified.")

    files = exported_files(gerber_dir)
    for k, v in files.items():
        print("%-8s: %s" % (k, v or "(not exported - no copper on that layer)"))

    # flatcam_gen.py runs the toolpath generation and ends with verify.py;
    # its exit code is the container's verdict.
    sys.argv = build_flatcam_args(files, out, extra)
    print("toolpath:", " ".join(sys.argv))
    import flatcam_gen
    return flatcam_gen.main()


if __name__ == "__main__":
    sys.exit(main())