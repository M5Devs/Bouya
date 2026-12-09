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

#ifndef BOUYA_AUDIOOUTPUT_H
#define BOUYA_AUDIOOUTPUT_H

#include <QObject>
#include <QString>

#include <atomic>

class QAudioSink;
class QIODevice;
class QThread;

/**
 * Plays the guest's PCM through the host audio device.
 *
 * The core is launched with ``-audiodev wav,path=<fifo>``: its wav backend
 * writes a RIFF header followed by 16-bit stereo PCM at 44.1 kHz into a FIFO
 * the front-end created.  A reader thread drains that FIFO into a small ring
 * buffer, and a QAudioSink in pull mode consumes it at the device rate.
 *
 * When the host has no usable output device the FIFO is still drained, so the
 * guest never blocks on a full pipe; the samples are counted as dropped.
 */
class AudioOutput : public QObject
{
    Q_OBJECT

public:
    explicit AudioOutput(QObject *parent = nullptr);
    ~AudioOutput() override;

    /**
     * Creates the FIFO at *fifoPath* (when it does not exist) and starts
     * playing.  Returns false when the FIFO cannot be created or opened.
     */
    bool start(const QString &fifoPath);

    /** Stops playback and closes the FIFO. */
    void stop();

    bool isActive() const { return m_active; }

    /** True when a host output device was opened and samples are audible. */
    bool hasDevice() const { return m_device != nullptr; }

    /** PCM bytes handed to the host device since start(). */
    qint64 bytesPlayed() const { return m_bytesPlayed.load(); }

    /** PCM bytes discarded because no device was available. */
    qint64 bytesDropped() const { return m_bytesDropped.load(); }

    /** FIFO path in use (empty when stopped). */
    QString fifoPath() const { return m_fifoPath; }

    /** Bytes of the RIFF header the wav backend writes before the PCM. */
    static constexpr int WavHeaderBytes = 44;

    /**
     * Creates a FIFO for the core's wav backend, removing a stale one first.
     * Exposed for tests and for EmulatorRunner.
     */
    static bool createFifo(const QString &path);

private:
    friend class AudioReader;
    void appendSamples(const char *data, qint64 size);

    QString m_fifoPath;
    QThread *m_reader = nullptr;
    QAudioSink *m_device = nullptr;
    QIODevice *m_sink = nullptr;
    std::atomic<qint64> m_bytesPlayed{0};
    std::atomic<qint64> m_bytesDropped{0};
    bool m_active = false;
};

#endif // BOUYA_AUDIOOUTPUT_H
