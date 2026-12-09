/*
 * Bouya - end-to-end core bridge integration test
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

#include "core_bridge/QmpClient.h"
#include "display/FrameBuffer.h"
#include "process/EmulatorRunner.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QImage>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

/**
 * Drives the real EmulatorRunner and QmpClient against an actual bouya-core
 * binary.  The test is skipped when the binary is not present, so a UI-only
 * checkout still passes.
 */
class TestCoreIntegration : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void handshakeAndStatusRoundTrip();
    void controlCommandsAreAccepted();
    void coreAdvertisesVirtio9p();
    void sharedFolderDeviceIsInstantiated();
    void frameTransportStreamsFrames();
    void screendumpProducesReadableFrame();
    void virglDeviceRequiresGlDisplayBackend();

private:
    /** Run the core once with *args* and return its combined output. */
    QByteArray probeCore(const QStringList &args, int *exitCode = nullptr);

    /**
     * Wait for the QMP socket and fail with the core's own log when it never
     * appears.  Without the log a CI failure only says "no socket", which is
     * impossible to diagnose from the runner.
     */
    void requireQmpEndpoint(const QString &endpoint, const QStringList &coreLog);

    QString m_corePath;
};

void TestCoreIntegration::initTestCase()
{
    // Keep the device-probe cache out of the user's real settings file.
    QCoreApplication::setOrganizationName(QStringLiteral("BouyaTest"));
    QCoreApplication::setApplicationName(QStringLiteral("BouyaTest"));

    // CI passes an explicit path to a staged core.  An in-tree build has no
    // such variable, so fall back to the location the core is built in.
    m_corePath = qEnvironmentVariable("BOUYA_CORE");
    if (m_corePath.isEmpty()) {
#ifdef BOUYA_DEFAULT_CORE
        const QString candidate = QStringLiteral(BOUYA_DEFAULT_CORE);
        if (QFileInfo::exists(candidate))
            m_corePath = QFileInfo(candidate).canonicalFilePath();
#endif
    }

    // No core was requested anywhere: a UI-only checkout, so skipping is
    // correct.  If a path was given but does not work, fail rather than skip,
    // otherwise a broken build passes CI while testing nothing.
    if (m_corePath.isEmpty())
        QSKIP("bouya-core not found; set BOUYA_CORE to run this test");
    QVERIFY2(QFileInfo(m_corePath).isExecutable(),
             qPrintable(QStringLiteral("bouya-core is not executable: %1")
                            .arg(m_corePath)));
}

void TestCoreIntegration::requireQmpEndpoint(const QString &endpoint,
                                             const QStringList &coreLog)
{
    const bool appeared =
        QTest::qWaitFor([&endpoint] { return QFileInfo::exists(endpoint); },
                        10000);
    QVERIFY2(appeared,
             qPrintable(QStringLiteral("QMP socket %1 never appeared. "
                                       "The core said:\n%2")
                            .arg(endpoint, coreLog.join(QLatin1Char('\n')))));
}

QByteArray TestCoreIntegration::probeCore(const QStringList &args, int *exitCode)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(m_corePath, args);
    if (!process.waitForStarted(10000))
        return QByteArray();
    // The probes below exit on their own; the timeout only guards a hang.
    process.waitForFinished(15000);
    if (exitCode)
        *exitCode = process.exitCode();
    return process.readAll();
}

void TestCoreIntegration::handshakeAndStatusRoundTrip()
{
    EmulatorConfig config;
    config.headless = true;
    config.enableSound = false;      // keep the guest device set minimal
    config.enableNetwork = false;
    config.enableGpu = false;
    config.enableTablet = false;
    config.emulatorPath = m_corePath;

    EmulatorRunner runner;
    runner.setConfig(config);

    // Stop the guest even when an assertion below returns early; otherwise the
    // next test inherits a running core and the suite ends by timing out.
    struct StopGuard
    {
        EmulatorRunner &runner;
        ~StopGuard() { runner.stop(3000); }
    } stopGuard { runner };

    QStringList coreLog;
    connect(&runner, &EmulatorRunner::logLine, this,
            [&coreLog](const QString &line) { coreLog << line; });

    QSignalSpy stateSpy(&runner, &EmulatorRunner::stateChanged);
    QVERIFY(runner.start());
    QTRY_VERIFY_WITH_TIMEOUT(stateSpy.count() >= 1, 10000);

    const QString endpoint = runner.qmpEndpoint();
    QVERIFY(!endpoint.isEmpty());

    QmpClient client;
    QSignalSpy connectedSpy(&client, &QmpClient::connected);
    QSignalSpy errorSpy(&client, &QmpClient::errorOccurred);

    // The socket appears a moment after the process starts.
    requireQmpEndpoint(endpoint, coreLog);
    client.connectToServer(endpoint);

    QTRY_VERIFY_WITH_TIMEOUT(client.isReady(), 10000);
    QCOMPARE(connectedSpy.count(), 1);

    QSignalSpy replySpy(&client, &QmpClient::replyReceived);
    QVERIFY(client.sendCommand(QStringLiteral("query-status")) > 0);
    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() >= 1, 10000);

    const QJsonObject status = replySpy.takeFirst().at(1).toJsonObject();
    QVERIFY(status.contains(QStringLiteral("status")));

    client.disconnectFromServer();
    runner.stop(5000);
    QTRY_VERIFY_WITH_TIMEOUT(!runner.isRunning(), 10000);
}

void TestCoreIntegration::controlCommandsAreAccepted()
{
    EmulatorConfig config;
    config.headless = true;
    config.enableSound = false;
    config.enableNetwork = false;
    config.enableGpu = false;
    config.enableTablet = false;
    config.emulatorPath = m_corePath;

    EmulatorRunner runner;
    runner.setConfig(config);
    struct StopGuard
    {
        EmulatorRunner &runner;
        ~StopGuard() { runner.stop(3000); }
    } stopGuard { runner };

    QStringList coreLog;
    connect(&runner, &EmulatorRunner::logLine, this,
            [&coreLog](const QString &line) { coreLog << line; });

    QVERIFY(runner.start());

    QmpClient client;
    QSignalSpy errorSpy(&client, &QmpClient::errorOccurred);
    const QString endpoint = runner.qmpEndpoint();
    requireQmpEndpoint(endpoint, coreLog);
    client.connectToServer(endpoint);
    QTRY_VERIFY_WITH_TIMEOUT(client.isReady(), 10000);

    // Every command the sidebar can issue must be accepted by the core.
    // replyReceived carries the value of the "return" member, so an accepted
    // command yields an (often empty) object and a rejection is reported
    // through errorOccurred instead.
    QSignalSpy replySpy(&client, &QmpClient::replyReceived);

    QVERIFY(client.stop() > 0);
    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() >= 1, 10000);
    replySpy.takeFirst();

    QVERIFY(client.cont() > 0);
    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() >= 1, 10000);
    replySpy.takeFirst();

    // A malformed KeyValue union would be rejected with an error reply.
    QVERIFY(client.sendKey(QStringLiteral("volumeup"), true) > 0);
    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() >= 1, 10000);
    replySpy.takeFirst();

    QVERIFY2(errorSpy.isEmpty(),
             qPrintable(errorSpy.isEmpty()
                            ? QString()
                            : errorSpy.first().at(0).toString()));

    client.disconnectFromServer();
    runner.stop(5000);
}

/**
 * The whole shared-folder feature depends on the core advertising
 * virtio-9p-pci, so assert it against the real binary rather than a stub.
 */
void TestCoreIntegration::coreAdvertisesVirtio9p()
{
    EmulatorConfig config;
    config.emulatorPath = m_corePath;

    EmulatorRunner runner;
    runner.setConfig(config);
    QVERIFY2(runner.supportsDevice(QStringLiteral("virtio-9p-pci")),
             "bouya-core was built without VirtFS: rebuild core/ with "
             "--enable-virtfs");
}

/**
 * Starts the core exactly as the UI does for a shared folder and confirms
 * through QMP that the 9p device really reached the machine, not merely that
 * the command line was well formed.
 */
void TestCoreIntegration::sharedFolderDeviceIsInstantiated()
{
    QTemporaryDir shareDir;
    QVERIFY(shareDir.isValid());
    const QString hostFile = shareDir.filePath(QStringLiteral("marker.txt"));
    {
        QFile marker(hostFile);
        QVERIFY(marker.open(QIODevice::WriteOnly));
        marker.write("bouya-9p-marker");
    }

    EmulatorConfig config;
    config.headless = true;
    config.enableSound = false;
    config.enableNetwork = false;
    config.enableGpu = false;
    config.enableTablet = false;
    config.emulatorPath = m_corePath;
    config.sharedFolderPath = shareDir.path();
    config.sharedFolderTag = QStringLiteral("bouya_share");

    EmulatorRunner runner;
    runner.setConfig(config);
    struct StopGuard
    {
        EmulatorRunner &runner;
        ~StopGuard() { runner.stop(3000); }
    } stopGuard { runner };

    QStringList coreLog;
    connect(&runner, &EmulatorRunner::logLine, this,
            [&coreLog](const QString &line) { coreLog << line; });

    QVERIFY(runner.start());

    QmpClient client;
    const QString endpoint = runner.qmpEndpoint();
    requireQmpEndpoint(endpoint, coreLog);
    client.connectToServer(endpoint);
    QTRY_VERIFY_WITH_TIMEOUT(client.isReady(), 10000);

    // "info qtree" is served over HMP; its output names every instantiated
    // device, so it proves the 9p controller and its backend are live.
    QSignalSpy replySpy(&client, &QmpClient::replyReceived);
    QJsonObject args;
    args.insert(QStringLiteral("command-line"), QStringLiteral("info qtree"));
    QVERIFY(client.sendCommand(QStringLiteral("human-monitor-command"), args) > 0);
    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() >= 1, 10000);

    const QString tree = replySpy.takeFirst().at(1).toJsonValue().toString();
    QVERIFY2(tree.contains(QStringLiteral("virtio-9p-pci")),
             qPrintable(QStringLiteral("qtree had no 9p device:\n") + tree));
    QVERIFY2(tree.contains(QStringLiteral("fsdev = \"bouya_fs\"")),
             qPrintable(QStringLiteral("qtree had no 9p fsdev:\n") + tree));

    client.disconnectFromServer();
    runner.stop(5000);
    QTRY_VERIFY_WITH_TIMEOUT(!runner.isRunning(), 10000);
}

QTEST_MAIN(TestCoreIntegration)
#include "test_core_integration.moc"


void TestCoreIntegration::frameTransportStreamsFrames()
{
    // The primary display path: the core publishes the guest scanout into a
    // shared file that the front-end maps, with no QMP round trip per frame.
    EmulatorConfig config;
    config.headless = true;
    config.enableSound = false;
    config.enableNetwork = false;
    config.enableTablet = false;
    config.enableGpu = true;
    config.enableGl = false;   // software scanout; virgl needs a render node
    config.emulatorPath = m_corePath;

    EmulatorRunner runner;
    runner.setConfig(config);
    if (!runner.supportsFrameTransport())
        QSKIP("this core was built without the -bouya-fb frame transport");

    const QString path = runner.frameBufferPath();
    QVERIFY(!path.isEmpty());

    QVERIFY(runner.start());
    QTRY_VERIFY_WITH_TIMEOUT(runner.isRunning(), 10000);

    FrameBuffer buffer;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            QString error;
            return buffer.attach(path, &error);
        }(),
        15000);

    // poll() is stateful (it only reports a frame once), so latch the result
    // instead of letting the QTRY macro re-evaluate the call.
    QImage frame;
    bool gotFrame = false;
    QTRY_VERIFY_WITH_TIMEOUT((gotFrame = gotFrame || buffer.poll(&frame)), 20000);
    QVERIFY2(!frame.isNull(), "the transport produced an empty frame");
    QVERIFY(frame.width() > 0);
    QVERIFY(frame.height() > 0);
    QCOMPARE(frame.width() * 4, frame.bytesPerLine());

    // Frames keep coming: the guest console repaints while it boots.
    const quint64 first = buffer.frameCount();
    QTRY_VERIFY_WITH_TIMEOUT(buffer.frameCount() > first, 15000);

    buffer.detach();
    runner.stop(5000);
    QTRY_VERIFY_WITH_TIMEOUT(!runner.isRunning(), 10000);
}

void TestCoreIntegration::screendumpProducesReadableFrame()
{
    // Mirrors the UI's capture path exactly: poll QMP for a PPM screendump and
    // load it back as a QImage.  A failure here means the window would stay
    // blank even though the guest is running.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString framePath = dir.filePath(QStringLiteral("frame.ppm"));

    EmulatorConfig config;
    config.headless = true;
    config.enableSound = false;
    config.enableNetwork = false;
    config.enableTablet = false;
    config.enableGpu = true;
    // Force the software scanout: a virgl scanout is a texture that the core
    // cannot read back, which is why the UI falls back in that mode.
    config.enableGl = false;
    config.emulatorPath = m_corePath;

    EmulatorRunner runner;
    runner.setConfig(config);
    QVERIFY(runner.start());
    QTRY_VERIFY_WITH_TIMEOUT(runner.isRunning(), 10000);

    QmpClient client;
    const QString endpoint = runner.qmpEndpoint();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(endpoint), 10000);
    client.connectToServer(endpoint);
    QTRY_VERIFY_WITH_TIMEOUT(client.isReady(), 15000);

    QSignalSpy replySpy(&client, &QmpClient::replyReceived);
    QSignalSpy rejectedSpy(&client, &QmpClient::commandRejected);
    QVERIFY(client.screendump(framePath) > 0);

    QTRY_VERIFY_WITH_TIMEOUT(replySpy.count() + rejectedSpy.count() >= 1,
                             15000);
    QCOMPARE(rejectedSpy.count(), 0);
    QVERIFY2(QFileInfo::exists(framePath),
             "the core reported a screendump but wrote no file");

    const QImage frame(framePath);
    QVERIFY2(!frame.isNull(), "the screendump is not a readable image");
    QVERIFY(frame.width() > 0);
    QVERIFY(frame.height() > 0);

    client.disconnectFromServer();
    runner.stop(5000);
    QTRY_VERIFY_WITH_TIMEOUT(!runner.isRunning(), 10000);
}

void TestCoreIntegration::virglDeviceRequiresGlDisplayBackend()
{
    const QByteArray devices =
        probeCore({ QStringLiteral("-device"), QStringLiteral("help") });
    if (!devices.contains("virtio-gpu-gl-pci"))
        QSKIP("this core was built without virglrenderer");

    // With virgl compiled in, the device exists but must refuse to realize
    // without a GL-capable display backend.  That error is what the UI keys
    // its automatic software fallback on.
    int exitCode = 0;
    const QByteArray output = probeCore(
        { QStringLiteral("-M"), QStringLiteral("q35"),
          QStringLiteral("-accel"), QStringLiteral("tcg"),
          QStringLiteral("-m"), QStringLiteral("128"),
          QStringLiteral("-display"), QStringLiteral("none"),
          QStringLiteral("-device"), QStringLiteral("virtio-gpu-gl-pci"),
          QStringLiteral("-serial"), QStringLiteral("none") },
        &exitCode);

    QVERIFY2(exitCode != 0, "the GL device started without a GL backend");
    QVERIFY2(output.contains("OpenGL"),
             qPrintable(QStringLiteral("unexpected output: %1")
                            .arg(QString::fromLocal8Bit(output))));
}
