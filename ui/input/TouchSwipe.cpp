/*
 * Bouya - mouse to touch translation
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

#include "input/TouchSwipe.h"

#include <QtGlobal>

namespace {
constexpr int kMaxCoord = 0x7fff;
}

TouchSwipe::TouchSwipe(QObject *parent)
    : QObject(parent)
{
}

void TouchSwipe::setViewportSize(const QSize &size)
{
    m_size = size;
}

void TouchSwipe::setMaxRateHz(int hz)
{
    m_maxRateHz = qMax(0, hz);
}

QPoint TouchSwipe::normalise(const QPoint &pos, const QSize &size)
{
    if (size.width() <= 0 || size.height() <= 0)
        return QPoint((kMaxCoord + 1) / 2, (kMaxCoord + 1) / 2);

    // Map the pixel onto the inclusive 0..0x7fff range: a click on the last
    // pixel must reach 0x7fff, not 0x7fff * (w-1)/w.
    const qint64 x = qBound<qint64>(0, qint64(pos.x()), qint64(size.width() - 1));
    const qint64 y = qBound<qint64>(0, qint64(pos.y()), qint64(size.height() - 1));
    const int nx = size.width() == 1 ? kMaxCoord
                                     : int(x * kMaxCoord / (size.width() - 1));
    const int ny = size.height() == 1 ? kMaxCoord
                                      : int(y * kMaxCoord / (size.height() - 1));
    return QPoint(nx, ny);
}

void TouchSwipe::emitEvent(Phase phase, const QPoint &pos)
{
    const QPoint n = normalise(pos, m_size);
    Event event;
    event.phase = phase;
    event.slot = m_slot;
    event.x = n.x();
    event.y = n.y();
    m_lastPos = pos;
    emit eventEmitted(event);
}

bool TouchSwipe::begin(const QPoint &pos)
{
    if (m_active)
        return false;
    m_active = true;
    m_hasPending = false;
    m_sinceLast.start();
    emitEvent(Phase::Begin, pos);
    return true;
}

bool TouchSwipe::move(const QPoint &pos)
{
    if (!m_active)
        return false;
    if (pos == m_lastPos && !m_hasPending)
        return false;

    m_pendingPos = pos;
    m_hasPending = true;

    if (m_maxRateHz > 0 && m_sinceLast.isValid()) {
        const qint64 intervalMs = 1000 / m_maxRateHz;
        if (m_sinceLast.elapsed() < intervalMs)
            return false;
    }

    m_sinceLast.restart();
    m_hasPending = false;
    emitEvent(Phase::Update, pos);
    return true;
}

bool TouchSwipe::end(const QPoint &pos)
{
    if (!m_active)
        return false;

    // Deliver the final position even when it was coalesced away, so a fast
    // flick still ends where the user released it.
    const QPoint finalPos = pos;
    m_active = false;
    m_hasPending = false;
    if (finalPos != m_lastPos)
        emitEvent(Phase::Update, finalPos);
    emitEvent(Phase::End, finalPos);
    return true;
}

bool TouchSwipe::cancel()
{
    if (!m_active)
        return false;
    m_active = false;
    m_hasPending = false;
    emitEvent(Phase::End, m_lastPos);
    return true;
}
