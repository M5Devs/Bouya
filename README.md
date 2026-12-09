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
- `ui/` — Qt 6 desktop front-end (`bouya`) that drives `bouya-core` over QMP
  and presents the guest screen in its own window. The sidebar exposes
  **V-Flash** (inspect / flash an image) and **ROM Manager** (download,
  prepare, and inject the ARM bridge). See `ui/README.md`.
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

VirtIO drivers retained: `virtio-gpu` (including the virgl-accelerated
`virtio-gpu-gl-pci`), `virtio-blk`, `virtio-net`, `virtio-snd`,
`virtio-input`, `virtio-9p`.

VirtFS (9p) is enabled so the host-to-guest shared folder works. The core
advertises `virtio-9p-pci` only when it is built with `--enable-virtfs`; the
UI checks for the device before adding the shared folder to the command line.

## Building

```sh
.github/scripts/configure-core.sh core core/build
ninja -C core/build
```

The result is `core/build/bouya-core`. The script keeps the pruned flag set in
one place and detects host GL support: when `libepoxy` and `libvirglrenderer`
are installed it enables `--enable-opengl --enable-virglrenderer`, otherwise it
configures the software-only build. Set `BOUYA_TARGETS` to add softmmu targets
(for example `x86_64-softmmu,arm-softmmu` once the Android ARM64 port lands) and
`BOUYA_ENABLE_VIRGL=0` to force a build without GL.

```sh
sudo apt-get install build-essential ninja-build pkg-config \
    libglib2.0-dev libpixman-1-dev zlib1g-dev libattr1-dev libslirp-dev \
    libepoxy-dev libvirglrenderer-dev
```

Hardware acceleration is provided by WHPX (Windows), KVM (Linux) and HVF
(macOS), with TCG as the portable fallback; the UI probes `-accel help` and
picks the fastest backend the host actually exposes. User-mode networking (ADB
port forwarding) needs `libslirp-dev` at build time and is enabled with
`--enable-slirp`.

### 3D acceleration

Two layers provide GPU acceleration, and either can be absent without breaking
the build:

1. **Guest GPU** — the core is built with virglrenderer, which adds
   `virtio-gpu-gl-pci`. The guest's OpenGL ES calls are translated by
   `virglrenderer` and executed on the host GPU, so OUYA-era 3D titles render
   on hardware. The UI probes `-device help` and requests
   `virtio-gpu-gl-pci` only when the device exists; a virgl launch needs a
   GL-capable display backend, so the core is started with
   `-display egl-headless` (offscreen EGL, no second window).
2. **Host presentation** — the UI uploads each captured frame to a texture and
   draws it with OpenGL in a `QOpenGLWidget`, paced by vsync.

Both steps degrade instead of failing. If the core lacks virgl, or the host
cannot create a GL context (no DRM render node, a container without EGL, an X
server without GLX), the runner relaunches with the software `virtio-gpu-pci`
device, and the UI presents frames through its `QPainter` path. The log says
which path is in use: `Display: GPU-accelerated presentation.` or
`Display: software presentation.`

### Building the Qt front-end

```sh
cmake -S ui -B ui/build -DCMAKE_BUILD_TYPE=Release
cmake --build ui/build -j"$(nproc)"
```

The result is `ui/build/bouya`. It needs Qt 6 (`qt6-base-dev`,
`qt6-base-dev-tools`, `qt6-qpa-plugins`, `libgl1-mesa-dev` on Debian/Ubuntu).

The window mirrors the guest framebuffer by polling QMP `screendump` at the
display refresh rate, so the core must be able to export its scanout: a
software `virtio-gpu-pci` scanout can be read back, an accelerated virgl
scanout cannot. When the guest runs with 3D acceleration the window shows a
notice instead of the picture; disable *3D acceleration* in Settings to mirror
the screen. Press **F11** for fullscreen and **Esc** to leave it.

### Audio

Guest audio is played on the host through a FIFO. The core's `wav` audiodev
writes a 44-byte RIFF header followed by 44.1 kHz stereo PCM into a named pipe;
`ui/audio/AudioOutput` drains it into a `QAudioSink`. The FIFO must exist before
the core starts, so the UI creates it and only then adds the arguments:

```
-audiodev wav,id=snd0,path=/tmp/bouya-audio-<pid>.fifo
-device virtio-sound-pci,audiodev=snd0
```

Qt Multimedia provides `QAudioSink`. It is an optional dependency: when
`Qt6::Multimedia` is missing the front-end still builds, and the core falls back
to `-audiodev none,id=snd0` so the guest sound device keeps working silently. On
a machine without a sound card the samples are counted and dropped, and the log
says `Audio: no host output device, sound is muted.`

```sh
sudo apt-get install qt6-multimedia-dev
```

### Sensors

Host sensors reach the guest over a virtio-serial port backed by a pipe
chardev. `ui/input/SensorBridge` owns the FIFOs and writes one JSON object per
line:

```
-chardev pipe,id=bouya-sensors,path=/tmp/bouya-sensors-<pid>
-device virtio-serial-pci
-device virtserialport,chardev=bouya-sensors,name=bouya.sensors
```

```json
{"sensor":"accel","x":0,"y":0,"z":9.81}
{"sensor":"orientation","yaw":0,"pitch":0,"roll":0}
```

qemu's pipe chardev reads `<path>` and writes `<path>.in`, so host-to-guest
samples go into `<path>`. The port is only added when the core advertises
`virtserialport`, and the front-end tolerates the core not being connected yet:
a sample is dropped, not buffered, until the guest opens the port.

### Embedding the core

`core/` also builds an embeddable shared library, `libbouya_core.so`, so the
front-ends do not have to spawn a process:

```sh
BOUYA_ENABLE_SHARED=1 .github/scripts/configure-core.sh core core/build-shared
ninja -C core/build-shared libbouya_core.so
```

`core/include/bouya_core.h` declares the API: create/start/stop/destroy,
framebuffer path and delivered-frame count, input injection (axis, button, key,
touch, sensor) and an audio callback hook. Every config struct carries
`struct_size`, which the library checks, so an out-of-date caller is rejected
instead of reading past the end of a struct.

The Android front-end (`platforms/android/`) uses this library; see
`platforms/android/README.md`.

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
