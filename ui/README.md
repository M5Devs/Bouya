# Bouya UI

A lightweight, cross-platform Qt front-end for `bouya-core`, the pruned
x86_64 Android emulator in `../core`.

The interface is a single dark-themed window with an emulator viewport and a
control sidebar (power, device, and ADB controls). All emulator control is
driven through QEMU's QMP protocol over a local socket, so the UI never links
against the emulator itself.

## Requirements

- CMake 3.16 or newer
- A C++17 compiler
- Qt 6 (Core, Gui, Widgets, Network, OpenGL, OpenGLWidgets) or Qt 5.15 as a
  fallback
- OpenGL/EGL headers (`libgl1-mesa-dev` on Debian/Ubuntu); the frame presenter
  falls back to `QPainter` when the platform cannot create a context
- Qt Test (optional) for the test suite

## Building

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The build produces `build/bouya`. Set `-DBOUYA_BUILD_TESTS=OFF` to
skip the tests, or `-DCMAKE_PREFIX_PATH=/path/to/qt` to select a specific Qt
installation.

## Running

The UI locates `bouya-core` next to the build tree, or from an explicit path
configured in Settings. To point it at a specific binary:

```sh
BOUYA_CORE=/path/to/bouya-core ./build/bouya
```

## Layout

| Path | Purpose |
| --- | --- |
| `main.cpp` | Application entry point and global setup |
| `core_bridge/QmpClient.{h,cpp}` | Asynchronous QMP client (handshake, commands, events) |
| `process/EmulatorRunner.{h,cpp}` | `QProcess` wrapper that launches and supervises the core |
| `display/FrameBuffer.{h,cpp}` | Memory-maps the core's shared frame file |
| `audio/AudioOutput.{h,cpp}` | Drains the guest PCM FIFO into `QAudioSink` |
| `input/SensorBridge.{h,cpp}` | Writes sensor samples into the pipe chardev |
| `tools/ToolRunner.{h,cpp}` | Asynchronous runner for the provisioning tools in `../tools` |
| `ui/MainWindow.{h,cpp,ui}` | Main window: viewport, sidebar, ADB status, frame polling |
| `ui/ViewportWidget.{h,cpp}` | Emulator screen: frame pacing, drag & drop, keymapper overlay |
| `ui/GlViewport.{h,cpp}` | `QOpenGLWidget` that draws guest frames on the GPU |
| `ui/SettingsDialog.{h,cpp,ui}` | CPU, memory, and device settings |
| `ui/VFlashDialog.{h,cpp}` | V-Flash: inspect or flash a package into a disk image |
| `ui/RomManagerDialog.{h,cpp}` | ROM manager: download, prepare, and inject the ARM bridge |
| `resources/` | Qt resource manifest and application icon |
| `tests/` | QtTest unit and integration tests |

## Provisioning

Two sidebar actions in the `PROVISIONING` section wrap the tools in `../tools`
through `ToolRunner`, which launches them asynchronously and streams their
output into a console:

- **V-Flash** (`VFlashDialog`) opens `tools/bin/vflash`. It can inspect a
  `.qcow2`/`.img` image (filesystem, Android properties, ARM-bridge status) and
  flash a flashable ZIP (Magisk, patches) into it, optionally writing a backup
  first. A successful flash updates the image the emulator will boot.
- **ROM Manager** (`RomManagerDialog`) downloads a base Android image with
  `tools/fetch_image.py`, then optionally injects the ARM translation bridge
  and spoofs a high-end device profile with `tools/inject_arm.py`. The finished
  qcow2 is loaded into the emulator automatically.

`ToolRunner` resolves the tools relative to the build tree; override the
location with `BOUYA_TOOLS=/path/to/tools` and the interpreter with
`BOUYA_PYTHON`.

## Architecture

`EmulatorRunner` owns the emulator process and builds its command line from an
`EmulatorConfig`. It starts the core with a QMP socket (`-qmp
unix:…,server=on,wait=off`, or a named pipe on Windows) and exposes the
endpoint to the rest of the application.

`QmpClient` connects to that endpoint, performs the QMP handshake
(`greeting` → `qmp_capabilities`), and then provides typed helpers
(`stop`, `cont`, `reset`, `systemPowerdown`, `sendKey`) plus a generic
`sendCommand`. Replies are correlated by request id, and asynchronous events
are surfaced through signals. Every call is non-blocking; nothing in the UI
waits on the emulator.

The window reacts to runner state changes, connecting the QMP client once the
guest is running and disconnecting it when the process stops. The ADB indicator
probes the forwarded port rather than shelling out to the `adb` binary.

## Display

The guest screen is mirrored into the window instead of living in a second
window of its own. While the guest runs, `MainWindow` polls QMP `screendump`
at the display refresh rate, loading each PPM into a `QImage`. Exactly one
request is in flight at a time, because the core services `screendump`
synchronously.

`ViewportWidget` receives those frames and presents the newest one at each
display slot; a frame that arrives while another is waiting replaces it, so a
slow host drops frames instead of falling behind. Presentation itself goes
through `GlViewport`, which uploads the frame as a texture and draws it as an
aspect-preserving quad with a one-frame swap interval (vsync). If the host
cannot create an OpenGL context — a container without EGL, an X server without
GLX — `GlViewport::isSupported()` reports it up front and the viewport paints
with `QPainter` instead. The log states which path is active:

    [Bouya] Display: GPU-accelerated presentation.
    [Bouya] Display: software presentation.

Guest 3D acceleration (virgl) and screen mirroring are mutually exclusive: an
accelerated scanout is a texture the core cannot read back, so mirroring stops
with a message after three failed captures. Turn off *3D acceleration* in
Settings to see the picture; the guest then renders with the software
`virtio-gpu-pci` device.

**F11** toggles fullscreen and **Esc** leaves it; both hide the sidebar, the
status line and the viewport margins.

## Testing

```sh
cd build && ctest --output-on-failure
```

Six suites run:

- `emulator_runner` — command-line construction for the configuration matrix.
- `qmp_client` — the client against an in-process QMP server speaking the real
  wire protocol (handshake, replies, events, errors, key encoding).
- `core_integration` — the runner and client against a real `bouya-core`
  binary. It skips cleanly when the binary is not built; set `BOUYA_CORE`
  to run it against a specific build.
- `provisioning` — `ToolRunner` and the two provisioning dialogs against the
  real tools: parsing, process execution, and an end-to-end flash of a package
  into an ext4 image. Needs `mke2fs`; skips cleanly without it.
- `keymapper` — keymap model, engine and overlay.
- `task_e` — drag & drop, ADB client and dialog behaviour.
- `display` — `screendump` encoding, frame pacing (`presentedFrameCount` /
  `droppedFrameCount`), `clearFrame`, and the GL presenter's lifetime.

## Audio and sensors

Two host facilities are wired through FIFOs, so both must exist before the core
starts.

- **Audio** — `AudioOutput` creates `/tmp/bouya-audio-<pid>.fifo`, and the core
  writes PCM into it with `-audiodev wav,id=snd0,path=<fifo>`. A reader thread
  skips the 44-byte RIFF header the wav backend writes once per stream and
  feeds `QAudioSink`. Without Qt Multimedia, or without a sound card, samples
  are counted and dropped instead of failing the launch.
- **Sensors** — `SensorBridge` creates `/tmp/bouya-sensors-<pid>` and
  `<path>.in`, and the core exposes them as
  `-device virtserialport,chardev=bouya-sensors,name=bouya.sensors` on a
  `virtio-serial-pci` controller. The bridge writes one JSON object per line to
  the host-to-guest side of the pipe.

Both are disabled automatically when the core lacks the `wav` audiodev or the
`virtserialport` device, so an older core still runs.

## Notes

- The core is built with libslirp, so `-netdev user,hostfwd=tcp::5555-:5555`
  provides ADB port forwarding without root or a TAP device. `EmulatorRunner`
  still probes `-netdev help` and falls back to a socket netdev if a core
  without slirp is used.
- Sound requires an explicit `-audiodev` backend. The UI prefers `wav` into a
  FIFO (see above) and falls back to `none`, which keeps the guest device
  working without touching host audio.

## License

GPLv2. See `../COPYING`.
