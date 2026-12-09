#!/bin/sh
#
# Configure the Bouya core with the pruned device set the front-end expects.
#
# Usage: configure-core.sh [core-dir] [build-dir]
#
# Environment:
#   BOUYA_TARGETS       QEMU softmmu targets (default: x86_64-softmmu).
#                       Set to e.g. "x86_64-softmmu,arm-softmmu" once the
#                       native Android ARM64 port lands.
#   BOUYA_ENABLE_VIRGL  "auto" (default) enables OpenGL + virglrenderer when
#                       the host headers/libs are present, "0" forces the
#                       software-only build.
#   Extra arguments are forwarded to core/configure, which is how the Android
#   build adds its cross toolchain (see platforms/android/README.md).
#
#   BOUYA_ENABLE_SHARED "0" (default) builds only the executable.  Set to "1"
#                       to also build libbouya_core, the embeddable form of
#                       the same emulator (rebuilds every object with -fPIC).
#
# The GL flags are detected rather than hard-coded: a host without
# virglrenderer/epoxy still configures cleanly, and the core then ships only
# the software virtio-gpu-pci device.  The Qt front-end probes
# "virtio-gpu-gl-pci" at runtime, so that fallback needs no UI change.

set -eu

core_dir="${1:-core}"
build_dir="${2:-$core_dir/build}"
targets="${BOUYA_TARGETS:-x86_64-softmmu}"

have_pkg() {
    pkg-config --exists "$1" 2>/dev/null
}

gl_flags="--disable-opengl --disable-virglrenderer"
if [ "${BOUYA_ENABLE_VIRGL:-auto}" != "0" ] \
    && have_pkg epoxy && have_pkg virglrenderer; then
    if [ -f "$(pkg-config --variable=includedir epoxy)/epoxy/egl.h" ]; then
        gl_flags="--enable-opengl --enable-virglrenderer"
    fi
fi

shared_flag="--disable-bouya-shared"
if [ "${BOUYA_ENABLE_SHARED:-0}" = "1" ]; then
    shared_flag="--enable-bouya-shared"
fi

core_abs="$(cd "$core_dir" && pwd)"
mkdir -p "$build_dir"
build_abs="$(cd "$build_dir" && pwd)"
cd "$build_abs"

exec "$core_abs/configure" \
    --target-list="$targets" \
    --enable-virtfs \
    --enable-slirp \
    $gl_flags \
    $shared_flag \
    --disable-docs --disable-guest-agent --disable-tools \
    --disable-sdl --disable-gtk --disable-vnc \
    --disable-spice --disable-curl --disable-libssh --disable-usb-redir \
    --disable-libusb --disable-brlapi --disable-curses --disable-capstone \
    --disable-numa --disable-replication \
    "$@"
