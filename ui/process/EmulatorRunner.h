/*
 * Bouya - emulator process manager
 *
 * Copyright (C) 2026 Bouya contributors
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 2 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef BOUYA_EMULATORRUNNER_H
#define BOUYA_EMULATORRUNNER_H

#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;

/**
 * Describes a single emulator invocation.  The values map directly onto the
 * command line passed to bouya-core.
 */
struct EmulatorConfig
{
    int ramMb = 2048;               ///< Guest RAM in megabytes.
    int cpuCores = 4;               ///< Number of virtual CPUs.

    QString emulatorPath;           ///< Overrides automatic discovery when set.
    QString diskImage;              ///< Disk image backing the guest (qcow2 or raw).
    QString cdromImage;             ///< ISO booted as a CD-ROM (live media).
    QString kernel;                 ///< Optional kernel image (direct boot).
    QString initrd;                 ///< Optional initial ramdisk.
    QString append;                 ///< Kernel command line for a direct boot.
    QStringList extraArguments;     ///< Passed through verbatim.

    bool enableGpu = true;          ///< virtio-gpu-pci
    /**
     * Prefer the virgl-backed ``virtio-gpu-gl-pci`` device, which gives the
     * guest host GPU acceleration for OpenGL ES.  Ignored when the core was
     * built without virglrenderer, or after a launch proved the host cannot
     * create a GL context (the runner then falls back to ``virtio-gpu-pci``).
     */
    bool enableGl = true;
    bool enableSound = true;        ///< virtio-sound-pci
    /**
     * Play guest audio on the host.  The core's wav backend writes PCM into a
     * FIFO the front-end drains into QAudioSink; without it the sound device
     * still exists but its backend is "none".
     */
    bool enableAudioOutput = true;

    /**
     * Expose the ``bouya.sensors`` virtio-serial port so host sensor readings
     * reach the guest (see SensorBridge).
     */
    bool enableSensors = true;
    bool enableNetwork = true;      ///< virtio-net-pci
    bool enableTablet = true;       ///< virtio-tablet-pci

    bool headless = true;           ///< No host display window from the core.
    bool enableAdbForward = true;   ///< Forward guest 5555 to host 5555.

    /** Android device debugging bridge port exposed on the host. */
    quint16 adbPort = 5555;

    bool enableMultitouch = true;   ///< virtio-multitouch-pci (touch screen).
    bool enableKeyboard = true;     ///< virtio-keyboard-pci (keymapper input).

    /**
     * Host directory exported to the guest over VirtFS (``-virtfs``).  The
     * guest mounts it as a 9p filesystem; Bouya uses it as the shared
     * folder that files dropped on the host appear in.
     */
    QString sharedFolderPath;
    QString sharedFolderTag = QStringLiteral("bouya");
};

/**
 * Launches and supervises a bouya-core process.
 *
 * The runner owns the child process, forwards its console output as logLine()
 * signals and exposes the QMP endpoint so the UI can drive the guest.
 */
class EmulatorRunner : public QObject
{
    Q_OBJECT

public:
    enum class State {
        Stopped,
        Starting,
        Running,
        Stopping,
    };
    Q_ENUM(State)

    explicit EmulatorRunner(QObject *parent = nullptr);
    ~EmulatorRunner() override;

    void setConfig(const EmulatorConfig &config);
    EmulatorConfig config() const { return m_config; }

    /** Locate the bouya-core binary, honouring config.emulatorPath. */
    static QString resolveEmulatorPath(const QString &overridePath = QString());

    /**
     * Pick the fastest acceleration backend the host and core can provide.
     *
     * The core's ``-accel help`` output is used to learn which backends were
     * compiled in.  Priority is KVM on Linux (only when *kvmDevice* is
     * readable and writable), WHPX then MSHV on Windows, and HVF on macOS.
     * TCG is the portable fallback when no hardware hypervisor is usable.
     *
     * Exposed for testing; ``program`` may be empty, in which case TCG is
     * returned because nothing can be verified.
     */
    static QString detectAcceleration(
        const QString &program,
        const QString &kvmDevice = QStringLiteral("/dev/kvm"));

    /** Path (or Windows pipe name) of the QMP control channel. */
    QString qmpEndpoint() const { return m_qmpEndpoint; }

    /**
     * Path of the shared file the core publishes guest frames into
     * (``-bouya-fb``).  Stable for the lifetime of the runner.
     */
    QString frameBufferPath() const;

    /**
     * FIFO the core's wav backend writes guest audio into, or an empty string
     * when audio output is disabled or the core has no ``wav`` audiodev.
     * The file is created by audioFifoPath()'s owner before start().
     */
    QString audioFifoPath() const;

    /** Pipe chardev base path for the sensor port (``<base>``/``<base>.in``). */
    QString sensorPipePath() const;

    /**
     * True when the core advertises the ``wav`` audio backend, which is what
     * makes guest audio available to the front-end.  Probed once and cached.
     */
    bool supportsWavAudio() const;

    /**
     * True when the core supports the ``-bouya-fb`` frame transport, probed
     * once from ``-help`` and cached per core binary.  When it is missing the
     * front-end falls back to polling QMP ``screendump``.
     */
    bool supportsFrameTransport() const;

    /**
     * QEMU "-qmp" argument value for the current endpoint.  Windows uses a
     * named pipe, other platforms a UNIX domain socket.
     */
    QString qmpEndpointArgument() const;

    State state() const { return m_state; }
    bool isRunning() const;

    /** Build the argument list for the current configuration (testable). */
    QStringList buildArguments() const;

    /** Acceleration backend selected for the configured core. */
    QString accelerationBackend() const;

    /**
     * True once a virgl launch has failed and the runner switched to the
     * software ``virtio-gpu-pci`` device for this session.
     */
    bool softwareGpuFallbackActive() const { return m_softwareGpuOnly; }

    /**
     * True when the core advertises the user-mode ("slirp") network backend,
     * which is required for host port forwarding.  Probed lazily on first use
     * and cached.
     */
    bool supportsUserNetdev() const;

    /**
     * True when the core supports the given ``-device`` model (e.g.
     * "virtio-9p-pci", "virtio-multitouch-pci").  Probed lazily via
     * ``-device help`` and cached per model name.
     */
    bool supportsDevice(const QString &model) const;

    /** Start the emulator.  Returns false if the binary cannot be located. */
    bool start();

    /**
     * Request a graceful shutdown: QMP quit is issued by the caller through the
     * QmpClient; this method terminates the process, escalating to a kill if it
     * does not exit in time.
     */
    void stop(int gracePeriodMs = 3000);

    /** Immediately kill the process, without a graceful request. */
    void kill();

signals:
    void stateChanged(EmulatorRunner::State state);
    void started();
    void stopped();
    void errorOccurred(const QString &message);
    void logLine(const QString &line);

private slots:
    void onProcessStarted();
    void onProcessFinished(int exitCode, int exitStatus);
    void onProcessError();
    void onReadyReadStandardOutput();
    void onReadyReadStandardError();

private:
    void setState(State state);
    void drainChannel(class QProcess *process, bool standardError);

    /**
     * Fingerprint of the core binary (absolute path, size, mtime), hashed so
     * it is safe to use as a QSettings key.  Empty when no core is found.
     */
    QString probeCacheKey() const;

    bool loadCachedDevices(QStringList *devices) const;
    void storeCachedDevices(const QStringList &devices) const;

    QProcess *m_process = nullptr;
    EmulatorConfig m_config;
    State m_state = State::Stopped;
    QString m_qmpEndpoint;

    mutable bool m_accelProbed = false;
    mutable QString m_acceleration;

    mutable bool m_userNetdevProbed = false;
    mutable bool m_hasUserNetdev = false;

    mutable bool m_devicesProbed = false;
    mutable QStringList m_availableDevices;

    mutable bool m_frameTransportProbed = false;
    mutable bool m_hasFrameTransport = false;
    mutable bool m_wavAudioProbed = false;
    mutable bool m_hasWavAudio = false;

    /**
     * Set when a virgl launch failed because the host has no usable GL
     * context.  The next start() uses the software GPU device instead.
     */
    bool m_softwareGpuOnly = false;
    /** True while an explicit stop()/kill() is in flight. */
    bool m_stopRequested = false;
    /** Recent core output, scanned for the GL failure that triggers fallback. */
    QString m_startupOutput;
};

#endif // BOUYA_EMULATORRUNNER_H
