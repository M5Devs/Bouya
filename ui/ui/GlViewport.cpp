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

#include "ui/GlViewport.h"

#include <QOffscreenSurface>
#include <QOpenGLContext>

namespace {

// GLSL 110/ES 1.00 source: it compiles on desktop compatibility contexts and
// on GLES2 drivers alike, which keeps the widget portable without a shader
// version probe.
constexpr char kVertexShader[] = R"(
attribute vec2 a_position;
attribute vec2 a_texcoord;
varying vec2 v_texcoord;
void main()
{
    v_texcoord = a_texcoord;
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)";

constexpr char kFragmentShader[] = R"(
varying vec2 v_texcoord;
uniform sampler2D u_texture;
void main()
{
    gl_FragColor = texture2D(u_texture, v_texcoord);
}
)";

} // namespace

bool GlViewport::isSupported()
{
    // Probe the platform plugin before a QOpenGLWidget is created: a widget
    // with a dead context paints over its parent, which would hide the
    // QPainter fallback instead of letting it show the frame.
    QOpenGLContext context;
    if (!context.create())
        return false;

    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!surface.isValid())
        return false;

    const bool current = context.makeCurrent(&surface);
    if (current)
        context.doneCurrent();
    return current;
}

GlViewport::GlViewport(QWidget *parent)
    : QOpenGLWidget(parent)
{
    setObjectName(QStringLiteral("glViewport"));
    // The guest surface is opaque, so skipping the alpha blend is both faster
    // and avoids a visible halo around letterboxed frames.
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAutoFillBackground(false);
}

GlViewport::~GlViewport()
{
    // The context has to be current before its objects can be deleted.
    if (m_ready && context() && context()->isValid()) {
        makeCurrent();
        destroyResources();
        doneCurrent();
    }
}

void GlViewport::initializeGL()
{
    // A host with no usable GL driver still calls initializeGL() with a null
    // context; touching the context there crashes, and the painter fallback is
    // exactly what such a host should get.
    QOpenGLContext *ctx = context();
    if (!ctx || !ctx->isValid())
        return;

    initializeOpenGLFunctions();

    // A functor connection cannot be "unique"; initializeGL runs once per
    // context, so a plain connection is already single.
    connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this,
            [this]() {
                makeCurrent();
                destroyResources();
                doneCurrent();
            });

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    m_program = new QOpenGLShaderProgram(this);
    if (!m_program->addShaderFromSourceCode(QOpenGLShader::Vertex,
                                            kVertexShader)
        || !m_program->addShaderFromSourceCode(QOpenGLShader::Fragment,
                                               kFragmentShader)
        || !m_program->link()) {
        // No usable shader pipeline: leave isReady() false so the owner keeps
        // painting with QPainter instead of showing an empty black widget.
        delete m_program;
        m_program = nullptr;
        return;
    }

    m_program->bind();
    m_program->setUniformValue("u_texture", 0);
    m_program->release();

    m_vbo.create();
    m_vbo.bind();
    m_vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw);
    m_vbo.allocate(16 * sizeof(float));
    m_vbo.release();

    m_ready = true;
    emit readinessChanged(true);
}

void GlViewport::resizeGL(int width, int height)
{
    Q_UNUSED(width)
    Q_UNUSED(height)
}

void GlViewport::quadExtent(float *x, float *y) const
{
    *x = 1.0f;
    *y = 1.0f;

    const int w = width();
    const int h = height();
    if (m_frame.isNull() || w <= 0 || h <= 0)
        return;

    const float widgetAspect = float(w) / float(h);
    const float frameAspect = float(m_frame.width()) / float(m_frame.height());
    if (frameAspect > widgetAspect)
        *y = widgetAspect / frameAspect; // letterbox top and bottom
    else
        *x = frameAspect / widgetAspect; // pillarbox left and right
}

void GlViewport::uploadTexture()
{
    if (m_frame.isNull())
        return;

    // RGBA8888 has no row padding, so the QImage buffer can be handed to GL
    // directly without a repack.
    const QImage source =
        m_frame.format() == QImage::Format_RGBA8888
            ? m_frame
            : m_frame.convertToFormat(QImage::Format_RGBA8888);

    if (!m_texture) {
        m_texture = new QOpenGLTexture(QOpenGLTexture::Target2D);
        m_texture->setMinificationFilter(QOpenGLTexture::Linear);
        m_texture->setMagnificationFilter(QOpenGLTexture::Linear);
        m_texture->setWrapMode(QOpenGLTexture::ClampToEdge);
        m_texture->setMipLevels(1);
        m_texture->setFormat(QOpenGLTexture::RGBA8_UNorm);
        m_texture->setSize(source.width(), source.height());
        m_texture->allocateStorage();
    } else if (m_texture->width() != source.width()
               || m_texture->height() != source.height()) {
        m_texture->destroy();
        m_texture->setSize(source.width(), source.height());
        m_texture->allocateStorage();
    }

    m_texture->setData(QOpenGLTexture::RGBA, QOpenGLTexture::UInt8,
                       source.constBits());
    m_textureDirty = false;
}

void GlViewport::paintGL()
{
    if (!context() || !context()->isValid())
        return;

    glClear(GL_COLOR_BUFFER_BIT);

    if (!m_program || m_frame.isNull())
        return;

    if (m_textureDirty || !m_texture)
        uploadTexture();
    if (!m_texture || !m_texture->isStorageAllocated())
        return;

    float sx = 1.0f;
    float sy = 1.0f;
    quadExtent(&sx, &sy);

    // QImage rows run top-to-bottom while GL textures run bottom-to-top, so
    // the V coordinates are flipped here rather than on the CPU.
    const float vertices[] = {
        -sx, -sy, 0.0f, 1.0f,
         sx, -sy, 1.0f, 1.0f,
        -sx,  sy, 0.0f, 0.0f,
         sx,  sy, 1.0f, 0.0f,
    };

    m_program->bind();
    m_vbo.bind();
    m_vbo.write(0, vertices, sizeof(vertices));

    const int position = m_program->attributeLocation("a_position");
    const int texcoord = m_program->attributeLocation("a_texcoord");
    m_program->enableAttributeArray(position);
    m_program->enableAttributeArray(texcoord);
    m_program->setAttributeBuffer(position, GL_FLOAT, 0, 2,
                                 4 * sizeof(float));
    m_program->setAttributeBuffer(texcoord, GL_FLOAT, 2 * sizeof(float), 2,
                                 4 * sizeof(float));

    glActiveTexture(GL_TEXTURE0);
    m_texture->bind(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_texture->release(0);

    m_program->disableAttributeArray(position);
    m_program->disableAttributeArray(texcoord);
    m_vbo.release();
    m_program->release();
}

void GlViewport::setFrame(const QImage &frame)
{
    m_frame = frame;
    m_textureDirty = true;
    update();
}

void GlViewport::clearFrame()
{
    m_frame = QImage();
    m_textureDirty = false;
    update();
}

void GlViewport::destroyResources()
{
    if (m_texture) {
        m_texture->destroy();
        delete m_texture;
        m_texture = nullptr;
    }
    if (m_vbo.isCreated())
        m_vbo.destroy();
    delete m_program;
    m_program = nullptr;
    m_ready = false;
}
