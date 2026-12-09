/*
 * Bouya - host sensor feed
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

#ifndef BOUYA_SENSORBRIDGE_H
#define BOUYA_SENSORBRIDGE_H

#include <QObject>
#include <QString>

/**
 * Feeds host sensor readings to the guest.
 *
 * The core attaches a ``bouya.sensors`` virtio-serial port backed by a pipe
 * chardev, and reads one JSON object per line from it:
 *
 *     {"sensor":"accel","x":0.0,"y":0.0,"z":9.81}
 *
 * The front-end owns the writing end.  Values are newline-terminated so a
 * partial write never leaves a half-parsed object in the guest.
 */
class SensorBridge : public QObject
{
    Q_OBJECT

public:
    explicit SensorBridge(QObject *parent = nullptr);
    ~SensorBridge() override;

    /**
     * Creates the two FIFOs a ``-chardev pipe`` needs (``<base>`` and
     * ``<base>.in``) and opens the writing end.  Returns false when the FIFOs
     * cannot be created.
     */
    bool start(const QString &pipeBase);

    void stop();

    /** True between start() and stop(): the pipe FIFOs exist. */
    bool isActive() const { return !m_pipeBase.isEmpty(); }

    /** True once the core has opened its end and writes can be delivered. */
    bool isConnected() const { return m_fd >= 0; }

    /** Sends one accelerometer sample (m/s^2). */
    bool setAccelerometer(double x, double y, double z);

    /** Sends one orientation sample (degrees). */
    bool setOrientation(double yaw, double pitch, double roll);

    /** Base path of the pipe chardev (empty when stopped). */
    QString pipeBase() const { return m_pipeBase; }

private:
    bool sendLine(const QByteArray &line);

    QString m_pipeBase;
    QString m_writePath;
    int m_fd = -1;
    bool m_warned = false;
};

#endif // BOUYA_SENSORBRIDGE_H
