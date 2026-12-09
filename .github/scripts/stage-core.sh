#!/bin/sh
#
# Stage bouya-core together with the firmware it loads at runtime.
#
# A relocated QEMU looks for its data files under
# "$exec_dir/qemu-bundle/<prefix>/share/qemu", so the bundle has to sit beside
# the binary.  Without it the core exits immediately with
# "could not load PC BIOS 'bios-256k.bin'" and never opens its QMP socket.
#
# Usage: stage-core.sh [core-dir] <dest-bin-dir>

set -eu

core_dir="${1:-core}"
dest="${2:?usage: stage-core.sh [core-dir] <dest-bin-dir>}"

if [ ! -x "$core_dir/build/bouya-core" ]; then
    echo "stage-core: $core_dir/build/bouya-core is missing or not executable" >&2
    exit 1
fi

mkdir -p "$dest/qemu-bundle/usr/local/share"
install -m 0755 "$core_dir/build/bouya-core" "$dest/bouya-core"
cp -r "$core_dir/pc-bios" "$dest/qemu-bundle/usr/local/share/qemu"

# The core links against host libraries (virglrenderer, epoxy, slirp, pixman)
# that the firmware bundle does not carry.  Name the ones this machine is
# missing so a package-less consumer learns why the binary will not start.
if command -v ldd >/dev/null 2>&1; then
    missing=$(ldd "$dest/bouya-core" 2>/dev/null | awk '/not found/ {print $1}' || true)
    if [ -n "$missing" ]; then
        echo "stage-core: warning: these shared libraries are not installed here:" >&2
        echo "$missing" | sed 's/^/stage-core:   /' >&2
        echo "stage-core: install them on the target (e.g. libvirglrenderer1) or" >&2
        echo "stage-core: the core will fail to start with exit code 127" >&2
    fi
fi
