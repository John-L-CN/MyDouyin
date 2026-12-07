#!/bin/sh
# build-nro.sh - build myswitch.nro in the devkitPro container, so a machine
# without devkitPro installed can still produce the console artifact.
#
#   ./build-nro.sh              # docker (default)
#   ENGINE=podman ./build-nro.sh
#
# Leaves switch/myswitch.nro behind; the image is pinned by tag, and the
# switch libraries are installed inside it on every run (devkitPro publishes
# them separately from the toolchain image).
set -eu
cd "$(dirname "$0")"
ENGINE=${ENGINE:-docker}
IMAGE=${IMAGE:-devkitpro/devkita64:latest}

exec "$ENGINE" run --rm \
    -v "$PWD:/work" -w /work \
    -e DEVKITPRO=/opt/devkitpro \
    "$IMAGE" \
    bash -lc 'dkp-pacman -Syu --noconfirm >/dev/null &&
              dkp-pacman -S --noconfirm --needed switch-dev switch-sdl2 switch-curl switch-ffmpeg switch-sdl2_image >/dev/null &&
              make nro &&
              ls -la myswitch.nro'
