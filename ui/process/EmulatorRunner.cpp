/*
 * VAPlayer - emulator process manager
 *
 * Copyright (C) 2026 VAPlayer contributors
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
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
constexpr char kExecutableName[] = "vaplayer-core.exe";
#else
constexpr char kExecutableName[] = "vaplayer-core";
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

/** KVM device node; VAPLAYER_KVM_DEVICE overrides it for tests/containers. */
QString kvmDevicePath()
{
    const QString override = qEnvironmentVariable("VAPLAYER_KVM_DEVICE");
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

    // Fall back to PATH so an installed vaplayer-core is found.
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
    args << QStringLiteral("-M") << QStringLiteral("q35")
         << QStringLiteral("-accel") << accelerationBackend()
         << QStringLiteral("-smp") << QString::number(qMax(1, m_config.cpuCores))
         << QStringLiteral("-m") << QString::number(qMax(128, m_config.ramMb));

    if (m_config.headless)
        args << QStringLiteral("-display") << QStringLiteral("none");
    else
        args << QStringLiteral("-display") << QStringLiteral("gtk");

    args << QStringLiteral("-no-reboot");

    // Optional direct kernel boot.
    if (!m_config.kernel.isEmpty())
        args << QStringLiteral("-kernel") << m_config.kernel;
    if (!m_config.initrd.isEmpty())
        args << QStringLiteral("-initrd") << m_config.initrd;

    // Storage.
    if (!m_config.diskImage.isEmpty())
        args << QStringLiteral("-drive")
             << QStringLiteral("file=%1,if=virtio,format=raw").arg(m_config.diskImage);

    // Sound needs an explicit backend; the "none" driver keeps the guest
    // device functional without touching host audio hardware.
    if (m_config.enableSound)
        args << QStringLiteral("-audiodev") << QStringLiteral("none,id=snd0");

    // VirtIO devices.
    if (m_config.enableGpu)
        args << QStringLiteral("-device") << QStringLiteral("virtio-gpu-pci");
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

    // Host-to-guest shared folder.  Exported read/write over 9p so files
    // dropped on the host show up inside Android without an ADB round trip.
    if (!m_config.sharedFolderPath.isEmpty()
        && supportsDevice(QStringLiteral("virtio-9p-pci"))) {
        args << QStringLiteral("-fsdev")
             << QStringLiteral("local,id=vaplayer_fs,path=%1,security_model=none")
                    .arg(m_config.sharedFolderPath)
             << QStringLiteral("-device")
             << QStringLiteral("virtio-9p-pci,fsdev=vaplayer_fs,mount_tag=%1")
                    .arg(m_config.sharedFolderTag);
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
        emit errorOccurred(tr("Could not find the vaplayer-core binary. "
                              "Build core/ first or set its path in Settings."));
        return false;
    }

    // A fresh, unique endpoint per run avoids colliding with a stale socket.
#ifdef Q_OS_WIN
    m_qmpEndpoint = QStringLiteral("vaplayer-qmp-%1")
                        .arg(QCoreApplication::applicationPid());
#else
    m_qmpEndpoint = QDir(runtimeDirectory())
                        .absoluteFilePath(QStringLiteral("vaplayer-qmp-%1.sock")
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

    setState(State::Starting);
    emit logLine(tr("Launching: %1 %2")
                     .arg(program, buildArguments().join(QLatin1Char(' '))));
    m_process->start(program, buildArguments());
    return true;
}

void EmulatorRunner::stop(int gracePeriodMs)
{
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
    if (isRunning()) {
        setState(State::Stopping);
        m_process->kill();
    }
}

void EmulatorRunner::onProcessStarted()
{
    setState(State::Running);
    emit started();
}

void EmulatorRunner::onProcessFinished(int exitCode, int exitStatus)
{
    Q_UNUSED(exitStatus)
    emit logLine(tr("Emulator exited with code %1.").arg(exitCode));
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
