# Bouya

Bouya is a cross-platform **OUYA & classic 32-bit Android console emulator**.
It pairs a pruned QEMU emulation core with a native Qt 6 front-end, and is
derived from the VAPlayer project.

Bouya is licensed under the **GNU General Public License v2.0**. That matches
the licence of the QEMU components it embeds, which are GPLv2 (some parts
GPLv2-only), so the whole tree stays licence-compatible. See `COPYING`.

## Layout

- `core/` — trimmed QEMU tree (upstream `qemu.git`) used to build the
  `bouya-core` binary. Pure C, no Qt, no C++.
- `ui/` — Qt 6 desktop front-end (`bouya`) that drives `bouya-core` over QMP.
  The sidebar exposes **V-Flash** (inspect / flash an image) and **ROM
  Manager** (download, prepare, and inject the ARM bridge). See `ui/README.md`.
- `tools/` — provisioning tools: fetch and unpack a base Android image,
  inject ARM translation, and flash images offline. See `tools/README.md`.
- `COPYING`, `COPYING.LIB` — GPLv2 / LGPLv2 licences inherited from QEMU.

## Pruning

The `core/` tree is reduced to what system emulation needs:

- Only the `x86_64-softmmu` target (`target/i386`) is built today; the build
  is laid out so additional softmmu targets (for example `arm-softmmu` for the
  native Android ARM64 port) can be added without restructuring.
- Legacy guest architectures (mips, riscv, ppc, sparc, s390x, hppa, loongarch,
  hexagon, ...) and their devices are removed.
- `docs/` and `tests/` are removed; unused subprojects and legacy devices
  (floppy, IDE, SCSI, legacy NICs) are pruned.
- Firmware blobs in `pc-bios/` are limited to the x86_64 set.

VirtIO drivers retained: `virtio-gpu`, `virtio-blk`, `virtio-net`,
`virtio-snd`, `virtio-input`, `virtio-9p`.

VirtFS (9p) is enabled so the host-to-guest shared folder works. The core
advertises `virtio-9p-pci` only when it is built with `--enable-virtfs`; the
UI checks for the device before adding the shared folder to the command line.

## Building

```sh
cd core
mkdir -p build && cd build
../configure --target-list=x86_64-softmmu \
    --enable-virtfs \
    --enable-slirp \
    --disable-docs --disable-guest-agent --disable-tools \
    --disable-sdl --disable-gtk --disable-vnc --disable-opengl \
    --disable-spice --disable-curl --disable-libssh --disable-usb-redir \
    --disable-libusb --disable-brlapi --disable-curses --disable-capstone \
    --disable-numa --disable-replication
ninja
```

The result is `build/bouya-core`. Hardware acceleration is provided by
WHPX (Windows), KVM (Linux) and HVF (macOS), with TCG as the portable
fallback; the UI probes `-accel help` and picks the fastest backend the host
actually exposes. User-mode networking (ADB port forwarding) needs
`libslirp-dev` at build time and is enabled with `--enable-slirp`.

### Building the Qt front-end

```sh
cmake -S ui -B ui/build -DCMAKE_BUILD_TYPE=Release
cmake --build ui/build -j"$(nproc)"
```

The result is `ui/build/bouya`. It needs Qt 6 (`qt6-base-dev`,
`qt6-base-dev-tools`, `qt6-qpa-plugins` on Debian/Ubuntu).

### Running the core outside the build tree

The core loads its firmware at runtime, resolving it as a relocated QEMU
does: it looks under `<dir-of-binary>/qemu-bundle/<prefix>/share/qemu`. A
binary copied away from that layout exits at startup with

    qemu: could not load PC BIOS 'bios-256k.bin'

`build/qemu-bundle/` already has the right shape, but its entries are
symlinks into the source tree. To move the core somewhere else, copy the
firmware rather than the symlinks:

```sh
dest=/path/to/install/bin
mkdir -p "$dest/qemu-bundle/usr/local/share"
install -m 0755 core/build/bouya-core "$dest/"
cp -r core/pc-bios "$dest/qemu-bundle/usr/local/share/qemu"
```

The release archive and the CI artifact are laid out this way already.
`.github/scripts/stage-core.sh` performs the same copy, and
`.github/scripts/smoke-core.sh` boots a staged core to confirm it can
start a machine.

## Licence

Bouya is distributed under the GNU General Public License, version 2. See
`COPYING` for the full text. The `core/` tree is QEMU, whose own `LICENSE`
file describes the mixed GPLv2 / GPLv2-or-later licensing of individual
files; everything added by the Bouya project is GPLv2 or later.
