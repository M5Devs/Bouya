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

#include "SensorBridge.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

SensorBridge::SensorBridge(QObject *parent)
    : QObject(parent)
{
}

SensorBridge::~SensorBridge()
{
    stop();
}

namespace {

bool makeFifo(const QString &path)
{
    const QByteArray local = QFile::encodeName(path);
    ::unlink(local.constData());
    return ::mkfifo(local.constData(), 0600) == 0;
}

} // namespace

bool SensorBridge::start(const QString &pipeBase)
{
    stop();
    if (pipeBase.isEmpty()) {
        return false;
    }

    // qemu's pipe chardev opens both ends itself, so both FIFOs must exist
    // before the core starts.
    const QString readPath = pipeBase;
    const QString writePath = pipeBase + QStringLiteral(".in");
    if (!makeFifo(readPath) || !makeFifo(writePath)) {
        return false;
    }

    m_pipeBase = pipeBase;
    // qemu's pipe chardev reads <path> and writes <path>.in, so host-to-guest
    // samples go into <path>.
    m_writePath = readPath;
    return true;
}

void SensorBridge::stop()
{
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    if (!m_pipeBase.isEmpty()) {
        m_writePath.clear();
        ::unlink(QFile::encodeName(m_pipeBase).constData());
        ::unlink(QFile::encodeName(m_pipeBase + QStringLiteral(".in"))
                     .constData());
        m_pipeBase.clear();
    }
}

bool SensorBridge::sendLine(const QByteArray &line)
{
    if (m_fd < 0) {
        // Opening the write end only succeeds once the core holds the read
        // end, so it is retried per write instead of blocking start().
        m_fd = ::open(QFile::encodeName(m_writePath).constData(),
                      O_WRONLY | O_NONBLOCK);
        if (m_fd < 0) {
            if (!m_warned) {
                m_warned = true;
                qWarning("SensorBridge: %s is not readable yet: %s",
                         qPrintable(m_writePath), strerror(errno));
            }
            return false;
        }
    }
    QByteArray payload = line;
    if (!payload.endsWith('\n')) {
        payload.append('\n');
    }
    // A full FIFO reports EAGAIN; the guest is behind, and the next sample
    // supersedes this one, so the failure is reported but not retried.
    const ssize_t written = ::write(m_fd, payload.constData(),
                                    static_cast<size_t>(payload.size()));
    if (written < 0 && (errno == EPIPE || errno == EBADF)) {
        // The core closed its end: drop the fd so the next send reopens it.
        ::close(m_fd);
        m_fd = -1;
    }
    return written == payload.size();
}

bool SensorBridge::setAccelerometer(double x, double y, double z)
{
    QJsonObject object;
    object.insert(QStringLiteral("sensor"), QStringLiteral("accel"));
    object.insert(QStringLiteral("x"), x);
    object.insert(QStringLiteral("y"), y);
    object.insert(QStringLiteral("z"), z);
    return sendLine(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

void SensorBridge::setTilt(double rollDeg, double pitchDeg)
{
    // Keep the target in a range a phone would plausibly report; beyond 90
    // degrees the "gravity" vector flips sign and games read it as a shake.
    m_tiltTargetRoll = qBound(-90.0, rollDeg, 90.0);
    m_tiltTargetPitch = qBound(-90.0, pitchDeg, 90.0);
}

void SensorBridge::setTiltSmoothing(double alpha)
{
    m_tiltAlpha = qBound(0.01, alpha, 1.0);
}

bool SensorBridge::tick(double dtSeconds)
{
    // The coefficient is expressed per 1/60 s step so the filter behaves the
    // same at any tick rate.
    const double dt = qBound(0.0, dtSeconds, 1.0);
    const double step = std::pow(1.0 - m_tiltAlpha, dt * 60.0);
    const double alpha = 1.0 - step;

    m_tiltRoll += (m_tiltTargetRoll - m_tiltRoll) * alpha;
    m_tiltPitch += (m_tiltTargetPitch - m_tiltPitch) * alpha;

    const double rollRad = m_tiltRoll * M_PI / 180.0;
    const double pitchRad = m_tiltPitch * M_PI / 180.0;
    const double g = 9.81;
    const bool accelOk = setAccelerometer(g * std::sin(rollRad),
                                          g * std::sin(pitchRad),
                                          g * std::cos(rollRad) * std::cos(pitchRad));
    const bool orientationOk = setOrientation(0.0, m_tiltPitch, m_tiltRoll);
    return accelOk || orientationOk;
}

bool SensorBridge::setOrientation(double yaw, double pitch, double roll)
{
    QJsonObject object;
    object.insert(QStringLiteral("sensor"), QStringLiteral("orientation"));
    object.insert(QStringLiteral("yaw"), yaw);
    object.insert(QStringLiteral("pitch"), pitch);
    object.insert(QStringLiteral("roll"), roll);
    return sendLine(QJsonDocument(object).toJson(QJsonDocument::Compact));
}
