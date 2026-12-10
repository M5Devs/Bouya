# Project memory (Bouya)

Repo: `https://github.com/M5Devs/Bouya.git` — cross-platform OUYA / classic
32-bit Android console emulator, derived from VAPlayer. Licensed **GPLv2**
(`COPYING` is the GPL-2.0 text; QEMU's `core/` is GPLv2 / GPLv2-or-later).
`core/` is a pruned **QEMU 11.1.90 tree** that builds `bouya-core`; `ui/` is the
Qt 6 front-end that builds `bouya`.

## Build (verified on Debian 13, 4 cores)
Core (the flags now live in `.github/scripts/configure-core.sh`, which turns
OpenGL/virgl on when `pkg-config` finds epoxy + virglrenderer):
```
.github/scripts/configure-core.sh core core/build   # or BOUYA_ENABLE_VIRGL=0
ninja -C core/build -j4                             # -> core/build/bouya-core (~77 MB)
```
UI: `cmake -S ui -B ui/build -G Ninja -DCMAKE_BUILD_TYPE=Release &&
cmake --build ui/build -j4` -> `ui/build/bouya`.

Host packages: `build-essential ninja-build pkg-config python3 python3-venv
python3-pytest meson cmake libglib2.0-dev libpixman-1-dev zlib1g-dev
libattr1-dev libslirp-dev libvirglrenderer-dev libepoxy-dev libgbm-dev
libdrm-dev libgl1-mesa-dev libegl-dev libgles-dev qt6-base-dev
qt6-base-dev-tools qt6-qpa-plugins xvfb imagemagick`. Debian trixie has
`libvirglrenderer-dev` 1.1.0, `libepoxy-dev` 1.5.10, `libgbm-dev` 25.x,
Qt 6.8.2. `/usr/local/bin/python3` has **no pytest**; use `/usr/bin/python3`.

## Verified after build
- `-accel help` → `tcg`, `mshv`, `kvm (secure)`. The `(secure)` suffix means
  parsers must take the first token, not compare the whole line. WHPX/HVF dirs
  are kept (`accel/whpx`, `accel/hvf`) and selected on Windows/macOS hosts.
- `-M help` → `pc` (i440fx), `pc-q35-*`, `microvm`.
- Required VirtIO present: `virtio-gpu-pci`, `virtio-blk-pci`,
  `virtio-net-pci`, `virtio-sound-pci`, `virtio-keyboard/mouse/tablet-pci`.
  **The sound device is `virtio-sound-pci`, not `virtio-snd`**
  (`TYPE_VIRTIO_SND == "virtio-sound-device"`).
- Legacy NICs pruned: the default `e1000e` NIC is **not** built; use
  `virtio-net`.
- `screendump` (QMP) only works when the console scanout is a pixman surface,
  i.e. with `virtio-gpu-pci`. A virgl scanout (`virtio-gpu-gl-pci`) is a
  texture scanout, so `qemu_console_surface()` returns NULL and screendump
  fails with `"no surface"`.

## Pruning traps (each cost a build cycle)
- A *dangling* meson variable after deleting a dir: `hw/intc/meson.build`
  referenced `arm_common_ss`; had to define an empty `ss.source_set()`.
- `docs/meson.build` removed but `build_docs` still read → set
  `build_docs = false` in `meson.build`.
- Keep trace dirs in sync with deleted ones: dropping `hw/scsi/` requires
  removing `'hw/scsi'` from `trace_events_subdirs`.
- Pruning `hw/ide`/`hw/block` meson lines breaks FDC/IDE_ISA: `hw/i386` ISAPC
  `select IDE_ISA`, PC `imply FDC_ISA`; `hw/isa` ISA_SUPERIO selects
  FDC_ISA/IDE_ISA. Keep `fdc.c`, `fdc-isa.c`, `fdc-internal.h`,
  `hw/block/dataplane/`, `ide/{cf,isa,ioport}.c`, plus `subdir('dataplane')`.
- Removing QAPI `rocker` leaves `hmp_rocker*` referenced by
  `hmp-commands-info.hx` → delete those 4 blocks **and** the prototypes in
  `include/monitor/hmp.h`.
- `accel/tcg` references `qemu_plugin_vcpu_mem_cb`: keep `plugins/` +
  `semihosting/` and their `subdir()` calls, or the link fails.
- `accel/meson.build` has `subdir('nitro')`; drop the line if `accel/nitro` is
  removed.
- `pc-bios`: prune `blobs`/`fds` lists **and** `descriptors/meson.build` in step
  with the `.bz2`/`.json` files.
- `hw/display` is pruned to x86 devices; the virgl files
  (`virtio-gpu-gl.c`, `virtio-gpu-virgl.c`, `virtio-gpu-pci-gl.c`) were
  removed and had to be restored from upstream QEMU. The local tree tracks
  **qemu master** (not `v11.1.0`): diff `hw/display/virtio-gpu.c` against
  upstream `master` — it matches to within 2 lines.

## Runtime firmware bundle (CI + release)
- A relocated core resolves firmware under
  `"$exec_dir/qemu-bundle/<prefix>/share/qemu"` (`CONFIG_PREFIX=/usr/local`).
  Without it the core exits at once with `could not load PC BIOS
  'bios-256k.bin'` and never opens QMP. `build/qemu-bundle/` holds **symlinks
  into the source tree**, so copy `core/pc-bios` (not the symlinked dir).
  Helpers: `.github/scripts/stage-core.sh`, `.github/scripts/smoke-core.sh`
  (boots q35 + QMP `query-status` + `info usernet` hostfwd assertion).
- `-device help` passing proves nothing about booting: it needs no firmware.
- Workflows: `.github/workflows/{ci,release}.yml`. CI jobs `core`→`ui`
  (artifact handoff) + `tools`; release on `v*` tags. Core build ~4 min on
  ubuntu-24.04 with `-j4`. `--enable-virtfs` + `--enable-slirp` (needs
  `libslirp-dev`).

## Git
- `origin` = `https://github.com/M5Devs/Bouya.git` (no push yet);
  `upstream-vaplayer` = the VAPlayer source.
- `git config` user: `openhands` / `openhands@all-hands.dev`.

## Display pipeline (Milestone 2)
- Frame path: core -> QMP `screendump` (PPM) -> QImage -> GL texture. One
  request in flight at a time, polled at the refresh rate; the viewport keeps
  only the newest frame (`presentedFrameCount` / `droppedFrameCount`).
- `screendump` works on `virtio-gpu-pci`, fails on a virgl scanout: after 3
  failures mirroring stops with a hint to disable 3D acceleration.
- virgl guests need `-display egl-headless`; this container has no DRM render
  node, so the runner catches the "OpenGL"/"egl" error, sets
  `m_softwareGpuOnly` and relaunches once with `virtio-gpu-pci`
  (`m_stopRequested` blocks that retry after a user shutdown).
- `QOpenGLWidget` gets its context only when shown, and a dead-context widget
  paints over its parent: `GlViewport::isSupported()` probes
  QOpenGLContext+QOffscreenSurface first; connect `readinessChanged` *before*
  `show()` or initializeGL's signal is missed.
- `Qt::UniqueConnection` is invalid on functor connects (Qt warns, drops it).
- Shaders are GLSL 110; a shader failure leaves `isReady()` false and the
  QPainter path takes over.
- F11 toggles fullscreen (Esc leaves); `changeEvent()` hides sidebar, status
  label and viewport margins. Without a WM, X11 keeps the old geometry — test
  under `openbox` when the resize matters.

## Qt UI (`ui/`)
- Qt6 (6.8.2) is installed. `ui/` owns the `Bouya` CMake project; it is **not**
  wired into the core build. `CMAKE_AUTOUIC_SEARCH_PATHS` is set to `ui/` so
  `#include "ui/ui_MainWindow.h"` resolves.
- Qt5 compatibility: guard renamed signal overloads with
  `#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)` — `QProcess::errorOccurred` /
  `QProcess::finished`, and socket `errorOccurred`.
- QMP `send-key` takes `keys` as an array of **KeyValue union objects**:
  `[{"type":"qcode","data":"volumeup"}]`, not bare strings.
- `QmpClient::replyReceived(id, result)` emits the **inner value of the
  `return` member**. Rejections arrive via `errorOccurred`, not as a reply.
- QMP socket path: `-qmp unix:<path>,server=on,wait=off` (Linux/macOS) or
  `pipe:<name>,server=on,wait=off` (Windows).
- Tests: `cd ui/build && QT_QPA_PLATFORM=offscreen ctest`. `core_integration`
  drives a real `bouya-core`: `BOUYA_CORE` wins, else the compiled-in
  `BOUYA_DEFAULT_CORE` (`ui/tests/CMakeLists.txt`). It skips only when no core
  was requested. **Do not set `BOUYA_CORE` via the ctest `ENVIRONMENT`
  property**: it shadows the caller's env and breaks the CI artifact handoff.
- GUI render check: run under `Xvfb :N -screen 0 1280x800x24` with
  `QT_QPA_PLATFORM=xcb` (NOT `offscreen`, which renders nothing) and capture
  with `import -window root`. Add `LIBGL_ALWAYS_SOFTWARE=1` so Mesa gives the
  QOpenGLWidget an llvmpipe context. `xdotool search --name Bouya` also matches
  the "Qt Selection Owner" window: pick the id whose geometry is the real
  window, or just screenshot the root window.
- Segfault class to avoid: creating a per-poll `QTcpSocket` and capturing the
  raw pointer in a `QTimer::singleShot` while also `deleteLater()`-ing it. Use
  one persistent member socket instead.
- Qt stylesheet: a `QLabel` child paints its own background over a parent
  frame; set `background: transparent` on the label.
- `ViewportWidget` **replaces** the old `QFrame screenFrame` in
  `MainWindow.ui` (registered under `<customwidgets>`). There is **no
  `ui->screenLabel`** — use `m_viewport->setPlaceholderText()`.
  `qobject_cast<ViewportWidget*>(ui->screenFrame)` gives the instance.
- The keymapper editor is **modeless**: tap points are placed by clicking the
  overlay while the dialog is open, so `exec()` would deadlock.
- `ui/ui/MainWindow.ui` sets `objectName` explicitly on every sidebar button
  (shared `secondaryButton` / `ghostButton` QSS id). Consequence:
  `findChild<QPushButton*>("vflashButton")` returns **nullptr** — look up by
  `text()` instead. The generated `ui->vflashButton` member is still correct.

## tools/
- Package is `tools/bouya_tools` (CLIs `tools/vflash`, `tools/fetch_image.py`,
  `tools/inject_arm.py`). Run tests with `/usr/bin/python3 -m pytest -q`
  → 149 passed.
- V-Flash writes are transactional: stage in `.vflash-stage-*`, `e2fsck -fn`,
  then `os.replace()`. Failure leaves the original byte-identical.
- `debugfs set_inode_field <f> mode N` writes the **whole** st_mode: OR in the
  file-type bits (0o100000 regular, 0o040000 dir, 0o120000 symlink) or the next
  `e2fsck` deletes the inode. `debugfs` never updates superblock free counters,
  so every write batch must be followed by `e2fsck -fy` (`Ext4Image.flush()`).
- `unsquashfs -d <dir>` does not create the parent of `<dir>`.

## Bouya architecture facts
- Three front-end layers share one core: `bouya-core` (process + QMP),
  `libbouya_core.so` (C API, `--enable-bouya-shared`), and the Android JNI app
  in `platforms/android/` (EGL presenter, same API).
- `-bouya-fb <file>` is the only frame path that works with virgl scanout;
  QMP `screendump` stays as the software fallback.
- Audio is a FIFO handoff: core `-audiodev wav,path=<fifo>` writes a 44-byte
  RIFF header + 44.1 kHz stereo S16; `ui/audio/AudioOutput` drains it into
  `QAudioSink` (Qt Multimedia optional, falls back to `-audiodev none`).
- Sensors use a pipe chardev: qemu reads `<base>`, writes `<base>.in`, so
  host->guest samples go to `<base>` (`ui/input/SensorBridge`).
- Core API test binary: `core/build/bouya-core-api-test -L core/pc-bios`.
- Qt AUTOMOC: after adding/removing Q_OBJECT files, delete `ui/build` —
  incremental rebuild gives `undefined reference to vtable`.

## Topic files (read on demand)
- `2026-11-12.md` — tools/ provisioning, ARM bridge, V-Flash, Qt dialogs.
- `2026-12-06.md` — Task G: acceleration detection, slirp, atomic V-Flash.
- `2026-12-09.md` — Bouya rebrand (GPLv2), VirGL/OpenGL, shared core API,
  Android front-end, audio + sensor bridges.
- `archive-sage-memory.md` — unrelated archived notes.

## Console input layer (2026-12-09, later)
- Touch: `ui/input/TouchSwipe` turns mouse press/drag/release into `mtt`
  contacts (`QmpClient::sendMultitouchBegin/Update/End`), normalising pixels to
  0..0x7fff with `size-1` as the denominator. Rate-limited to the display
  refresh; `end()` always emits the final position before the lift.
- Keymapper `KeyZone` (JSON `zones`): a held key keeps a contact down at the
  zone centre. Zones win over `taps` for the same key.
- Gamepad: `ui/input/GamepadMapper` parses `/dev/input/js*` (`struct js_event`,
  8-byte records, buffered across reads) and maps buttons to qcodes via
  `input-send-event` (`QmpClient::sendKeyEvent`, unlike `sendKey` it does not
  synthesise a press/release pair). Profiles: `ouya`, `classic-touch`,
  `racing-tilt`.
- Tilt: `SensorBridge::setTilt/tick` smooths (alpha per 1/60 s step) before
  writing accel+orientation samples; driven by `MainWindow::m_tiltTimer` (16 ms).
- Launch: `bouya --run <apk> [--obb p] [--package n] [--fullscreen]`.
  `app/ApkManifest` unzips + parses binary AXML itself (needs zlib; falls back
  to `aapt2`/`aapt`), `app/LaunchSequence` runs `adb install -r -g`, pushes to
  `/sdcard/Android/obb/<pkg>/`, then `monkey -p <pkg> -c ...LAUNCHER 1`.
  `MainWindow::pollBootCompleted` polls `getprop sys.boot_completed` every 2 s.
- AXML gotcha: `attributeStart` is relative to the attrExt struct (chunk+16),
  not the chunk start.
- `ui/tests/test_input.cpp` covers all of the above (27 cases); build the UI
  **in-tree** (`cmake -S ui -B ui/build`) or `test_provisioning` cannot find
  `tools/` by walking up from the binary.

## CI failures fixed (2026-12-09)
- The UI job's integration tests died with `exit code 127` because the staged
  core links `libvirglrenderer.so.1` and the UI job only installed `-dev`
  packages in the *core* job. Fix: `libvirglrenderer1` in the UI job plus a
  `smoke-core.sh` step there, and `stage-core.sh` now prints any `ldd` "not
  found" library.
- Qt's `QOpenGLWidget` aborts inside Qt when context creation fails (runner has
  no GL driver), so the display suite segfaulted. `GlViewport` guards null /
  invalid contexts and the widget test `QSKIP`s when
  `GlViewport::isSupported()` is false — the front-end never builds the widget
  in that case.
- `BOUYA_HAVE_ZLIB` must be a **cache** variable for CI assertions
  (`grep ... CMakeCache.txt`), not only a compile definition.
- `core_integration` used to burn the whole ctest timeout when an assertion
  failed after `runner.start()`; the tests now stop the guest through a scope
  guard and print the core's `logLine` output when the QMP socket is missing.
- Runner `XDG_RUNTIME_DIR=/run/user/1001`; the QMP socket lives there.

## Android guest boot (2026-12-10)
- Android-x86 needs `-cpu max` under TCG (`-cpu host` with KVM/WHPX/HVF):
  the qemu64 default makes ART abort in `JNI_CreateJavaVM` and the framework
  crash-loops on the boot splash.
- virtio-gpu has no guest driver in Android-x86; SurfaceFlinger dies with
  "no suitable EGLConfig found". `bouya --software-gpu` selects stdvga
  (`enableGpu=false` -> `-vga std`) and boots cleanly.
- Boot line that works: `-M q35 -accel tcg -smp 4 -m 2048 -cpu max -kernel
  images/boot/kernel -initrd images/boot/initrd.img -append "root=/dev/ram0
  androidboot.selinux=permissive buildvariant=userdebug console=ttyS0"
  -drive file=<raw>,if=virtio -vga std`.
- OUYA APKs are ARM-only (`e_machine: 40`); the x86_64 guest needs an ARM
  translation layer before they can run.
- Guest adb handshake never completes here; transfer files with `nc` and use
  `pm install`.
- Shared fb: 128 B header + 3 x 24 B slots + 3 frames of w*h*4 XRGB8888;
  read the slot at `write_index`, not the bytes after the header.
- `ctest` needs `QT_QPA_PLATFORM=offscreen` (no display; xcb wants
  libxcb-cursor0). X screenshots show the GL viewport black - verify the guest
  picture from the shared fb file.

## Console cooking (2026-12-09)
- `tools/cook_bouya_os.py` default pass strips only the first-run wizards plus
  Android-x86 `Taskbar` (a second HOME app raises the "Select a Home app"
  chooser). The phone/Google/radio bloat set is `--bloat`, opt-in, because it
  left the Android-x86 7.1 image on the boot animation.
- `tools/ouya_provision.py` writes `ro.setupwizard.mode=DISABLED`,
  `ro.setupwizard.wifi_required=false`, `ro.lockscreen.disable.default=true` and
  `/system/etc/init/bouya-first-boot.rc` -> `first-boot.sh` (device_provisioned,
  user_setup_complete, lockscreen.disabled, long timeout, `am start` launcher).
- Guest `adbd` never completes the ADB handshake; never depend on adb. Drive the
  guest with QMP `input-send-event` on a headless core (virtio-tablet, abs
  0..32767) - the Qt window does not forward mouse input in
  `BOUYA_SOFTWARE_VIEWPORT` mode. Preinstall ROMs into `/system/app/<N>/<N>.apk`.
- Cooked Android-x86 7.1 boots to Launcher3 in ~9-11 min under TCG; Thrusty
  Tubes (preinstalled) runs to its title screen.
