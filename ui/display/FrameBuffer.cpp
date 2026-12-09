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

#include "display/FrameBuffer.h"

#include <QFile>
#include <QFileInfo>
#include <QtGlobal>

#include <atomic>
#include <cstring>

#include "bouya-fb.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

template <typename T>
inline T loadAcquire(const T *p)
{
#if defined(_MSC_VER)
    const T value = *reinterpret_cast<const volatile T *>(p);
    std::atomic_thread_fence(std::memory_order_acquire);
    return value;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

} // namespace

FrameBuffer::FrameBuffer() = default;

FrameBuffer::~FrameBuffer()
{
    detach();
}

void FrameBuffer::unmap()
{
    if (!m_base)
        return;
#ifdef Q_OS_WIN
    UnmapViewOfFile(m_base);
#else
    munmap(m_base, static_cast<size_t>(m_size));
#endif
    m_base = nullptr;
    m_size = 0;
}

void FrameBuffer::detach()
{
    unmap();
    m_path.clear();
    m_lastSeq = 0;
}

bool FrameBuffer::mapFile(qint64 size, QString *error)
{
    unmap();

#ifdef Q_OS_WIN
    QFile handle(m_path);
    if (!handle.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(m_path, handle.errorString());
        return false;
    }
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(handle.handle()));
    HANDLE mapping = CreateFileMappingA(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) {
        handle.close();
        if (error)
            *error = QStringLiteral("%1: CreateFileMapping failed").arg(m_path);
        return false;
    }
    void *base = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping);
    handle.close();
    if (!base) {
        if (error)
            *error = QStringLiteral("%1: MapViewOfFile failed").arg(m_path);
        return false;
    }
#else
    const QByteArray native = QFile::encodeName(m_path);
    const int fd = ::open(native.constData(), O_RDONLY);
    if (fd < 0) {
        if (error)
            *error = QStringLiteral("%1: cannot open").arg(m_path);
        return false;
    }
    void *base = mmap(nullptr, static_cast<size_t>(size), PROT_READ, MAP_SHARED,
                      fd, 0);
    ::close(fd);
    if (base == MAP_FAILED) {
        if (error)
            *error = QStringLiteral("%1: cannot map").arg(m_path);
        return false;
    }
#endif

    m_base = static_cast<uchar *>(base);
    m_size = static_cast<qsizetype>(size);
    return true;
}

bool FrameBuffer::remapIfGrown()
{
    const QFileInfo info(m_path);
    const qint64 size = info.size();
    if (size <= m_size)
        return true;

    const quint64 lastSeq = m_lastSeq;
    if (!mapFile(size, nullptr))
        return false;
    m_lastSeq = lastSeq;
    return true;
}

bool FrameBuffer::attach(const QString &path, QString *error)
{
    detach();

    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    if (path.isEmpty())
        return fail(QStringLiteral("no frame buffer path"));
    m_path = path;

    const QFileInfo info(path);
    if (!info.exists())
        return fail(QStringLiteral("%1 does not exist").arg(path));
    const qint64 size = info.size();
    if (size < static_cast<qint64>(sizeof(BouyaFBHeader)))
        return fail(QStringLiteral("%1 is too small (%2 bytes)").arg(path).arg(size));

    if (!mapFile(size, error))
        return false;

    const auto *header = reinterpret_cast<const BouyaFBHeader *>(m_base);
    if (header->magic != BOUYA_FB_MAGIC || header->version != BOUYA_FB_VERSION
        || header->slot_count == 0 || header->slot_count > 16) {
        unmap();
        return fail(QStringLiteral("%1 is not a Bouya frame buffer").arg(path));
    }

    m_lastSeq = 0;
    return true;
}

bool FrameBuffer::poll(QImage *frame)
{
    if (!m_base || !frame)
        return false;

    if (!remapIfGrown())
        return false;

    const auto *header = reinterpret_cast<const BouyaFBHeader *>(m_base);
    const quint64 seq = loadAcquire(&header->write_seq);
    if (seq == 0 || seq == m_lastSeq)
        return false;

    const quint32 width = header->width;
    const quint32 height = header->height;
    const quint32 stride = header->stride;
    const quint32 index = header->write_index;

    if (width == 0 || height == 0 || stride < width * 4u
        || index >= header->slot_count
        || header->format != BOUYA_FB_FORMAT_XRGB8888) {
        return false;
    }

    const quint64 slotsOffset = header->slots_offset;
    const quint64 needed = slotsOffset
                           + static_cast<quint64>(header->slot_count) * sizeof(BouyaFBSlot);
    if (needed > static_cast<quint64>(m_size))
        return false;

    const auto *slotTable =
        reinterpret_cast<const BouyaFBSlot *>(m_base + slotsOffset);
    const BouyaFBSlot &slot = slotTable[index];
    if (slot.offset == 0 || slot.size < static_cast<quint64>(stride) * height
        || slot.offset + slot.size > static_cast<quint64>(m_size)) {
        return false;
    }
    if (loadAcquire(&slot.seq) == 0)
        return false;

    const uchar *pixels = m_base + slot.offset;
    QImage view(pixels, static_cast<int>(width), static_cast<int>(height),
                static_cast<int>(stride), QImage::Format_RGB32);

    // Copy while the writer cannot reuse the slot, then confirm it did not.
    QImage copy = view.copy();
    if (loadAcquire(&slot.seq) != loadAcquire(&header->write_seq))
        return false;

    m_lastSeq = seq;
    *frame = std::move(copy);
    return true;
}

quint64 FrameBuffer::frameCount() const
{
    if (!m_base)
        return 0;
    const auto *header = reinterpret_cast<const BouyaFBHeader *>(m_base);
    return loadAcquire(&header->frame_count);
}

bool FrameBuffer::isAccelerated() const
{
    if (!m_base)
        return false;
    const auto *header = reinterpret_cast<const BouyaFBHeader *>(m_base);
    return (loadAcquire(&header->flags) & BOUYA_FB_FLAG_GL) != 0;
}

bool FrameBuffer::isValid() const
{
    if (!m_base)
        return false;
    const auto *header = reinterpret_cast<const BouyaFBHeader *>(m_base);
    return (loadAcquire(&header->flags) & BOUYA_FB_FLAG_VALID) != 0;
}
