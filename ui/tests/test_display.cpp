/*
 * Bouya - display presentation tests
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
#include "ui/GlViewport.h"
#include "ui/ViewportWidget.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTest>

/**
 * Covers the frame presentation path: the QMP screendump request the UI polls
 * for frames, the viewport's latest-frame-wins pacing, and the GL presenter's
 * ability to be created and torn down on a host without OpenGL.
 */
class TestDisplay : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void screendumpEncodesFilenameAndFormat();
    void screendumpDefaultsToPpm();
    void commandRejectedCarriesId();

    void viewportPresentsNewestFrame();
    void viewportClearFrameRestoresPlaceholder();
    void viewportSurvivesWithoutGl();

    void glViewportConstructsAndDestroys();

private:
    void serveHandshake();
    void writeLine(const QJsonObject &obj);

    QLocalServer *m_server = nullptr;
    QLocalSocket *m_peer = nullptr;
    QString m_socketName;
    int m_counter = 0;
};

void TestDisplay::init()
{
    m_socketName = QStringLiteral("bouya-display-%1-%2")
                       .arg(QCoreApplication::applicationPid())
                       .arg(++m_counter);
    QLocalServer::removeServer(m_socketName);

    m_server = new QLocalServer(this);
    QVERIFY(m_server->listen(m_socketName));
    connect(m_server, &QLocalServer::newConnection, this, [this]() {
        m_peer = m_server->nextPendingConnection();
    });
}

void TestDisplay::cleanup()
{
    if (m_peer) {
        m_peer->disconnect(this);
        m_peer->abort();
        m_peer->deleteLater();
        m_peer = nullptr;
    }
    if (m_server) {
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
    }
    QLocalServer::removeServer(m_socketName);
}

void TestDisplay::writeLine(const QJsonObject &obj)
{
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    payload.append('\n');
    m_peer->write(payload);
    m_peer->flush();
}

void TestDisplay::serveHandshake()
{
    QJsonObject version;
    version[QStringLiteral("qemu")] = QJsonObject {
        { QStringLiteral("major"), 11 },
        { QStringLiteral("minor"), 1 },
        { QStringLiteral("micro"), 90 },
    };
    QJsonObject qmp;
    qmp[QStringLiteral("version")] = version;
    qmp[QStringLiteral("capabilities")] = QJsonArray {};
    writeLine(QJsonObject { { QStringLiteral("QMP"), qmp } });

    QTRY_VERIFY_WITH_TIMEOUT(m_peer->bytesAvailable() > 0, 5000);
    m_peer->readAll();
    writeLine(QJsonObject { { QStringLiteral("return"), QJsonObject {} } });
}

void TestDisplay::screendumpEncodesFilenameAndFormat()
{
    QmpClient client;
    client.connectToServer(m_socketName);
    QTRY_VERIFY_WITH_TIMEOUT(m_peer != nullptr, 5000);
    serveHandshake();
    QTRY_VERIFY(client.isReady());

    const int id = client.screendump(QStringLiteral("/tmp/frame.ppm"),
                                     QStringLiteral("png"));
    QVERIFY(id > 0);

    QTRY_VERIFY_WITH_TIMEOUT(m_peer->bytesAvailable() > 0, 5000);
    const QByteArray request = m_peer->readAll();
    const QJsonObject command =
        QJsonDocument::fromJson(request.trimmed()).object();

    QCOMPARE(command.value(QStringLiteral("execute")).toString(),
             QStringLiteral("screendump"));
    const QJsonObject arguments =
        command.value(QStringLiteral("arguments")).toObject();
    QCOMPARE(arguments.value(QStringLiteral("filename")).toString(),
             QStringLiteral("/tmp/frame.ppm"));
    QCOMPARE(arguments.value(QStringLiteral("format")).toString(),
             QStringLiteral("png"));
}

void TestDisplay::screendumpDefaultsToPpm()
{
    QmpClient client;
    client.connectToServer(m_socketName);
    QTRY_VERIFY_WITH_TIMEOUT(m_peer != nullptr, 5000);
    serveHandshake();
    QTRY_VERIFY(client.isReady());

    QVERIFY(client.screendump(QStringLiteral("/tmp/frame.ppm")) > 0);

    QTRY_VERIFY_WITH_TIMEOUT(m_peer->bytesAvailable() > 0, 5000);
    const QJsonObject command =
        QJsonDocument::fromJson(m_peer->readAll().trimmed()).object();
    QCOMPARE(command.value(QStringLiteral("arguments")).toObject()
                 .value(QStringLiteral("format")).toString(),
             QStringLiteral("ppm"));

    // An empty filename would make the core write somewhere unexpected.
    QCOMPARE(client.screendump(QString()), -1);
}

void TestDisplay::commandRejectedCarriesId()
{
    QmpClient client;
    QSignalSpy rejectedSpy(&client, &QmpClient::commandRejected);
    client.connectToServer(m_socketName);
    QTRY_VERIFY_WITH_TIMEOUT(m_peer != nullptr, 5000);
    serveHandshake();
    QTRY_VERIFY(client.isReady());

    const int id = client.screendump(QStringLiteral("/tmp/frame.ppm"));
    QVERIFY(id > 0);

    QTRY_VERIFY_WITH_TIMEOUT(m_peer->bytesAvailable() > 0, 5000);
    m_peer->readAll();

    QJsonObject error;
    error[QStringLiteral("class")] = QStringLiteral("GenericError");
    error[QStringLiteral("desc")] = QStringLiteral("no surface");
    writeLine(QJsonObject { { QStringLiteral("error"), error },
                            { QStringLiteral("id"), id } });

    QTRY_COMPARE(rejectedSpy.count(), 1);
    const QList<QVariant> arguments = rejectedSpy.takeFirst();
    QCOMPARE(arguments.at(0).toInt(), id);
    QCOMPARE(arguments.at(1).toString(), QStringLiteral("no surface"));
}

void TestDisplay::viewportPresentsNewestFrame()
{
    ViewportWidget viewport;
    viewport.setAcceleratedPresentationEnabled(false);
    viewport.setFrameIntervalMs(50);
    viewport.resize(320, 200);
    viewport.show();

    QCOMPARE(viewport.presentedFrameCount(), quint64(0));

    // The first frame is presented without waiting for a display slot.
    QImage first(64, 48, QImage::Format_RGB32);
    first.fill(Qt::red);
    viewport.setFrameImage(first);
    QTRY_COMPARE(viewport.presentedFrameCount(), quint64(1));

    // Frames that arrive before the next slot replace each other instead of
    // queueing, so only the newest one reaches the screen.
    for (int i = 0; i < 4; ++i) {
        QImage frame(64, 48, QImage::Format_RGB32);
        frame.fill(QColor(0, 0, 40 * i));
        viewport.setFrameImage(frame);
    }
    QCOMPARE(viewport.droppedFrameCount(), quint64(3));

    QTRY_COMPARE_WITH_TIMEOUT(viewport.presentedFrameCount(), quint64(2), 5000);
    QCOMPARE(viewport.droppedFrameCount(), quint64(3));
}

void TestDisplay::viewportClearFrameRestoresPlaceholder()
{
    ViewportWidget viewport;
    viewport.setAcceleratedPresentationEnabled(false);
    viewport.setFrameIntervalMs(10);
    viewport.resize(320, 200);
    viewport.show();

    QImage frame(64, 48, QImage::Format_RGB32);
    frame.fill(Qt::green);
    viewport.setFrameImage(frame);
    QTRY_COMPARE(viewport.presentedFrameCount(), quint64(1));

    viewport.clearFrame();
    QCOMPARE(viewport.presentedFrameCount(), quint64(1));

    // A cleared viewport must not present a stale frame on the next tick.
    QTest::qWait(30);
    QCOMPARE(viewport.presentedFrameCount(), quint64(1));
}

void TestDisplay::viewportSurvivesWithoutGl()
{
    ViewportWidget viewport;
    viewport.setAcceleratedPresentationEnabled(false);
    viewport.setFrameIntervalMs(10);
    viewport.resize(200, 320);
    viewport.show();

    QImage frame(48, 64, QImage::Format_RGB32);
    frame.fill(Qt::blue);
    viewport.setFrameImage(frame);

    QTRY_COMPARE(viewport.presentedFrameCount(), quint64(1));
    // With the GPU path disabled the painter fallback owns presentation.
    QVERIFY(!viewport.isAccelerated());
}

void TestDisplay::glViewportConstructsAndDestroys()
{
    // A host without OpenGL must not crash: isReady() simply stays false and
    // the viewport keeps using its painter path.
    {
        GlViewport presenter;
        presenter.resize(160, 120);
        presenter.setFrame(QImage(32, 24, QImage::Format_RGB32));
        presenter.show();
        QTest::qWait(50);
        presenter.clearFrame();
    }
    QVERIFY(true);
}

QTEST_MAIN(TestDisplay)
#include "test_display.moc"
