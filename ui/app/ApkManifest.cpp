/*
 * Bouya - APK manifest reader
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

#include "app/ApkManifest.h"

#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStringList>

#include <cstring>

#include <QtGlobal>

#if defined(BOUYA_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace {

constexpr quint32 kEndOfCentralDir = 0x06054b50;
constexpr quint32 kCentralFileHeader = 0x02014b50;
constexpr quint32 kLocalFileHeader = 0x04034b50;

constexpr quint16 kChunkStringPool = 0x0001;
constexpr quint16 kChunkStartElement = 0x0102;

constexpr quint32 kNoIndex = 0xffffffff;

constexpr quint8 kTypeString = 0x03;

quint16 readU16(const QByteArray &data, int offset)
{
    if (offset < 0 || offset + 2 > data.size())
        return 0;
    return quint16(quint8(data.at(offset)))
           | quint16(quint8(data.at(offset + 1))) << 8;
}

quint32 readU32(const QByteArray &data, int offset)
{
    if (offset < 0 || offset + 4 > data.size())
        return 0;
    return quint32(quint8(data.at(offset)))
           | quint32(quint8(data.at(offset + 1))) << 8
           | quint32(quint8(data.at(offset + 2))) << 16
           | quint32(quint8(data.at(offset + 3))) << 24;
}

/** The string pool of a binary XML document, decoded on demand. */
class StringPool
{
public:
    bool parse(const QByteArray &data, int chunkOffset, int chunkSize)
    {
        const quint32 count = readU32(data, chunkOffset + 8);
        const quint32 flags = readU32(data, chunkOffset + 16);
        const quint32 stringsStart = readU32(data, chunkOffset + 20);
        m_utf8 = (flags & 0x100) != 0;
        m_base = chunkOffset + int(stringsStart);
        m_offsets.clear();
        m_offsets.reserve(int(count));
        for (quint32 i = 0; i < count; ++i) {
            const quint32 offset = readU32(data, chunkOffset + 28 + int(i) * 4);
            if (offset == kNoIndex)
                continue;
            m_offsets.append(int(offset));
        }
        m_data = data;
        m_chunkEnd = chunkOffset + chunkSize;
        return true;
    }

    QString at(quint32 index) const
    {
        if (index >= quint32(m_offsets.size()))
            return QString();
        int pos = m_base + m_offsets.at(int(index));
        if (pos < 0 || pos >= m_chunkEnd || pos >= m_data.size())
            return QString();

        if (m_utf8) {
            // UTF-8 pool: the length is stored twice (characters, then bytes),
            // each as one byte or two when the high bit is set.
            int chars = quint8(m_data.at(pos));
            if (chars & 0x80) {
                chars = ((chars & 0x7f) << 8) | quint8(m_data.at(pos + 1));
                pos += 2;
            } else {
                pos += 1;
            }
            Q_UNUSED(chars);
            int bytes = quint8(m_data.at(pos));
            if (bytes & 0x80) {
                bytes = ((bytes & 0x7f) << 8) | quint8(m_data.at(pos + 1));
                pos += 2;
            } else {
                pos += 1;
            }
            if (pos + bytes > m_data.size())
                return QString();
            return QString::fromUtf8(m_data.constData() + pos, bytes);
        }

        int chars = readU16(m_data, pos);
        if (chars & 0x8000) {
            chars = ((chars & 0x7fff) << 16) | readU16(m_data, pos + 2);
            pos += 4;
        } else {
            pos += 2;
        }
        if (pos + chars * 2 > m_data.size())
            return QString();
        return QString::fromUtf16(
            reinterpret_cast<const char16_t *>(m_data.constData() + pos), chars);
    }

private:
    QByteArray m_data;
    QList<int> m_offsets;
    int m_base = 0;
    int m_chunkEnd = 0;
    bool m_utf8 = true;
};

QString packageFromAapt(const QString &apkPath)
{
    // aapt prints: package: name='com.example' versionCode='1' ...
    const QStringList tools { QStringLiteral("aapt2"), QStringLiteral("aapt") };
    for (const QString &tool : tools) {
        QProcess process;
        process.start(tool, { QStringLiteral("dump"), QStringLiteral("badging"),
                              apkPath });
        if (!process.waitForStarted(3000))
            continue;
        if (!process.waitForFinished(10000))
            continue;
        if (process.exitCode() != 0)
            continue;
        const QString output = QString::fromUtf8(process.readAllStandardOutput());
        const QString marker = QStringLiteral("package: name='");
        const int start = output.indexOf(marker);
        if (start < 0)
            continue;
        const int valueStart = start + marker.size();
        const int end = output.indexOf(QLatin1Char('\''), valueStart);
        if (end > valueStart)
            return output.mid(valueStart, end - valueStart);
    }
    return QString();
}

} // namespace

bool ApkManifest::supportsDeflate()
{
#if defined(BOUYA_HAVE_ZLIB)
    return true;
#else
    return false;
#endif
}

QByteArray ApkManifest::readZipEntry(const QByteArray &archive,
                                     const QString &entryName,
                                     QString *error)
{
    // The end-of-central-directory record sits at the tail, after an optional
    // comment of up to 64 KiB.
    const int searchFrom = qMax(0, archive.size() - (0xffff + 22));
    int eocd = -1;
    for (int i = archive.size() - 22; i >= searchFrom; --i) {
        if (readU32(archive, i) == kEndOfCentralDir) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        if (error)
            *error = QStringLiteral("not a ZIP archive (no end of central directory)");
        return QByteArray();
    }

    const quint32 entries = readU16(archive, eocd + 10);
    quint32 offset = readU32(archive, eocd + 16);

    for (quint32 i = 0; i < entries; ++i) {
        if (readU32(archive, int(offset)) != kCentralFileHeader) {
            if (error)
                *error = QStringLiteral("corrupt central directory");
            return QByteArray();
        }
        const quint16 method = readU16(archive, int(offset) + 10);
        const quint32 compressedSize = readU32(archive, int(offset) + 20);
        const quint32 uncompressedSize = readU32(archive, int(offset) + 24);
        const quint16 nameLen = readU16(archive, int(offset) + 28);
        const quint16 extraLen = readU16(archive, int(offset) + 30);
        const quint16 commentLen = readU16(archive, int(offset) + 32);
        const quint32 localOffset = readU32(archive, int(offset) + 42);
        const QString name = QString::fromUtf8(
            archive.constData() + int(offset) + 46, nameLen);

        if (name == entryName) {
            if (readU32(archive, int(localOffset)) != kLocalFileHeader) {
                if (error)
                    *error = QStringLiteral("corrupt local header for %1").arg(name);
                return QByteArray();
            }
            const quint16 localNameLen = readU16(archive, int(localOffset) + 26);
            const quint16 localExtraLen = readU16(archive, int(localOffset) + 28);
            const int dataStart = int(localOffset) + 30 + localNameLen + localExtraLen;
            if (dataStart + int(compressedSize) > archive.size()) {
                if (error)
                    *error = QStringLiteral("truncated entry %1").arg(name);
                return QByteArray();
            }
            const QByteArray payload = archive.mid(dataStart, int(compressedSize));

            if (method == 0)
                return payload;

            if (method == 8) {
#if defined(BOUYA_HAVE_ZLIB)
                QByteArray out(int(uncompressedSize), Qt::Uninitialized);
                z_stream stream;
                std::memset(&stream, 0, sizeof(stream));
                // Raw deflate: no zlib header, which is what ZIP stores.
                if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
                    if (error)
                        *error = QStringLiteral("zlib init failed");
                    return QByteArray();
                }
                stream.next_in = reinterpret_cast<Bytef *>(
                    const_cast<char *>(payload.constData()));
                stream.avail_in = uInt(payload.size());
                stream.next_out = reinterpret_cast<Bytef *>(out.data());
                stream.avail_out = uInt(out.size());
                const int rc = inflate(&stream, Z_FINISH);
                inflateEnd(&stream);
                if (rc != Z_STREAM_END) {
                    if (error)
                        *error = QStringLiteral("could not inflate %1").arg(name);
                    return QByteArray();
                }
                out.resize(int(stream.total_out));
                return out;
#else
                if (error)
                    *error = QStringLiteral(
                        "this build cannot inflate ZIP entries (no zlib); "
                        "install aapt or pass --package");
                return QByteArray();
#endif
            }

            if (error)
                *error = QStringLiteral("unsupported compression method %1").arg(method);
            return QByteArray();
        }

        offset += 46 + nameLen + extraLen + commentLen;
    }

    if (error)
        *error = QStringLiteral("%1 not found in archive").arg(entryName);
    return QByteArray();
}

QString ApkManifest::packageFromBinaryXml(const QByteArray &manifest, QString *error)
{
    if (manifest.size() < 8) {
        if (error)
            *error = QStringLiteral("manifest is empty");
        return QString();
    }

    StringPool pool;
    bool poolReady = false;

    int offset = 8;  // ResXMLTree header
    while (offset + 8 <= manifest.size()) {
        const quint16 type = readU16(manifest, offset);
        const quint16 headerSize = readU16(manifest, offset + 2);
        const quint32 chunkSize = readU32(manifest, offset + 4);
        if (chunkSize < 8 || offset + int(chunkSize) > manifest.size())
            break;

        if (type == kChunkStringPool) {
            poolReady = pool.parse(manifest, offset, int(chunkSize));
        } else if (type == kChunkStartElement && poolReady) {
            const quint32 nameIndex = readU32(manifest, offset + 20);
            if (pool.at(nameIndex) == QLatin1String("manifest")) {
                const quint16 attributeStart = readU16(manifest, offset + 24);
                const quint16 attributeSize = readU16(manifest, offset + 26);
                const quint16 attributeCount = readU16(manifest, offset + 28);
                for (quint16 i = 0; i < attributeCount; ++i) {
                    // attributeStart is relative to the attrExt structure, which
                    // begins after the 16-byte chunk header.
                    const int attr = offset + 16 + attributeStart
                                     + int(i) * attributeSize;
                    const quint32 attrName = readU32(manifest, attr + 4);
                    if (pool.at(attrName) != QLatin1String("package"))
                        continue;
                    const quint32 rawValue = readU32(manifest, attr + 8);
                    if (rawValue != kNoIndex) {
                        const QString value = pool.at(rawValue);
                        if (!value.isEmpty())
                            return value;
                    }
                    const quint8 dataType = quint8(manifest.at(attr + 15));
                    const quint32 data = readU32(manifest, attr + 16);
                    if (dataType == kTypeString)
                        return pool.at(data);
                }
                if (error)
                    *error = QStringLiteral("manifest has no package attribute");
                return QString();
            }
        }

        offset += int(chunkSize);
        Q_UNUSED(headerSize);
    }

    if (error)
        *error = QStringLiteral("no <manifest> element in binary XML");
    return QString();
}

QString ApkManifest::packageName(const QString &apkPath, QString *error)
{
    if (!QFileInfo::exists(apkPath)) {
        if (error)
            *error = QStringLiteral("no such APK: %1").arg(apkPath);
        return QString();
    }

    QFile file(apkPath);
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray archive = file.readAll();
        QString zipError;
        const QByteArray manifest =
            readZipEntry(archive, QStringLiteral("AndroidManifest.xml"), &zipError);
        if (!manifest.isEmpty()) {
            QString xmlError;
            const QString package = packageFromBinaryXml(manifest, &xmlError);
            if (!package.isEmpty())
                return package;
            if (error)
                *error = xmlError;
        } else if (error) {
            *error = zipError;
        }
    }

    // Fall back to the SDK tools before giving up: they understand manifest
    // features this parser does not.
    const QString package = packageFromAapt(apkPath);
    if (!package.isEmpty())
        return package;

    if (error && error->isEmpty())
        *error = QStringLiteral("could not read the package name from %1").arg(apkPath);
    return QString();
}
