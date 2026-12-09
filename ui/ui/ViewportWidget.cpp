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

#include "ui/ViewportWidget.h"

#include "ui/GlViewport.h"
#include "keymapper/KeymapperOverlay.h"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

/**
 * Dashed accent border drawn while a file drag hovers the viewport.
 *
 * It is a sibling widget rather than a QPainter overlay on the viewport
 * because the GL presenter paints over its parent; a sibling raised above it
 * stays visible on both presentation paths.
 */
class DropBorder : public QWidget
{
public:
    explicit DropBorder(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen(QColor(0x3f, 0xb9, 0x6a), 2, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(rect().adjusted(3, 3, -4, -4));
    }
};

ViewportWidget::ViewportWidget(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("screenFrame"));
    setAcceptDrops(true);
    setMinimumSize(270, 480);
    setAttribute(Qt::WA_OpaquePaintEvent, true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_placeholder = new QLabel(this);
    m_placeholder->setObjectName(QStringLiteral("screenLabel"));
    m_placeholder->setAlignment(Qt::AlignCenter);
    m_placeholder->setText(tr("No signal\n\nPress “Power On” to start the emulator."));
    m_placeholder->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    layout->addWidget(m_placeholder);

    m_dropBorder = new DropBorder(this);
    m_dropBorder->hide();

    m_overlay = new KeymapperOverlay(this);
    m_overlay->setMappingMode(false);
    m_overlay->raise();

    m_touchSwipe = new TouchSwipe(this);
    m_touchSwipe->setViewportSize(size());
    connect(m_touchSwipe, &TouchSwipe::eventEmitted, this,
            [this](const TouchSwipe::Event &event) { emit touchSwipeEvent(event); });

    // Present at the display refresh rate when it can be discovered; 60 Hz is
    // a safe default for headless/offscreen platforms.
    qreal refreshRate = 60.0;
    if (QScreen *screen = QGuiApplication::primaryScreen())
        refreshRate = screen->refreshRate();
    if (refreshRate < 1.0)
        refreshRate = 60.0;
    m_frameIntervalMs = qMax(1, int(1000.0 / refreshRate));

    m_presentTimer = new QTimer(this);
    m_presentTimer->setSingleShot(true);
    m_presentTimer->setTimerType(Qt::PreciseTimer);
    connect(m_presentTimer, &QTimer::timeout,
            this, &ViewportWidget::presentPendingFrame);

    setMouseTracking(true);
}

ViewportWidget::~ViewportWidget() = default;

void ViewportWidget::setKeymapperEngine(KeymapperEngine *engine)
{
    m_engine = engine;
}

QString ViewportWidget::buttonName(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton:
        return QStringLiteral("left");
    case Qt::RightButton:
        return QStringLiteral("right");
    case Qt::MiddleButton:
        return QStringLiteral("middle");
    default:
        return QString();
    }
}

void ViewportWidget::setPlaceholderText(const QString &text)
{
    m_placeholder->setText(text);
}

void ViewportWidget::setFrameIntervalMs(int intervalMs)
{
    m_frameIntervalMs = qMax(1, intervalMs);
}

void ViewportWidget::setAcceleratedPresentationEnabled(bool enabled)
{
    m_glEnabled = enabled;
    if (!enabled && m_gl) {
        // Fall back to the QPainter path with whatever is on screen.
        m_gl->hide();
        if (!m_lastFrame.isNull())
            m_frame = QPixmap::fromImage(m_lastFrame);
        update();
    }
}

bool ViewportWidget::isAccelerated() const
{
    return m_gl && m_gl->isReady();
}

void ViewportWidget::ensurePresenter()
{
    if (m_gl || !m_glEnabled)
        return;

    // Probe once: without a context the GL widget would paint over the frame
    // the painter fallback draws underneath it.
    if (!GlViewport::isSupported()) {
        m_glEnabled = false;
        emit presentationReady(false);
        return;
    }

    m_gl = new GlViewport(this);

    // Connect before showing: showing the widget initialises its context, and
    // initializeGL() emits readinessChanged() synchronously.
    connect(m_gl, &GlViewport::readinessChanged, this, [this](bool ready) {
        if (ready && !m_lastFrame.isNull())
            m_gl->setFrame(m_lastFrame);
        update();
        emit presentationReady(ready);
    });

    m_gl->setGeometry(rect());
    m_gl->lower();
    m_gl->show();

    // The placeholder, drop border and keymapper overlay must stay above the
    // GL surface, so restack them after the presenter joins the widget.
    m_placeholder->raise();
    m_dropBorder->raise();
    m_overlay->raise();
}

void ViewportWidget::schedulePresent()
{
    if (m_presentTimer->isActive())
        return;
    // The very first frame is shown immediately; later frames wait for the
    // next display slot so the UI never spins faster than the monitor.
    m_presentTimer->start(m_presentedFrames == 0 ? 0 : m_frameIntervalMs);
}

void ViewportWidget::presentPendingFrame()
{
    if (m_pendingFrame.isNull())
        return;

    const QImage frame = m_pendingFrame;
    m_pendingFrame = QImage();
    m_lastFrame = frame;

    ensurePresenter();
    if (m_glEnabled && m_gl && m_gl->isReady()) {
        m_gl->setFrame(frame);
        m_gl->show();
        m_frame = QPixmap();
    } else {
        m_frame = QPixmap::fromImage(frame);
        update();
    }

    m_placeholder->setVisible(false);
    ++m_presentedFrames;
}

void ViewportWidget::setFrameImage(const QImage &frame)
{
    if (frame.isNull()) {
        clearFrame();
        return;
    }

    // Latest frame wins: a frame that is still waiting for a slot is replaced
    // rather than queued, which keeps presentation latency bounded.
    if (!m_pendingFrame.isNull())
        ++m_droppedFrames;
    m_pendingFrame = frame;
    schedulePresent();
}

void ViewportWidget::setFrame(const QPixmap &frame)
{
    setFrameImage(frame.toImage());
}

void ViewportWidget::clearFrame()
{
    m_presentTimer->stop();
    m_pendingFrame = QImage();
    m_lastFrame = QImage();
    if (m_gl) {
        m_gl->clearFrame();
        m_gl->hide();
    }
    m_frame = QPixmap();
    m_placeholder->setVisible(true);
    update();
}

QStringList ViewportWidget::localFilesFrom(const QMimeData *mime)
{
    if (!mime || !mime->hasUrls())
        return QStringList();

    QStringList paths;
    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        // Only real local files; remote URLs and directories are ignored.
        if (url.isLocalFile()) {
            const QString path = url.toLocalFile();
            if (!path.isEmpty())
                paths << path;
        }
    }
    return paths;
}

void ViewportWidget::setDragBorderVisible(bool visible)
{
    m_dropBorder->setVisible(visible);
    if (visible)
        m_dropBorder->raise();
    m_overlay->raise();
}

void ViewportWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (localFilesFrom(event->mimeData()).isEmpty()) {
        event->ignore();
        return;
    }
    m_dragActive = true;
    setDragBorderVisible(true);
    emit dragActiveChanged(true);
    event->acceptProposedAction();
}

void ViewportWidget::dragMoveEvent(QDragMoveEvent *event)
{
    if (localFilesFrom(event->mimeData()).isEmpty()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
}

void ViewportWidget::dragLeaveEvent(QDragLeaveEvent *event)
{
    Q_UNUSED(event);
    m_dragActive = false;
    setDragBorderVisible(false);
    emit dragActiveChanged(false);
}

void ViewportWidget::dropEvent(QDropEvent *event)
{
    const QStringList paths = localFilesFrom(event->mimeData());
    m_dragActive = false;
    setDragBorderVisible(false);

    if (paths.isEmpty()) {
        event->ignore();
        return;
    }

    event->acceptProposedAction();
    emit filesDropped(paths);
}

void ViewportWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);

    // The widget is opaque, so every paint has to cover the full area even
    // when no frame has arrived yet.
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);

    if (m_frame.isNull())
        return;

    // QPainter fallback: scale the guest frame to fit, preserving its aspect.
    const QPixmap scaled = m_frame.scaled(size(), Qt::KeepAspectRatio,
                                          Qt::SmoothTransformation);
    const QPoint topLeft((width() - scaled.width()) / 2,
                         (height() - scaled.height()) / 2);
    painter.drawPixmap(topLeft, scaled);
}

void ViewportWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    syncChildGeometry();
}

void ViewportWidget::syncChildGeometry()
{
    if (m_touchSwipe)
        m_touchSwipe->setViewportSize(size());
    if (m_gl)
        m_gl->setGeometry(rect());
    if (m_dropBorder)
        m_dropBorder->setGeometry(rect());
    syncOverlayGeometry();
}

void ViewportWidget::syncOverlayGeometry()
{
    m_overlay->setGeometry(rect());
    m_overlay->raise();
}

void ViewportWidget::setTouchSwipeEnabled(bool enabled)
{
    m_touchSwipeEnabled = enabled;
    if (m_touchSwipe)
        m_touchSwipe->setViewportSize(size());
}

void ViewportWidget::mousePressEvent(QMouseEvent *event)
{
    // Mouse-as-finger takes the left button before the keymapper sees it.
    if (m_touchSwipeEnabled && m_touchSwipe && event->button() == Qt::LeftButton) {
        m_touchSwipe->begin(event->pos());
        event->accept();
        return;
    }

    const QString button = buttonName(event->button());
    if (!m_engine || button.isEmpty()) {
        QWidget::mousePressEvent(event);
        return;
    }

    m_mouseDown = true;
    m_lastMousePos = event->pos();
    emit mousePressed(button);
    event->accept();
}

void ViewportWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_touchSwipeEnabled && m_touchSwipe && event->button() == Qt::LeftButton) {
        m_touchSwipe->end(event->pos());
        event->accept();
        return;
    }

    const QString button = buttonName(event->button());
    if (!m_engine || button.isEmpty()) {
        QWidget::mouseReleaseEvent(event);
        return;
    }

    m_mouseDown = false;
    emit mouseReleased(button);
    event->accept();
}

void ViewportWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_touchSwipeEnabled && m_touchSwipe && m_touchSwipe->isActive()) {
        m_touchSwipe->move(event->pos());
        event->accept();
        return;
    }

    if (!m_engine) {
        QWidget::mouseMoveEvent(event);
        return;
    }

    // Only forward movement while a button is held, matching a locked pointer.
    const QPoint delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();
    if (m_mouseDown && (delta.x() != 0 || delta.y() != 0))
        emit mouseMoved(delta.x(), delta.y());

    event->accept();
}
