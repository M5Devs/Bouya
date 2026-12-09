/*
 * Bouya - shared-memory frame reader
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

#ifndef BOUYA_FRAMEBUFFER_H
#define BOUYA_FRAMEBUFFER_H

#include <QImage>
#include <QString>

/**
 * Reads the frame stream that the core publishes with ``-bouya-fb``.
 *
 * The file layout lives in ``core/include/ui/bouya-fb.h`` and is shared by
 * both sides, so the front-end never has to ask the guest for a screenshot:
 * it maps the file once and copies whichever slot the core published last.
 *
 * The class is a thin, allocation-free reader: poll() returns false when no
 * new frame is available, so it is cheap to call at the display refresh rate.
 */
class FrameBuffer
{
public:
    FrameBuffer();
    ~FrameBuffer();

    FrameBuffer(const FrameBuffer &) = delete;
    FrameBuffer &operator=(const FrameBuffer &) = delete;

    /**
     * Map *path* produced by the core.  Returns false when the file is
     * missing, too small, or does not carry a compatible header (for example
     * while the core is still starting up).  Safe to call repeatedly.
     */
    bool attach(const QString &path, QString *error = nullptr);
    void detach();
    bool isAttached() const { return m_base != nullptr; }

    /**
     * Copy the newest published frame into *frame* when it differs from the
     * one returned last.  Returns false when nothing new arrived.
     */
    bool poll(QImage *frame);

    /** Frames the core published since it started (0 when not attached). */
    quint64 frameCount() const;
    /** True when the core reported a GPU-accelerated (virgl) scanout. */
    bool isAccelerated() const;
    /** True once at least one frame was published. */
    bool isValid() const;

private:
    void unmap();
    /** Map the first *size* bytes of m_path, replacing any current mapping. */
    bool mapFile(qint64 size, QString *error);
    /** Grow the mapping when the core re-laid the file out (resize). */
    bool remapIfGrown();

    QString m_path;
    uchar *m_base = nullptr;
    qsizetype m_size = 0;
    quint64 m_lastSeq = 0;
};

#endif // BOUYA_FRAMEBUFFER_H
