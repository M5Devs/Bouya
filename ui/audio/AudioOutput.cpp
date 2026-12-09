/*
 * Bouya - guest audio playback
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

#include "AudioOutput.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QFile>
#include <QMediaDevices>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

/** Sample format the core's wav backend always writes. */
QAudioFormat guestFormat()
{
    QAudioFormat format;
    format.setSampleRate(44100);
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Int16);
    return format;
}

/** Bounded FIFO between the pipe reader and the audio device. */
class RingBuffer : public QIODevice
{
public:
    explicit RingBuffer(QObject *parent = nullptr)
        : QIODevice(parent)
    {
        m_data.resize(256 * 1024);
    }

    void push(const char *data, qint64 size)
    {
        QMutexLocker lock(&m_mutex);
        while (size > 0) {
            qint64 space = m_data.size() - m_used;
            if (space <= 0) {
                // The device is not keeping up: drop the oldest audio rather
                // than stalling the guest.
                m_read = (m_read + 1) % m_data.size();
                m_used--;
                space = 1;
            }
            qint64 chunk = qMin(size, space);
            qint64 tail = (m_read + m_used) % m_data.size();
            qint64 first = qMin(chunk, m_data.size() - tail);
            std::memcpy(m_data.data() + tail, data, static_cast<size_t>(first));
            if (chunk > first) {
                std::memcpy(m_data.data(), data + first,
                            static_cast<size_t>(chunk - first));
            }
            m_used += chunk;
            data += chunk;
            size -= chunk;
        }
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override
    {
        QMutexLocker lock(&m_mutex);
        return m_used + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        QMutexLocker lock(&m_mutex);
        qint64 chunk = qMin(maxSize, m_used);
        qint64 first = qMin(chunk, m_data.size() - m_read);
        std::memcpy(data, m_data.data() + m_read, static_cast<size_t>(first));
        if (chunk > first) {
            std::memcpy(data + first, m_data.data(),
                        static_cast<size_t>(chunk - first));
        }
        m_read = (m_read + chunk) % m_data.size();
        m_used -= chunk;
        return chunk;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    mutable QMutex m_mutex;
    QByteArray m_data;
    qint64 m_read = 0;
    qint64 m_used = 0;
};

} // namespace

/**
 * Drains the FIFO the core writes into.  Runs on its own thread because the
 * open() and poll() calls block; the audio device pulls from the ring buffer.
 */
class AudioReader : public QThread
{
public:
    AudioReader(AudioOutput *owner, const QString &path)
        : QThread(owner), m_owner(owner), m_path(path)
    {
    }

    void stopReading()
    {
        m_stop.store(true);
    }

protected:
    void run() override
    {
        const QByteArray path = m_path.toLocal8Bit();
        // O_NONBLOCK so the open() returns before the core has opened its end.
        int fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            return;
        }

        QByteArray header(AudioOutput::WavHeaderBytes, '\0');
        int headerLeft = AudioOutput::WavHeaderBytes;
        char buffer[8192];

        while (!m_stop.load()) {
            struct pollfd pfd = { fd, POLLIN, 0 };
            int ready = ::poll(&pfd, 1, 100);
            if (ready <= 0) {
                continue;
            }
            ssize_t got = ::read(fd, buffer, sizeof(buffer));
            if (got < 0) {
                if (errno == EAGAIN || errno == EINTR) {
                    continue;
                }
                break;
            }
            if (got == 0) {
                // No writer attached yet (the guest has not opened a stream).
                QThread::msleep(5);
                continue;
            }

            const char *data = buffer;
            ssize_t size = got;
            while (headerLeft > 0 && size > 0) {
                data++;
                size--;
                headerLeft--;
            }
            if (size > 0) {
                m_owner->appendSamples(data, size);
            }
        }
        ::close(fd);
    }

private:
    AudioOutput *m_owner;
    QString m_path;
    std::atomic<bool> m_stop{false};
};

AudioOutput::AudioOutput(QObject *parent)
    : QObject(parent)
{
}

AudioOutput::~AudioOutput()
{
    stop();
}

bool AudioOutput::createFifo(const QString &path)
{
    ::unlink(QFile::encodeName(path).constData());
    return ::mkfifo(QFile::encodeName(path).constData(), 0600) == 0;
}

bool AudioOutput::start(const QString &fifoPath)
{
    stop();
    if (fifoPath.isEmpty()) {
        return false;
    }
    if (!QFile::exists(fifoPath) && !createFifo(fifoPath)) {
        return false;
    }

    m_fifoPath = fifoPath;

    const QAudioFormat format = guestFormat();
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (!device.isNull() && device.isFormatSupported(format)) {
        auto *ring = new RingBuffer(this);
        ring->open(QIODevice::ReadOnly);
        m_sink = ring;
        m_device = new QAudioSink(device, format, this);
        m_device->start(ring);
    }

    m_reader = new AudioReader(this, fifoPath);
    m_reader->start();
    m_active = true;
    return true;
}

void AudioOutput::stop()
{
    if (m_reader) {
        static_cast<AudioReader *>(m_reader)->stopReading();
        m_reader->wait(1000);
        delete m_reader;
        m_reader = nullptr;
    }
    if (m_device) {
        m_device->stop();
        delete m_device;
        m_device = nullptr;
    }
    m_sink = nullptr;
    if (!m_fifoPath.isEmpty()) {
        ::unlink(QFile::encodeName(m_fifoPath).constData());
        m_fifoPath.clear();
    }
    m_active = false;
}

void AudioOutput::appendSamples(const char *data, qint64 size)
{
    if (m_sink) {
        static_cast<RingBuffer *>(m_sink)->push(data, size);
        m_bytesPlayed += size;
    } else {
        m_bytesDropped += size;
    }
}
