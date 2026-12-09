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

#ifndef BOUYA_TOUCHSWIPE_H
#define BOUYA_TOUCHSWIPE_H

#include <QElapsedTimer>
#include <QObject>
#include <QPoint>
#include <QSize>

/**
 * Turns mouse press/drag/release on the viewport into a multi-touch swipe.
 *
 * Android games are written for a finger, not a cursor: a drag has to be a
 * contact that moves, not a pointer that teleports.  This class keeps one
 * contact slot alive between press and release and reports it in QEMU's
 * absolute range (0..0x7fff), so the same code works at any window size.
 *
 * Moves are rate limited: a 1000 Hz gaming mouse would otherwise flood the
 * QMP socket with thousands of events per second while the guest screen only
 * refreshes 60 times.  The last position is always delivered on release, so a
 * fast flick never loses its end point.
 *
 * The class emits events instead of calling QmpClient directly, which keeps
 * the translation unit testable without a guest.
 */
class TouchSwipe : public QObject
{
    Q_OBJECT

public:
    enum class Phase { Begin, Update, End };

    struct Event
    {
        Phase phase = Phase::Begin;
        int slot = 0;
        int x = 0;  ///< 0..0x7fff
        int y = 0;  ///< 0..0x7fff
    };

    explicit TouchSwipe(QObject *parent = nullptr);

    /** Viewport size used to normalise coordinates. */
    void setViewportSize(const QSize &size);
    QSize viewportSize() const { return m_size; }

    /**
     * Maximum move events per second (0 disables the limit).  The default
     * matches a 60 Hz guest screen with headroom for fast gestures.
     */
    void setMaxRateHz(int hz);
    int maxRateHz() const { return m_maxRateHz; }

    bool isActive() const { return m_active; }
    int slot() const { return m_slot; }

    /** Begin a contact at *pos* (widget coordinates). */
    bool begin(const QPoint &pos);
    /** Move the active contact; may be coalesced away. */
    bool move(const QPoint &pos);
    /** Lift the contact, always delivering the final position. */
    bool end(const QPoint &pos);
    /** Lift the contact without moving it. */
    bool cancel();

    /** Normalise *pos* into the absolute input range, clamping to the edges. */
    static QPoint normalise(const QPoint &pos, const QSize &size);

signals:
    void eventEmitted(const TouchSwipe::Event &event);

private:
    void emitEvent(Phase phase, const QPoint &pos);

    QSize m_size;
    int m_maxRateHz = 120;
    int m_slot = 0;
    bool m_active = false;
    QPoint m_lastPos;
    QPoint m_pendingPos;
    bool m_hasPending = false;
    QElapsedTimer m_sinceLast;
};

#endif // BOUYA_TOUCHSWIPE_H
