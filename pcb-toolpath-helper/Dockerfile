# Self-contained PCB studio image: KiCad headless + FlatCAM Evo + helpers.
#
# Input : a KiCad project (folder with .kicad_pro/.kicad_pcb, or a .kicad_pcb)
#         OR pre-exported copper Gerbers + merged Excellon drill + Edge.Cuts.
# Output: the PCB-wizard project folder (top.nc, drills.nc, profile.nc,
#         plus bottom.nc/adrills.nc on two-sided boards), validated by
#         verify.py before the container exits (fail-closed).
#
# Build (needs the FlatCAM base image, see Dockerfile.flatcam):
#     docker build -t pcb-toolpath:latest .
#
# Run, project mode — one mount: the project root at /in, then -p/-o.
# Relative -p/-o resolve against /in, so -o gerber writes INTO the mounted
# project folder on the host:
#     docker run --rm -u "$(id -u):$(id -g)" \
#         -v /path/to/project:/in \
#         pcb-toolpath:latest -p board.kicad_pro -o gerber
#
# Run, gerber mode (legacy):
#     docker run --rm -u "$(id -u):$(id -g)" -v /path/gerbers:/in:ro -v /path/out:/out \
#         pcb-toolpath:latest \
#         --top /in/board-F_Cu.gtl --bottom /in/board-B_Cu.gbl \
#         --drill /in/board.drl --outline /in/board-Edge_Cuts.gm1 \
#         --out /out/project
#
# NOTE: if the docker daemon does not share the host filesystem (bind mounts
# silently appear empty), use docker cp to move files in/out instead of -v.
# /in and /out are pre-created world-writable in the image for that workflow.

FROM flatcam:latest

# Scratch mount points usable by any -u user (docker cp workflow).
RUN mkdir -p /in /out && chmod 1777 /in /out

# KiCad headless: the official lite AppImage (no 3D packages; kicad-cli does
# DRC + Gerber/Excellon export without any GUI). Extracted at build time, so
# the runtime image needs no FUSE and no KiCad install. Pin the version; the
# mirror can be overridden for faster pulls (e.g. a local cache).
ARG KICAD_VERSION=10.0.9
ARG KICAD_MIRROR=https://mirrors.mit.edu/kicad/appimage/stable
RUN apt-get update && \
    apt-get install -y --no-install-recommends curl ca-certificates && \
    rm -rf /var/lib/apt/lists/* && \
    cd /tmp && \
    curl -sL --retry 3 --fail -o kicad.tar \
        "$KICAD_MIRROR/kicad-${KICAD_VERSION}-x86_64-lite.AppImage.tar" && \
    test -s kicad.tar && \
    tar xf kicad.tar && \
    test -x "kicad-${KICAD_VERSION}-x86_64-lite.AppImage" && \
    i=0 && \
    while [ $i -lt 5 ]; do \
        i=$((i + 1)); \
        rm -rf AppDir squashfs-root /opt/kicad; \
        APPIMAGE_EXTRACT_AND_RUN=1 ./kicad-${KICAD_VERSION}-x86_64-lite.AppImage \
            --appimage-extract >/dev/null 2>&1 || true; \
        if [ -x AppDir/usr/bin/kicad-cli ]; then \
            mv AppDir /opt/kicad && \
            [ -x /opt/kicad/usr/bin/kicad-cli ] && break; \
        fi; \
        echo "kicad extract attempt $i incomplete - retrying" >&2; \
        sleep 3; \
    done && \
    test -x /opt/kicad/usr/bin/kicad-cli && \
    rm -rf squashfs-root kicad.tar kicad-${KICAD_VERSION}-x86_64-lite.AppImage && \
    ln -s /opt/kicad/usr/bin/kicad-cli /usr/local/bin/kicad-cli && \
    kicad-cli --version

# Helper scripts: pure stdlib Python, no extra deps (normalize_origin.py
# needs KiCad's own python + bindings, both in this image).
COPY flatcam_gen.py postprocess.py verify.py check_frame.py check_dfm.py \
     export_gerbers.py studio.py normalize_origin.py entrypoint.sh /opt/toolpath/

# The host checkout may carry restrictive modes (COPY preserves them); with
# -u $(id -u):$(id -g) the container user must be able to read every script
# and execute the entrypoint.
RUN chmod 755 /opt/toolpath/entrypoint.sh && chmod 644 /opt/toolpath/*.py

# FlatCAM writes its config directory to $HOME.
ENV HOME=/tmp
WORKDIR /work

# FlatCAM lives in this image, so the entrypoint always uses the local
# runner: no nested docker. See entrypoint.sh.
# On daemons whose bind mounts do not share the host filesystem, drive it
# with docker_run.sh (docker cp in/out) instead of -v.
ENTRYPOINT ["/opt/toolpath/entrypoint.sh"]
CMD ["--help"]