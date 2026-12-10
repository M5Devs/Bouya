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

#include "process/EmulatorRunner.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

namespace {

#ifdef Q_OS_WIN
constexpr char kExecutableName[] = "bouya-core.exe";
#else
constexpr char kExecutableName[] = "bouya-core";
#endif

/** Directory holding the QMP socket; short paths keep UNIX sockets valid. */
QString runtimeDirectory()
{
    const QString temp = QStandardPaths::writableLocation(
        QStandardPaths::RuntimeLocation);
    if (!temp.isEmpty() && QDir().mkpath(temp))
        return temp;
    return QDir::tempPath();
}

/** KVM device node; BOUYA_KVM_DEVICE overrides it for tests/containers. */
QString kvmDevicePath()
{
    const QString override = qEnvironmentVariable("BOUYA_KVM_DEVICE");
    return override.isEmpty() ? QStringLiteral("/dev/kvm") : override;
}

/** Run ``<core> <args>`` and return combined output; false on failure. */
bool runProbe(const QString &program, const QStringList &args, QString *output)
{
    QProcess probe;
    probe.start(program, args);
    if (!probe.waitForFinished(5000)) {
        probe.kill();
        return false;
    }
    if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
        return false;
    *output = QString::fromLocal8Bit(probe.readAllStandardOutput())
              + QString::fromLocal8Bit(probe.readAllStandardError());
    return true;
}

} // namespace

EmulatorRunner::EmulatorRunner(QObject *parent)
    : QObject(parent)
{
}

EmulatorRunner::~EmulatorRunner()
{
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(2000);
        }
    }
}

void EmulatorRunner::setConfig(const EmulatorConfig &config)
{
    m_config = config;
}

QString EmulatorRunner::resolveEmulatorPath(const QString &overridePath)
{
    if (!overridePath.isEmpty())
        return overridePath;

    // The core is built next to the UI source tree, i.e. ../core/build/
    // relative to the ui/ directory.  Search a few plausible locations so a
    // developer build and an installed layout both work.
    const QString appDir = QCoreApplication::applicationDirPath();

    const QStringList candidates = {
        QDir(appDir).absoluteFilePath(kExecutableName),
        QDir(appDir).absoluteFilePath(QStringLiteral("../core/build/") + kExecutableName),
        QDir(appDir).absoluteFilePath(QStringLiteral("../../core/build/") + kExecutableName),
        QDir(appDir).absoluteFilePath(QStringLiteral("../../../core/build/") + kExecutableName),
        QDir::current().absoluteFilePath(QStringLiteral("../core/build/") + kExecutableName),
        QDir::current().absoluteFilePath(QStringLiteral("core/build/") + kExecutableName),
    };

    for (const QString &candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.exists() && info.isFile() && info.isExecutable())
            return info.absoluteFilePath();
    }

    // Fall back to PATH so an installed bouya-core is found.
    const QString onPath = QStandardPaths::findExecutable(kExecutableName);
    if (!onPath.isEmpty())
        return onPath;

    return QString();
}

bool EmulatorRunner::isRunning() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

QString EmulatorRunner::qmpEndpointArgument() const
{
#ifdef Q_OS_WIN
    // QEMU expects a pipe name of the form \\.\pipe\<name>.
    return QStringLiteral("pipe:%1,server=on,wait=off").arg(m_qmpEndpoint);
#else
    return QStringLiteral("unix:%1,server=on,wait=off").arg(m_qmpEndpoint);
#endif
}

QString EmulatorRunner::detectAcceleration(const QString &program,
                                           const QString &kvmDevice)
{
    if (program.isEmpty())
        return QStringLiteral("tcg");

    // "-accel help" prints "Accelerators supported in QEMU binary:" followed
    // by one backend name per line, then exits.
    QString output;
    if (!runProbe(program,
                  { QStringLiteral("-accel"), QStringLiteral("help") },
                  &output))
        return QStringLiteral("tcg");

    QStringList available;
    for (const QString &line : output.split(QLatin1Char('\n'))) {
        const QString name = line.trimmed();
        if (name.isEmpty() || name.endsWith(QLatin1Char(':')))
            continue;
        // QEMU annotates some entries, e.g. "kvm (secure)".
        available.append(name.section(QLatin1Char(' '), 0, 0));
    }

    const auto supports = [&available](const QString &name) {
        return available.contains(name);
    };

#if defined(Q_OS_LINUX)
    if (supports(QStringLiteral("kvm"))) {
        const QFileInfo device(kvmDevice);
        if (device.exists() && device.isReadable() && device.isWritable())
            return QStringLiteral("kvm");
    }
#elif defined(Q_OS_WIN)
    // WHPX is the supported Windows hypervisor; MSHV is the Microsoft
    // Hypervisor variant available on newer hosts.
    if (supports(QStringLiteral("whpx")))
        return QStringLiteral("whpx");
    if (supports(QStringLiteral("mshv")))
        return QStringLiteral("mshv");
#elif defined(Q_OS_MACOS)
    if (supports(QStringLiteral("hvf")))
        return QStringLiteral("hvf");
#endif

    return QStringLiteral("tcg");
}

QString EmulatorRunner::accelerationBackend() const
{
    if (!m_accelProbed) {
        m_accelProbed = true;
        m_acceleration = detectAcceleration(
            resolveEmulatorPath(m_config.emulatorPath), kvmDevicePath());
    }
    return m_acceleration;
}

QString EmulatorRunner::probeCacheKey() const
{
    const QString program = resolveEmulatorPath(m_config.emulatorPath);
    if (program.isEmpty())
        return QString();

    const QFileInfo info(program);
    const QString fingerprint =
        QStringLiteral("%1|%2|%3")
            .arg(info.absoluteFilePath())
            .arg(info.size())
            .arg(info.lastModified().toSecsSinceEpoch());
    return QString::fromLatin1(
        QCryptographicHash::hash(fingerprint.toUtf8(),
                                 QCryptographicHash::Sha1).toHex());
}

bool EmulatorRunner::loadCachedDevices(QStringList *devices) const
{
    const QString key = probeCacheKey();
    if (key.isEmpty())
        return false;

    QSettings settings;
    const QString path = QStringLiteral("coreProbe/%1/devices").arg(key);
    if (!settings.contains(path))
        return false;
    *devices = settings.value(path).toStringList();
    return true;
}

void EmulatorRunner::storeCachedDevices(const QStringList &devices) const
{
    const QString key = probeCacheKey();
    if (key.isEmpty())
        return;

    QSettings settings;
    settings.setValue(QStringLiteral("coreProbe/%1/devices").arg(key),
                      devices);
}

bool EmulatorRunner::supportsUserNetdev() const
{
    if (m_userNetdevProbed)
        return m_hasUserNetdev;

    m_userNetdevProbed = true;
    m_hasUserNetdev = false;

    const QString program = resolveEmulatorPath(m_config.emulatorPath);
    if (program.isEmpty())
        return false;

    const QString key = probeCacheKey();
    const QString cachePath = QStringLiteral("coreProbe/%1/userNetdev").arg(key);
    if (!key.isEmpty()) {
        QSettings settings;
        if (settings.contains(cachePath)) {
            m_hasUserNetdev = settings.value(cachePath).toBool();
            return m_hasUserNetdev;
        }
    }

    // "-netdev help" lists the compiled-in backends and exits immediately.
    QString output;
    if (!runProbe(program,
                  { QStringLiteral("-netdev"), QStringLiteral("help") },
                  &output))
        return false;

    // Match the backend name as a whole word on its own line.
    m_hasUserNetdev = output.contains(
        QRegularExpression(QStringLiteral("(^|\\s)user(\\s|$)")));

    if (!key.isEmpty()) {
        QSettings settings;
        settings.setValue(cachePath, m_hasUserNetdev);
    }
    return m_hasUserNetdev;
}

QString EmulatorRunner::frameBufferPath() const
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    return QDir(dir).filePath(QStringLiteral("bouya-fb-%1.bin")
                                  .arg(QCoreApplication::applicationPid()));
}

QString EmulatorRunner::audioFifoPath() const
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    return QDir(dir).filePath(QStringLiteral("bouya-audio-%1.fifo")
                                  .arg(QCoreApplication::applicationPid()));
}

QString EmulatorRunner::sensorPipePath() const
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    return QDir(dir).filePath(QStringLiteral("bouya-sensors-%1")
                                  .arg(QCoreApplication::applicationPid()));
}

bool EmulatorRunner::supportsWavAudio() const
{
    if (m_wavAudioProbed)
        return m_hasWavAudio;

    m_wavAudioProbed = true;
    m_hasWavAudio = false;

    const QString program = resolveEmulatorPath(m_config.emulatorPath);
    if (program.isEmpty())
        return false;

    // "-audiodev help" lists the compiled-in audio backends.
    QString output;
    if (!runProbe(program,
                  { QStringLiteral("-audiodev"), QStringLiteral("help") },
                  &output))
        return false;

    m_hasWavAudio = output.contains(QStringLiteral("wav"));
    return m_hasWavAudio;
}

bool EmulatorRunner::supportsFrameTransport() const
{
    if (m_frameTransportProbed)
        return m_hasFrameTransport;

    m_frameTransportProbed = true;
    m_hasFrameTransport = false;

    const QString program = resolveEmulatorPath(m_config.emulatorPath);
    if (program.isEmpty())
        return false;

    // "-help" lists every option the binary understands and exits.
    QString output;
    if (!runProbe(program, { QStringLiteral("-help") }, &output))
        return false;

    m_hasFrameTransport = output.contains(QStringLiteral("-bouya-fb"));
    return m_hasFrameTransport;
}

bool EmulatorRunner::supportsDevice(const QString &model) const
{
    if (!m_devicesProbed) {
        m_devicesProbed = true;

        if (loadCachedDevices(&m_availableDevices)) {
            return m_availableDevices.contains(model);
        }

        const QString program = resolveEmulatorPath(m_config.emulatorPath);
        if (!program.isEmpty()) {
            // "-device help" prints one "name \"<model>\", bus ..." line per
            // compiled-in device and exits immediately.
            QString output;
            if (runProbe(program,
                         { QStringLiteral("-device"), QStringLiteral("help") },
                         &output)) {
                const QRegularExpression line(
                    QStringLiteral("name \"([^\"]+)\""));
                auto it = line.globalMatch(output);
                while (it.hasNext())
                    m_availableDevices.append(it.next().captured(1));

                // Only persist a successful probe; a missing core must be
                // retried on the next run.
                storeCachedDevices(m_availableDevices);
            }
        }
    }

    // An unknown core cannot be probed, so assume the device is present and
    // let the core report a hard error if it is not.
    if (m_availableDevices.isEmpty())
        return true;

    return m_availableDevices.contains(model);
}

QStringList EmulatorRunner::buildArguments() const
{
    QStringList args;

    // Machine and CPU.  Hardware acceleration is chosen at runtime so KVM,
    // WHPX/MSHV and HVF are used where available, with TCG as the fallback.
    const QString accel = accelerationBackend();
    args << QStringLiteral("-M") << QStringLiteral("q35")
         << QStringLiteral("-accel") << accel
         << QStringLiteral("-smp") << QString::number(qMax(1, m_config.cpuCores))
         << QStringLiteral("-m") << QString::number(qMax(128, m_config.ramMb));

    // Android guests fault on the bare qemu64 default: ART's compiled stubs
    // use SSE4.x/POPCNT and abort inside JNI_CreateJavaVM, which turns the
    // framework into a crash loop.  TCG therefore gets the full emulated CPU
    // and hardware acceleration passes the host CPU through.
    args << QStringLiteral("-cpu")
         << (accel == QLatin1String("tcg") ? QStringLiteral("max")
                                           : QStringLiteral("host"));

    // A virgl device only realizes behind a GL-capable display backend.
    // "egl-headless" provides an offscreen EGL context without opening a
    // second window, which is what an embedded front-end needs.  When the core
    // has no virgl support, or a previous launch showed the host cannot create
    // a GL context, the software device is used instead.
    const bool glGpu = m_config.enableGpu && m_config.enableGl
                       && !m_softwareGpuOnly
                       && supportsDevice(QStringLiteral("virtio-gpu-gl-pci"));

    if (glGpu)
        args << QStringLiteral("-display") << QStringLiteral("egl-headless");
    else if (m_config.headless)
        args << QStringLiteral("-display") << QStringLiteral("none");
    else
        args << QStringLiteral("-display") << QStringLiteral("gtk");

    args << QStringLiteral("-no-reboot");

    // Optional direct kernel boot.
    if (!m_config.kernel.isEmpty())
        args << QStringLiteral("-kernel") << m_config.kernel;
    if (!m_config.initrd.isEmpty())
        args << QStringLiteral("-initrd") << m_config.initrd;
    if (!m_config.append.isEmpty())
        args << QStringLiteral("-append") << m_config.append;

    // Storage.  The cooked images are qcow2 while a dd'd disk is raw, so the
    // format follows the file rather than being assumed.
    if (!m_config.diskImage.isEmpty()) {
        const QString fmt = m_config.diskImage.endsWith(QLatin1String(".qcow2"),
                                                        Qt::CaseInsensitive)
                                ? QStringLiteral("qcow2")
                                : QStringLiteral("raw");
        args << QStringLiteral("-drive")
             << QStringLiteral("file=%1,if=virtio,format=%2")
                    .arg(m_config.diskImage, fmt);
    }
    if (!m_config.cdromImage.isEmpty())
        args << QStringLiteral("-cdrom") << m_config.cdromImage;

    // Sound needs an explicit backend.  The wav backend writes PCM into a FIFO
    // the front-end plays through QAudioSink; when it is unavailable the
    // "none" driver keeps the guest device functional without host audio.
    if (m_config.enableSound) {
        // The wav backend needs its FIFO to exist already; the front-end
        // creates it through AudioOutput before the core is launched.
        if (m_config.enableAudioOutput && supportsWavAudio()
            && QFileInfo::exists(audioFifoPath()))
            args << QStringLiteral("-audiodev")
                 << QStringLiteral("wav,id=snd0,path=%1").arg(audioFifoPath());
        else
            args << QStringLiteral("-audiodev") << QStringLiteral("none,id=snd0");
    }

    // VirtIO devices.
    if (m_config.enableGpu)
        args << QStringLiteral("-device")
             << (glGpu ? QStringLiteral("virtio-gpu-gl-pci")
                       : QStringLiteral("virtio-gpu-pci"));
    else
        // Without virtio-gpu the guest still needs a scanout: stdvga is the
        // device Android-x86's SurfaceFlinger falls back to for software EGL.
        args << QStringLiteral("-vga") << QStringLiteral("std");
    if (m_config.enableSound)
        args << QStringLiteral("-device") << QStringLiteral("virtio-sound-pci,audiodev=snd0");
    if (m_config.enableTablet)
        args << QStringLiteral("-device") << QStringLiteral("virtio-tablet-pci");
    // A multitouch screen is the natural target for the keymapper's synthetic
    // taps and drags; the keyboard carries the mapped key events.
    if (m_config.enableMultitouch
        && supportsDevice(QStringLiteral("virtio-multitouch-pci")))
        args << QStringLiteral("-device") << QStringLiteral("virtio-multitouch-pci");
    if (m_config.enableKeyboard)
        args << QStringLiteral("-device") << QStringLiteral("virtio-keyboard-pci");
    if (m_config.enableNetwork) {
        args << QStringLiteral("-device")
             << QStringLiteral("virtio-net-pci,netdev=n0");
        if (m_config.enableAdbForward && supportsUserNetdev()) {
            // User-mode networking is the only backend that can forward a
            // guest port to the host; it is present when the core was built
            // with libslirp.
            args << QStringLiteral("-netdev")
                 << QStringLiteral("user,id=n0,hostfwd=tcp::%1-:%1")
                        .arg(m_config.adbPort);
        } else {
            // Fall back to a point-to-point socket backend so the NIC still
            // has a valid netdev to attach to.
            args << QStringLiteral("-netdev")
                 << QStringLiteral("socket,id=n0,listen=:0");
        }
    }

    // Host sensors reach the guest through a virtio-serial port backed by a
    // pipe chardev; the front-end writes one JSON object per line.
    // The pipe chardev needs both FIFOs to exist, which SensorBridge creates.
    if (m_config.enableSensors
        && QFileInfo::exists(sensorPipePath())
        && QFileInfo::exists(sensorPipePath() + QStringLiteral(".in"))
        && supportsDevice(QStringLiteral("virtserialport"))) {
        args << QStringLiteral("-device") << QStringLiteral("virtio-serial-pci");
        args << QStringLiteral("-chardev")
             << QStringLiteral("pipe,id=bouya-sensors,path=%1")
                    .arg(sensorPipePath());
        args << QStringLiteral("-device")
             << QStringLiteral("virtserialport,chardev=bouya-sensors,"
                               "name=bouya.sensors");
    }

    // Host-to-guest shared folder.  Exported read/write over 9p so files
    // dropped on the host show up inside Android without an ADB round trip.
    if (!m_config.sharedFolderPath.isEmpty()
        && supportsDevice(QStringLiteral("virtio-9p-pci"))) {
        args << QStringLiteral("-fsdev")
             << QStringLiteral("local,id=bouya_fs,path=%1,security_model=none")
                    .arg(m_config.sharedFolderPath)
             << QStringLiteral("-device")
             << QStringLiteral("virtio-9p-pci,fsdev=bouya_fs,mount_tag=%1")
                    .arg(m_config.sharedFolderTag);
    }

    // Frame transport: the core streams the guest scanout into a shared file
    // that the front-end maps, instead of answering QMP screendump requests.
    if (supportsFrameTransport()) {
        QFile::remove(frameBufferPath());
        args << QStringLiteral("-bouya-fb") << frameBufferPath();
    }

    // Control channel.
    args << QStringLiteral("-qmp") << qmpEndpointArgument();

    args << QStringLiteral("-serial") << QStringLiteral("none");

    if (!m_config.extraArguments.isEmpty())
        args << m_config.extraArguments;

    return args;
}

bool EmulatorRunner::start()
{
    if (isRunning()) {
        emit errorOccurred(tr("The emulator is already running."));
        return false;
    }

    const QString program = resolveEmulatorPath(m_config.emulatorPath);
    if (program.isEmpty()) {
        emit errorOccurred(tr("Could not find the bouya-core binary. "
                              "Build core/ first or set its path in Settings."));
        return false;
    }

    // A fresh, unique endpoint per run avoids colliding with a stale socket.
#ifdef Q_OS_WIN
    m_qmpEndpoint = QStringLiteral("bouya-qmp-%1")
                        .arg(QCoreApplication::applicationPid());
#else
    m_qmpEndpoint = QDir(runtimeDirectory())
                        .absoluteFilePath(QStringLiteral("bouya-qmp-%1.sock")
                                              .arg(QCoreApplication::applicationPid()));
    QFile::remove(m_qmpEndpoint);
#endif

    if (!m_process) {
        m_process = new QProcess(this);
        m_process->setProcessChannelMode(QProcess::SeparateChannels);
        connect(m_process, &QProcess::started,
                this, &EmulatorRunner::onProcessStarted);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        connect(m_process, &QProcess::finished,
                this, &EmulatorRunner::onProcessFinished);
#else
        connect(m_process,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &EmulatorRunner::onProcessFinished);
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        connect(m_process, &QProcess::errorOccurred,
                this, &EmulatorRunner::onProcessError);
#else
        connect(m_process,
                QOverload<QProcess::ProcessError>::of(&QProcess::error),
                this, &EmulatorRunner::onProcessError);
#endif
        connect(m_process, &QProcess::readyReadStandardOutput,
                this, &EmulatorRunner::onReadyReadStandardOutput);
        connect(m_process, &QProcess::readyReadStandardError,
                this, &EmulatorRunner::onReadyReadStandardError);
    }

    m_stopRequested = false;
    setState(State::Starting);
    emit logLine(tr("Launching: %1 %2")
                     .arg(program, buildArguments().join(QLatin1Char(' '))));
    m_process->start(program, buildArguments());
    return true;
}

void EmulatorRunner::stop(int gracePeriodMs)
{
    // An explicit stop must never be undone by the virgl fallback retry.
    m_stopRequested = true;
    if (!isRunning()) {
        setState(State::Stopped);
        return;
    }

    setState(State::Stopping);
    m_process->terminate();

    // Escalate to a hard kill if the process does not exit in time.
    QTimer::singleShot(gracePeriodMs, this, [this]() {
        if (isRunning()) {
            emit logLine(tr("Emulator did not exit in time; killing it."));
            m_process->kill();
        }
    });
}

void EmulatorRunner::kill()
{
    m_stopRequested = true;
    if (isRunning()) {
        setState(State::Stopping);
        m_process->kill();
    }
}

void EmulatorRunner::onProcessStarted()
{
    m_startupOutput.clear();
    setState(State::Running);
    emit started();
}

void EmulatorRunner::onProcessFinished(int exitCode, int exitStatus)
{
    Q_UNUSED(exitStatus)
    emit logLine(tr("Emulator exited with code %1.").arg(exitCode));

    // A virgl launch fails fast on a host without a usable GL context: the
    // core reports either "The display backend does not have OpenGL support
    // enabled" (device realize) or an "egl:" initialisation error.  Retry once
    // with the software GPU so the user still gets a running emulator.
    const bool glFailure = !m_stopRequested && m_config.enableGl
        && !m_softwareGpuOnly
        && (m_startupOutput.contains(QStringLiteral("OpenGL"),
                                     Qt::CaseInsensitive)
            || m_startupOutput.contains(QStringLiteral("egl"),
                                        Qt::CaseInsensitive));
    if (glFailure && exitCode != 0) {
        m_softwareGpuOnly = true;
        emit logLine(tr("VirGL is unavailable on this host; "
                        "falling back to software virtio-gpu-pci."));
        setState(State::Stopped);
        emit stopped();
        QTimer::singleShot(0, this, [this]() { start(); });
        return;
    }

    setState(State::Stopped);
    emit stopped();
}

void EmulatorRunner::onProcessError()
{
    emit errorOccurred(tr("Failed to start the emulator: %1")
                           .arg(m_process->errorString()));
    setState(State::Stopped);
}

void EmulatorRunner::onReadyReadStandardOutput()
{
    drainChannel(m_process, false);
}

void EmulatorRunner::onReadyReadStandardError()
{
    drainChannel(m_process, true);
}

void EmulatorRunner::drainChannel(QProcess *process, bool standardError)
{
    if (!process)
        return;

    const QByteArray chunk = standardError ? process->readAllStandardError()
                                           : process->readAllStandardOutput();
    if (chunk.isEmpty())
        return;

    const QString text = QString::fromLocal8Bit(chunk);
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("[\r\n]")),
                                         Qt::SkipEmptyParts);

    // Keep a bounded tail of the output: it is scanned for the GL failure that
    // triggers the software-GPU retry, and never needed beyond a few kilobytes.
    m_startupOutput += text;
    if (m_startupOutput.size() > 8192)
        m_startupOutput = m_startupOutput.right(8192);

    for (const QString &line : lines)
        emit logLine(line);
}

void EmulatorRunner::setState(State state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged(m_state);
}
