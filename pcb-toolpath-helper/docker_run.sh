#!/bin/sh
# Run the pcb-toolpath image against host files on Docker daemons where bind
# mounts do not share the filesystem (they appear empty inside the container,
# which is the case in some CI/agent setups). Files are moved with docker cp,
# which always works. On a normal Docker host you can instead use plain
# -v mounts:
#   docker run --rm -v gerbers:/in:ro -v outdir:/out pcb-toolpath:latest \
#       --top /in/F_Cu.gtl --bottom /in/B_Cu.gbl --drill /in/board.drl \
#       --outline /in/Edge_Cuts.gm1 --out /out
#
# Usage:
#   ./docker_run.sh <image> <host-out-dir> \
#       --top F_Cu.gtl --bottom B_Cu.gbl --drill board.drl \
#       --outline board-Edge_Cuts.gm1 [extra flatcam_gen.py args]
#
# <host-out-dir> receives the project folder contents (run_flatcam.tcl,
# top.nc, drills.nc, profile.nc, ...). Extra args pass through to
# flatcam_gen.py (e.g. --single-sided, --two-sided, --passes 1, --dry-run).
# File names with spaces are not supported.
set -eu

IMAGE="${1:?usage: docker_run.sh <image> <host-out-dir> --top ... --bottom ... --drill ... --outline ...}"
OUT="${2:?missing host output directory}"
shift 2

NEWARGS=""
FILES=""
while [ $# -gt 0 ]; do
    case "$1" in
        --top|--bottom|--drill|--outline)
            [ -f "${2:?missing file for $1}" ] || { echo "not a file: $2" >&2; exit 1; }
            FILES="$FILES $2"
            NEWARGS="$NEWARGS $1 /in/$(basename "$2")"
            shift 2 ;;
        --out)
            shift 2 ;;                       # the host out dir replaces it
        --out=*)
            shift ;;
        *)
            NEWARGS="$NEWARGS $1"
            shift ;;
    esac
done
[ -n "$FILES" ] || { echo "no input files given (--top/--bottom/--drill/--outline)" >&2; exit 1; }

NAME="pcb-toolpath-$$-$(date +%s)"
docker run -d --name "$NAME" --entrypoint sleep "$IMAGE" 3600 >/dev/null
trap 'docker rm -f "$NAME" >/dev/null 2>&1 || true' EXIT

docker exec "$NAME" mkdir -p /in /out
for f in $FILES; do
    docker cp "$f" "$NAME:/in/" >/dev/null
done
# Fail loudly if inputs did not arrive (the silent-empty-mount failure mode).
docker exec "$NAME" sh -c 'for f in /in/*; do
    [ -s "$f" ] || { echo "input missing or empty in container: $f" >&2; exit 1; }
done'

mkdir -p "$OUT"
RC=0
docker exec "$NAME" /opt/toolpath/entrypoint.sh $NEWARGS --out /out || RC=$?
# Copy results out even on failure: run_flatcam.tcl is there for debugging.
docker cp "$NAME:/out/." "$OUT/" 2>/dev/null || \
    echo "WARN could not copy results out of $NAME" >&2
echo "results: $OUT"
exit $RC