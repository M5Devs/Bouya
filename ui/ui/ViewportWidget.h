/*
 * Bouya - emulator viewport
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

#ifndef BOUYA_VIEWPORTWIDGET_H
#define BOUYA_VIEWPORTWIDGET_H

#include <QImage>
#include <QPixmap>
#include <QWidget>

#include "input/TouchSwipe.h"

class QLabel;
class QTimer;
class GlViewport;
class KeymapperEngine;
class KeymapperOverlay;
class DropBorder;

/**
 * The emulator screen.
 *
 * Renders the guest frame (or a placeholder while it is stopped), accepts
 * files dropped onto it and hosts the keymapper overlay.  Frames are presented
 * through a GPU-backed GlViewport when OpenGL is available and through a
 * QPainter blit otherwise.
 *
 * Frames arrive faster than the display can show them, so presentation is
 * paced: the newest frame is kept and older ones are dropped instead of being
 * queued, which keeps latency low and playback smooth.
 */
class ViewportWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ViewportWidget(QWidget *parent = nullptr);
    ~ViewportWidget() override;

    /** Text shown while no guest frame is available. */
    void setPlaceholderText(const QString &text);

    /** Display a captured guest frame. */
    void setFrame(const QPixmap &frame);
    /** Display a captured guest frame without the QPixmap round trip. */
    void setFrameImage(const QImage &frame);
    /** Drop the current frame and show the placeholder again. */
    void clearFrame();

    /** True when frames are presented through OpenGL rather than QPainter. */
    bool isAccelerated() const;
    /**
     * Disable the GPU path so the QPainter fallback is used.  Used by tests and
     * by hosts where the platform plugin cannot create a GL context.
     */
    void setAcceleratedPresentationEnabled(bool enabled);

    /** Frames actually presented, and frames superseded before presentation. */
    quint64 presentedFrameCount() const { return m_presentedFrames; }
    quint64 droppedFrameCount() const { return m_droppedFrames; }

    /** Minimum interval between presentations, derived from the display. */
    int frameIntervalMs() const { return m_frameIntervalMs; }
    void setFrameIntervalMs(int intervalMs);

    /** The keymapper overlay drawn on top of the screen. */
    KeymapperOverlay *overlay() const { return m_overlay; }

    /**
     * Route mouse input from the screen to the keymapper engine.  Without an
     * engine the widget ignores mouse events, so a plain viewport stays inert.
     */
    void setKeymapperEngine(KeymapperEngine *engine);
    KeymapperEngine *keymapperEngine() const { return m_engine; }

    /**
     * Turn the left mouse button into a finger: press, drag and release become
     * a multi-touch contact, which is what touch-only Android games expect.
     * Disabled by default so the keymapper keeps the mouse.
     */
    void setTouchSwipeEnabled(bool enabled);
    bool isTouchSwipeEnabled() const { return m_touchSwipeEnabled; }

    /** The swipe translator, exposed so its rate limit can be tuned. */
    TouchSwipe *touchSwipe() const { return m_touchSwipe; }

signals:
    /**
     * Emitted with the local paths of the files dropped on the viewport.
     * Non-file drops (text, URLs) are ignored.
     */
    void filesDropped(const QStringList &paths);
    /** Emitted when a drag carrying files enters or leaves the viewport. */
    void dragActiveChanged(bool active);
    /** Emitted when the presentation path switches between GL and QPainter. */
    void presentationReady(bool accelerated);

    /** A multi-touch contact event from the mouse-as-finger mode. */
    void touchSwipeEvent(const TouchSwipe::Event &event);

    /** Raw mouse press/release with *button* ("left"/"right"/"middle"). */
    void mousePressed(const QString &button);
    void mouseReleased(const QString &button);
    /** Relative mouse movement, forwarded while crosshair mode is active. */
    void mouseMoved(int dx, int dy);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;

private:
    /** Local file paths carried by *mime*, ignoring anything else. */
    static QStringList localFilesFrom(const class QMimeData *mime);
    /** Qt button to the keymapper's button name, or an empty string. */
    static QString buttonName(Qt::MouseButton button);

    void ensurePresenter();
    void schedulePresent();
    void presentPendingFrame();
    void syncChildGeometry();
    void syncOverlayGeometry();
    void setDragBorderVisible(bool visible);

    QLabel *m_placeholder = nullptr;
    KeymapperOverlay *m_overlay = nullptr;
    DropBorder *m_dropBorder = nullptr;
    GlViewport *m_gl = nullptr;
    QTimer *m_presentTimer = nullptr;
    KeymapperEngine *m_engine = nullptr;
    TouchSwipe *m_touchSwipe = nullptr;
    bool m_touchSwipeEnabled = false;

    QPixmap m_frame;      ///< QPainter fallback frame.
    QImage m_pendingFrame; ///< Newest frame waiting for the next present slot.
    QImage m_lastFrame;    ///< Last presented frame, re-uploaded after a GL reset.

    int m_frameIntervalMs = 16;
    quint64 m_presentedFrames = 0;
    quint64 m_droppedFrames = 0;
    bool m_glEnabled = true;
    bool m_dragActive = false;
    bool m_mouseDown = false;
    QPoint m_lastMousePos;
};

#endif // BOUYA_VIEWPORTWIDGET_H
