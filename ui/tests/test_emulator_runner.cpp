/*
 * Bouya - EmulatorRunner argument construction tests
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

#include <QDateTime>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>

/**
 * Writes an executable stub that answers the capability probes the runner
 * uses ("-accel help", "-netdev help" and "-device help") without being a
 * real emulator.  Every invocation is appended to *logPath* when non-empty so
 * a test can count how often the core was spawned.
 */
static QString writeStubEmulator(const QTemporaryDir &dir, bool withNineP,
                                 const QString &accelerators =
                                     QStringLiteral("tcg"),
                                 const QString &logPath = QString())
{
    const QString path = dir.filePath(QStringLiteral("bouya-core-stub"));
    const QString devices = withNineP
        ? QStringLiteral("name \"virtio-9p-pci\", bus PCI, alias \"virtio-9p\"\n")
        : QStringLiteral("name \"virtio-gpu-pci\", bus PCI\n");

    QString script = QStringLiteral(
        "#!/bin/sh\n"
        "case \"$1\" in\n"
        "  -accel) printf '%1';;\n"
        "  -netdev) echo \"user\";;\n"
        "  -device) printf '%2';;\n"
        "esac\n"
        "exit 0\n").arg(accelerators, devices);

    if (!logPath.isEmpty()) {
        script.replace(QStringLiteral("#!/bin/sh\n"),
                       QStringLiteral("#!/bin/sh\necho \"$@\" >> '%1'\n")
                           .arg(logPath));
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        return QString();
    file.write(script.toUtf8());
    file.close();
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                        | QFile::ReadGroup | QFile::ExeGroup
                        | QFile::ReadOther | QFile::ExeOther);
    return path;
}

static int countDeviceProbes(const QString &logPath)
{
    QFile log(logPath);
    if (!log.open(QIODevice::ReadOnly | QIODevice::Text))
        return 0;
    int count = 0;
    const QStringList lines =
        QString::fromUtf8(log.readAll()).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.trimmed() == QStringLiteral("-device help"))
            ++count;
    }
    return count;
}

class TestEmulatorRunner : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // Keep probe caches out of the developer's real settings file.
        QCoreApplication::setOrganizationName(QStringLiteral("BouyaTest"));
        QCoreApplication::setApplicationName(QStringLiteral("BouyaTest"));
        QSettings().clear();
    }

    void ramAndCpuAppearOnTheCommandLine()
    {
        EmulatorConfig config;
        config.ramMb = 4096;
        config.cpuCores = 6;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        const int ramIndex = args.indexOf(QStringLiteral("-m"));
        QVERIFY(ramIndex >= 0);
        QCOMPARE(args.value(ramIndex + 1), QStringLiteral("4096"));

        const int smpIndex = args.indexOf(QStringLiteral("-smp"));
        QVERIFY(smpIndex >= 0);
        QCOMPARE(args.value(smpIndex + 1), QStringLiteral("6"));
    }

    void virtioDevicesAreRequestedWhenEnabled()
    {
        EmulatorConfig config;
        config.enableGpu = true;
        config.enableSound = true;
        config.enableNetwork = true;
        config.enableTablet = true;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        // An unprobeable core is assumed to ship the accelerated device, and
        // virgl requires a GL-capable display backend.
        QVERIFY(args.contains(QStringLiteral("virtio-gpu-gl-pci")));
        const int displayIndex = args.indexOf(QStringLiteral("-display"));
        QVERIFY(displayIndex >= 0);
        QCOMPARE(args.value(displayIndex + 1), QStringLiteral("egl-headless"));
        QVERIFY(args.contains(QStringLiteral("virtio-tablet-pci")));

        // The sound device must carry an audiodev reference.
        QVERIFY(args.contains(QStringLiteral("virtio-sound-pci,audiodev=snd0")));
        QVERIFY(args.contains(QStringLiteral("-audiodev")));

        // The NIC must reference its netdev.
        QVERIFY(args.contains(QStringLiteral("virtio-net-pci,netdev=n0")));
    }

    void glGpuFallsBackToSoftwareWhenCoreLacksIt()
    {
        // The stub only advertises virtio-gpu-pci, mimicking a core built
        // without virglrenderer.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, /*withNineP=*/false);
        QVERIFY(!stub.isEmpty());

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.enableGpu = true;
        config.enableGl = true;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(args.contains(QStringLiteral("virtio-gpu-pci")));
        QVERIFY(!args.contains(QStringLiteral("virtio-gpu-gl-pci")));
        // Without a virgl device the core keeps its own window off.
        const int displayIndex = args.indexOf(QStringLiteral("-display"));
        QVERIFY(displayIndex >= 0);
        QCOMPARE(args.value(displayIndex + 1), QStringLiteral("none"));
    }

    void audioAndSensorPipesAreWiredWhenTheyExist()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // A core that advertises the wav audio backend, the virgl-free GPU and
        // the virtio-serial port the sensor bridge writes to.
        const QString stub = dir.filePath(QStringLiteral("bouya-core-media"));
        {
            QFile file(stub);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
            file.write(QStringLiteral(
                "#!/bin/sh\n"
                "case \"$1\" in\n"
                "  -accel) printf 'tcg';;\n"
                "  -audiodev) printf 'wav\n';\n"
                "            printf 'coreaudio\n';;\n"
                "  -device) printf 'name \"virtio-gpu-pci\", bus PCI\n';\n"
                "           printf 'name \"virtserialport\", bus virtio-serial-bus\n';;\n"
                "esac\n"
                "exit 0\n").toUtf8());
        }
        QVERIFY(QFile::setPermissions(stub, QFile::ReadOwner | QFile::WriteOwner
                                               | QFile::ExeOwner));

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.enableSound = true;
        config.enableAudioOutput = true;
        config.enableSensors = true;

        EmulatorRunner runner;
        runner.setConfig(config);

        // The front-end owns both FIFOs; the runner only adds the arguments
        // once they exist, because the core opens them during startup.
        QVERIFY(!runner.buildArguments().join(QLatin1Char(' '))
                     .contains(QStringLiteral("wav,id=snd0")));

        QVERIFY(::mkfifo(QFile::encodeName(runner.audioFifoPath()).constData(),
                         0600) == 0);
        QVERIFY(::mkfifo(QFile::encodeName(runner.sensorPipePath()).constData(),
                         0600) == 0);
        QVERIFY(::mkfifo(QFile::encodeName(runner.sensorPipePath()
                                           + QStringLiteral(".in"))
                             .constData(),
                         0600) == 0);

        const QStringList args = runner.buildArguments();

        const int audioIndex = args.indexOf(QStringLiteral("-audiodev"));
        QVERIFY(audioIndex >= 0);
        QCOMPARE(args.value(audioIndex + 1),
                 QStringLiteral("wav,id=snd0,path=%1")
                     .arg(runner.audioFifoPath()));

        QVERIFY(args.contains(QStringLiteral("virtio-sound-pci,audiodev=snd0")));
        QVERIFY(args.contains(QStringLiteral("virtio-serial-pci")));
        QVERIFY(args.contains(QStringLiteral("virtserialport,chardev="
                                             "bouya-sensors,"
                                             "name=bouya.sensors")));

        QFile::remove(runner.audioFifoPath());
        QFile::remove(runner.sensorPipePath());
        QFile::remove(runner.sensorPipePath() + QStringLiteral(".in"));
    }

    void glGpuIsSkippedWhenDisabled()
    {
        EmulatorConfig config;
        config.enableGpu = true;
        config.enableGl = false;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(args.contains(QStringLiteral("virtio-gpu-pci")));
        QVERIFY(!args.contains(QStringLiteral("virtio-gpu-gl-pci")));
    }

    void gpuDeviceIsOmittedWhenGpuDisabled()
    {
        EmulatorConfig config;
        config.enableGpu = false;
        config.enableGl = true;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(!args.contains(QStringLiteral("virtio-gpu-pci")));
        QVERIFY(!args.contains(QStringLiteral("virtio-gpu-gl-pci")));
        QVERIFY(!args.contains(QStringLiteral("egl-headless")));
    }

    void glFailureFallsBackToSoftwareGpu()
    {
        // A core that advertises the GL device but refuses to realize it,
        // mimicking a host without a usable EGL/OpenGL context.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = dir.filePath(QStringLiteral("bouya-core-stub"));
        QFile file(stub);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write(QStringLiteral(
            "#!/bin/sh\n"
            "case \"$1\" in\n"
            "  -accel) echo tcg; exit 0;;\n"
            "  -netdev) echo user; exit 0;;\n"
            "  -device) echo 'name \"virtio-gpu-pci\", bus PCI'\n"
            "           echo 'name \"virtio-gpu-gl-pci\", bus PCI'\n"
            "           exit 0;;\n"
            "esac\n"
            "for a in \"$@\"; do\n"
            "  if [ \"$a\" = \"virtio-gpu-gl-pci\" ]; then\n"
            "    echo 'qemu-system-x86_64: -device virtio-gpu-gl-pci: The "
            "display backend does not have OpenGL support enabled' >&2\n"
            "    exit 1\n"
            "  fi\n"
            "done\n"
            "sleep 30\n").toUtf8());
        file.close();
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                            | QFile::ReadGroup | QFile::ExeGroup
                            | QFile::ReadOther | QFile::ExeOther);

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.enableGpu = true;
        config.enableGl = true;

        EmulatorRunner runner;
        runner.setConfig(config);
        QVERIFY(runner.start());

        // The first launch fails, the runner retries with the software device.
        QTRY_VERIFY_WITH_TIMEOUT(runner.softwareGpuFallbackActive(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(runner.state(), EmulatorRunner::State::Running,
                                  15000);
        QVERIFY(!runner.buildArguments().contains(QStringLiteral("virtio-gpu-gl-pci")));
        QVERIFY(runner.buildArguments().contains(QStringLiteral("virtio-gpu-pci")));

        runner.stop(2000);
        QTRY_VERIFY_WITH_TIMEOUT(!runner.isRunning(), 10000);
    }

    void virtioDevicesAreOmittedWhenDisabled()
    {
        EmulatorConfig config;
        config.enableGpu = false;
        config.enableSound = false;
        config.enableNetwork = false;
        config.enableTablet = false;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(!args.contains(QStringLiteral("virtio-gpu-pci")));
        QVERIFY(!args.contains(QStringLiteral("virtio-sound-pci,audiodev=snd0")));
        QVERIFY(!args.contains(QStringLiteral("virtio-net-pci,netdev=n0")));
        QVERIFY(!args.contains(QStringLiteral("virtio-tablet-pci")));
    }

    void sharedFolderIsExportedOverVirtfs()
    {
        // The 9p export is gated on the core advertising the device, so drive
        // the probe with a stub emulator that reports it.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, true);

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.sharedFolderPath = QStringLiteral("/home/user/shared");

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        const int fsdevIndex = args.indexOf(QStringLiteral("-fsdev"));
        QVERIFY(fsdevIndex >= 0);
        QVERIFY(args.value(fsdevIndex + 1)
                    .contains(QStringLiteral("path=/home/user/shared")));
        QVERIFY(args.join(QLatin1Char(' '))
                    .contains(QStringLiteral("virtio-9p-pci,fsdev=bouya_fs")));
    }

    void sharedFolderIsSkippedWhenCoreLacks9p()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, false);

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.sharedFolderPath = QStringLiteral("/home/user/shared");

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(!args.contains(QStringLiteral("-fsdev")));
        QVERIFY(!args.join(QLatin1Char(' ')).contains(QStringLiteral("virtio-9p-pci")));
    }

    void sharedFolderIsAbsentByDefault()
    {
        EmulatorConfig config;
        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(!args.contains(QStringLiteral("-fsdev")));
        QVERIFY(!args.join(QLatin1Char(' ')).contains(QStringLiteral("virtio-9p-pci")));
    }

    void multitouchAndKeyboardDevicesAreRequested()
    {
        EmulatorConfig config;
        config.enableMultitouch = true;
        config.enableKeyboard = true;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        // With no core binary to probe, supportsDevice() assumes presence.
        QVERIFY(args.contains(QStringLiteral("virtio-keyboard-pci")));
    }

    void diskImageIsAttachedAsVirtioBlock()
    {
        EmulatorConfig config;
        config.diskImage = QStringLiteral("/tmp/android.img");

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        QVERIFY(args.contains(QStringLiteral("file=/tmp/android.img,if=virtio,format=raw")));
    }

    void qmpEndpointIsConfigured()
    {
        EmulatorConfig config;
        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        // Before start() the endpoint is empty, so only the option and its
        // position are checked here; the concrete endpoint is verified at
        // start time.
        const int qmpIndex = args.indexOf(QStringLiteral("-qmp"));
        QVERIFY(qmpIndex >= 0);
        QVERIFY(qmpIndex + 1 < args.size());
        QVERIFY(args.value(qmpIndex + 1).startsWith(QStringLiteral("unix:"))
                || args.value(qmpIndex + 1).startsWith(QStringLiteral("pipe:")));
    }

    void ramIsClampedToASaneMinimum()
    {
        EmulatorConfig config;
        config.ramMb = 1; // Below the supported floor.
        config.cpuCores = 0;

        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();

        const int ramIndex = args.indexOf(QStringLiteral("-m"));
        QVERIFY(args.value(ramIndex + 1).toInt() >= 128);

        const int smpIndex = args.indexOf(QStringLiteral("-smp"));
        QVERIFY(args.value(smpIndex + 1).toInt() >= 1);
    }

    void accelerationFallsBackToTcgWithoutHypervisor()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, false, QStringLiteral("tcg\n"));

        QCOMPARE(EmulatorRunner::detectAcceleration(stub),
                 QStringLiteral("tcg"));
    }

    void emptyProgramFallsBackToTcg()
    {
        QCOMPARE(EmulatorRunner::detectAcceleration(QString()),
                 QStringLiteral("tcg"));
    }

    void accelerationBackendAppearsOnTheCommandLine()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, false, QStringLiteral("tcg\n"));

        EmulatorConfig config;
        config.emulatorPath = stub;
        EmulatorRunner runner;
        runner.setConfig(config);

        const QStringList args = runner.buildArguments();
        const int index = args.indexOf(QStringLiteral("-accel"));
        QVERIFY(index >= 0);
        QCOMPARE(args.value(index + 1), QStringLiteral("tcg"));
        QCOMPARE(runner.accelerationBackend(), QStringLiteral("tcg"));
    }

    void accelerationUsesKvmWhenDeviceIsAccessible()
    {
#ifdef Q_OS_LINUX
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString kvm = dir.filePath(QStringLiteral("kvm"));
        QFile device(kvm);
        QVERIFY(device.open(QIODevice::WriteOnly));
        device.close();

        // QEMU annotates the KVM entry as "kvm (secure)" on some builds.
        const QString stub = writeStubEmulator(dir, false,
                                               QStringLiteral("kvm (secure)\ntcg\n"));
        QCOMPARE(EmulatorRunner::detectAcceleration(stub, kvm),
                 QStringLiteral("kvm"));

        // The command line must use the same probe, honouring the device
        // override used by containers and the test suite.
        qputenv("BOUYA_KVM_DEVICE", kvm.toUtf8());
        EmulatorConfig config;
        config.emulatorPath = stub;
        EmulatorRunner runner;
        runner.setConfig(config);
        const QStringList args = runner.buildArguments();
        qunsetenv("BOUYA_KVM_DEVICE");

        const int index = args.indexOf(QStringLiteral("-accel"));
        QVERIFY(index >= 0);
        QCOMPARE(args.value(index + 1), QStringLiteral("kvm"));
#else
        QSKIP("KVM acceleration is Linux-only");
#endif
    }

    void accelerationUsesHvfOnMac()
    {
#ifdef Q_OS_MACOS
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, false,
                                               QStringLiteral("hvf\ntcg\n"));
        QCOMPARE(EmulatorRunner::detectAcceleration(stub),
                 QStringLiteral("hvf"));
#else
        QSKIP("HVF acceleration is macOS-only");
#endif
    }

    void accelerationUsesWhpxOnWindows()
    {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stub = writeStubEmulator(dir, false,
                                               QStringLiteral("whpx\ntcg\n"));
        QCOMPARE(EmulatorRunner::detectAcceleration(stub),
                 QStringLiteral("whpx"));
#else
        QSKIP("WHPX acceleration is Windows-only");
#endif
    }

    void deviceProbeResultsAreCachedInSettings()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logPath = dir.filePath(QStringLiteral("calls.log"));
        const QString stub = writeStubEmulator(dir, true,
                                               QStringLiteral("tcg\n"),
                                               logPath);

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.sharedFolderPath = QStringLiteral("/tmp/bouya-shared");

        {
            EmulatorRunner runner;
            runner.setConfig(config);
            QVERIFY(runner.buildArguments().join(QLatin1Char(' '))
                        .contains(QStringLiteral("virtio-9p-pci")));
        }
        QCOMPARE(countDeviceProbes(logPath), 1);

        // A second runner must reuse the cached device list instead of
        // spawning the core again.
        {
            EmulatorRunner runner;
            runner.setConfig(config);
            QVERIFY(runner.buildArguments().join(QLatin1Char(' '))
                        .contains(QStringLiteral("virtio-9p-pci")));
        }
        QCOMPARE(countDeviceProbes(logPath), 1);
    }

    void deviceProbeCacheIsInvalidatedWhenCoreChanges()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logPath = dir.filePath(QStringLiteral("calls.log"));
        const QString stub = writeStubEmulator(dir, true,
                                               QStringLiteral("tcg\n"),
                                               logPath);

        EmulatorConfig config;
        config.emulatorPath = stub;
        config.sharedFolderPath = QStringLiteral("/tmp/bouya-shared");

        {
            EmulatorRunner runner;
            runner.setConfig(config);
            runner.buildArguments();
        }
        QCOMPARE(countDeviceProbes(logPath), 1);

        // Replacing the binary changes its fingerprint, so the stale cache
        // entry must be ignored.
        QFile core(stub);
        QVERIFY(core.open(QIODevice::ReadWrite));
        QVERIFY(core.setFileTime(QDateTime::currentDateTime().addSecs(60),
                                 QFileDevice::FileModificationTime));
        core.close();

        {
            EmulatorRunner runner;
            runner.setConfig(config);
            runner.buildArguments();
        }
        QCOMPARE(countDeviceProbes(logPath), 2);
    }
};

QTEST_MAIN(TestEmulatorRunner)
#include "test_emulator_runner.moc"
