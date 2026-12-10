/*
 * Bouya - command line launch options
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

#ifndef BOUYA_LAUNCHOPTIONS_H
#define BOUYA_LAUNCHOPTIONS_H

#include <QString>
#include <QStringList>

/**
 * What the user asked for on the command line.
 *
 * The GUI stays the default: with no arguments Bouya opens the library window.
 * Passing an APK turns it into a launcher, which is how a console is used:
 *
 *     bouya --run /games/Soul Fjord.apk --obb /games/Soul Fjord.obb --fullscreen
 *
 * Parsing is pure and tested, so the window never has to deal with raw argv.
 */
struct LaunchOptions
{
    QString diskPath;     ///< Disk image to boot (qcow2 or raw).
    QString cdromPath;    ///< ISO to boot from instead of a disk.
    QString kernelPath;   ///< Kernel for a direct boot of a cooked image.
    QString initrdPath;   ///< Initial ramdisk for a direct boot.
    QString kernelArgs;   ///< Kernel command line for a direct boot.
    QString apkPath;      ///< APK to install and start.
    QString obbPath;      ///< OBB file, or a directory of OBB files.
    QString packageName;  ///< Package to start (read from the APK when empty).
    QString profile;      ///< Gamepad profile ("ouya", "classic-touch", ...).
    QString joystick;     ///< Joystick device path ("/dev/input/js0").
    bool fullscreen = false;
    bool noGamepad = false;
    bool softwareGpu = false;  ///< stdvga scanout instead of virtio-gpu.
    bool help = false;
    bool version = false;

    /** True when nothing was requested beyond starting the GUI. */
    bool isEmpty() const;

    /** True when an APK was requested. */
    bool hasLaunch() const { return !apkPath.isEmpty(); }

    /**
     * Parse *arguments* (without the program name).  On failure *error* is
     * filled and the returned options have ``help`` set so the caller prints
     * the usage and exits non-zero.
     */
    static LaunchOptions parse(const QStringList &arguments, QString *error = nullptr);

    /** Usage text, one option per line. */
    static QString usage();

    /** Program version reported by --version. */
    static QString versionString();
};

#endif // BOUYA_LAUNCHOPTIONS_H
