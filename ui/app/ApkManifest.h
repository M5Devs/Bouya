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

#ifndef BOUYA_APKMANIFEST_H
#define BOUYA_APKMANIFEST_H

#include <QByteArray>
#include <QString>

/**
 * Reads the package name out of an APK.
 *
 * ``bouya --run game.apk`` needs the package to push the OBB into the right
 * directory and to start the game, and the manifest inside an APK is compiled
 * binary XML, not text.  This class unzips ``AndroidManifest.xml`` and walks
 * the binary XML string pool and start tag itself, so no Android SDK has to be
 * installed to launch a game.
 *
 * When zlib is not available (some MSVC builds) or the archive is unusual, the
 * class falls back to ``aapt2``/``aapt`` from PATH.  If neither works the
 * caller is told, and ``--package`` remains the escape hatch.
 */
class ApkManifest
{
public:
    /** Package name from *apkPath*, or an empty string on failure. */
    static QString packageName(const QString &apkPath, QString *error = nullptr);

    /** Package name from raw binary XML bytes. */
    static QString packageFromBinaryXml(const QByteArray &manifest,
                                        QString *error = nullptr);

    /** Extract one entry from a ZIP archive (stored or deflated). */
    static QByteArray readZipEntry(const QByteArray &archive,
                                   const QString &entryName,
                                   QString *error = nullptr);

    /** True when this build can inflate deflated ZIP entries. */
    static bool supportsDeflate();
};

#endif // BOUYA_APKMANIFEST_H
