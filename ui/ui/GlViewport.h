/*
 * Bouya - GPU frame presenter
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

#ifndef BOUYA_GLVIEWPORT_H
#define BOUYA_GLVIEWPORT_H

#include <QImage>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLTexture>
#include <QOpenGLWidget>

/**
 * Presents guest frames with the host GPU.
 *
 * Each frame is uploaded once as an RGBA texture and drawn as a textured quad
 * scaled to fit the widget while keeping the guest aspect ratio.  Buffer swaps
 * follow the display refresh (swap interval 1), so presentation is paced by
 * vsync instead of by the capture timer.
 *
 * Context creation can fail (a headless CI runner, an X server without GLX, a
 * driver without EGL).  In that case initializeGL() never runs, isReady()
 * stays false and the owner keeps using its QPainter fallback.
 */
class GlViewport : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT

public:
    explicit GlViewport(QWidget *parent = nullptr);

    /**
     * True when this host can create an OpenGL context.  Callers use it to
     * decide whether to instantiate the widget at all; a widget whose context
     * cannot be created would cover the QPainter fallback with a blank area.
     */
    static bool isSupported();
    ~GlViewport() override;

    /** True once a usable OpenGL context has been initialised. */
    bool isReady() const { return m_ready; }

    /** Replace the displayed frame.  The upload is deferred to the next paint. */
    void setFrame(const QImage &frame);
    /** Drop the current frame and clear to black. */
    void clearFrame();
    const QImage &frame() const { return m_frame; }

signals:
    /** Emitted whenever the GL context becomes usable or is lost. */
    void readinessChanged(bool ready);

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int width, int height) override;

private:
    void uploadTexture();
    void destroyResources();
    /** Aspect-preserving quad in normalised device coordinates. */
    void quadExtent(float *x, float *y) const;

    QImage m_frame;
    QOpenGLTexture *m_texture = nullptr;
    QOpenGLShaderProgram *m_program = nullptr;
    QOpenGLBuffer m_vbo { QOpenGLBuffer::VertexBuffer };
    bool m_ready = false;
    bool m_textureDirty = false;
};

#endif // BOUYA_GLVIEWPORT_H
