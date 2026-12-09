/*
 * Bouya - audio and sensor bridge tests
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

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "audio/AudioOutput.h"
#include "input/SensorBridge.h"

#include <fcntl.h>
#include <unistd.h>

class TestMedia : public QObject
{
    Q_OBJECT

private slots:
    void createsFifo();
    void drainsFifoAndSkipsWavHeader();
    void sensorBridgeWritesJsonLines();
};

void TestMedia::createsFifo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("audio.fifo"));

    QVERIFY(AudioOutput::createFifo(path));
    QVERIFY(QFile::exists(path));

    // A second call replaces the stale FIFO instead of failing.
    QVERIFY(AudioOutput::createFifo(path));
    QVERIFY(QFile::exists(path));
}

void TestMedia::drainsFifoAndSkipsWavHeader()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("audio.fifo"));
    QVERIFY(AudioOutput::createFifo(path));

    AudioOutput audio;
    QVERIFY(audio.start(path));
    QVERIFY(audio.isActive());
    QCOMPARE(audio.fifoPath(), path);

    // Stand in for the core: the wav backend writes a RIFF header first, then
    // 16-bit stereo PCM.
    const int fd = ::open(QFile::encodeName(path).constData(), O_WRONLY);
    QVERIFY(fd >= 0);

    QByteArray header(AudioOutput::WavHeaderBytes, 'H');
    QByteArray pcm(4096, '\x10');
    QCOMPARE(::write(fd, header.constData(), header.size()), header.size());
    QCOMPARE(::write(fd, pcm.constData(), pcm.size()), pcm.size());
    ::close(fd);

    // The reader strips the header and counts only PCM.
    QTRY_COMPARE_WITH_TIMEOUT(audio.bytesPlayed() + audio.bytesDropped(),
                              qint64(pcm.size()), 5000);

    // With no host device the samples are counted as dropped, never lost
    // silently: exactly one of the two counters moved.
    QCOMPARE(audio.bytesPlayed() + audio.bytesDropped(), qint64(pcm.size()));
    if (!audio.hasDevice())
        QCOMPARE(audio.bytesDropped(), qint64(pcm.size()));

    audio.stop();
    QVERIFY(!audio.isActive());
    QVERIFY(!QFile::exists(path));
}

void TestMedia::sensorBridgeWritesJsonLines()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = dir.filePath(QStringLiteral("sensors"));

    SensorBridge sensors;
    QVERIFY(sensors.start(base));
    QVERIFY(sensors.isActive());
    QCOMPARE(sensors.pipeBase(), base);
    // Both ends of the pipe chardev must exist before the core starts.
    QVERIFY(QFile::exists(base));
    QVERIFY(QFile::exists(base + QStringLiteral(".in")));

    // Nothing is listening yet, so a sample is refused rather than blocking.
    QVERIFY(!sensors.setAccelerometer(0.0, 0.0, 9.81));
    QVERIFY(!sensors.isConnected());

    // Stand in for the core: it holds the reading end of the pipe.  A plain
    // open() on a FIFO would block until a writer appears, so the read end is
    // opened non-blocking.
    const int readFd =
        ::open(QFile::encodeName(base).constData(), O_RDONLY | O_NONBLOCK);
    QVERIFY(readFd >= 0);

    QVERIFY(sensors.setAccelerometer(0.0, 0.0, 9.81));
    QVERIFY(sensors.isConnected());

    QByteArray line;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&]() {
            char buffer[512];
            const ssize_t got = ::read(readFd, buffer, sizeof(buffer) - 1);
            if (got > 0) {
                buffer[got] = '\0';
                line = QByteArray(buffer).trimmed();
            }
            return !line.isEmpty();
        }(),
        5000);
    ::close(readFd);
    QVERIFY(!line.isEmpty());

    const QJsonDocument document = QJsonDocument::fromJson(line);
    QVERIFY(document.isObject());
    const QJsonObject object = document.object();
    QCOMPARE(object.value(QStringLiteral("sensor")).toString(),
             QStringLiteral("accel"));
    QCOMPARE(object.value(QStringLiteral("z")).toDouble(), 9.81);

    sensors.stop();
    QVERIFY(!sensors.isActive());
    QVERIFY(!QFile::exists(base));
}

QTEST_MAIN(TestMedia)
#include "test_media.moc"
