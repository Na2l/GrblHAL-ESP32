#!/bin/sh
# Image entrypoint. Two modes:
#
#   -p/--project <board|folder> -o/--out <dir>   KiCad project mode:
#       DRC gate -> machine-frame normalise + export -> FlatCAM toolpath ->
#       verify (studio.py; kicad-cli is in this image).  The project is
#       mounted at /in; relative -p/-o resolve against it, so the output
#       lands inside the mounted project.
#
#   --top ... --bottom ... --drill ... --outline ... --out <dir>
#       legacy gerber mode: pre-exported Gerbers straight to FlatCAM.
#
# FlatCAM lives in this image, so always use the local runner - no nested
# docker. /usr/local/bin/flatcam is the base image's wrapper around the
# FlatCAM Evo venv.
case "$1" in
    -p|--project)
        exec python3 /opt/toolpath/studio.py "$@" ;;
    *)
        exec python3 /opt/toolpath/flatcam_gen.py --runner local \
            --flatcam /usr/local/bin/flatcam "$@" ;;
esac