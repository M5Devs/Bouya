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

#include "app/LaunchOptions.h"

#include "input/GamepadMapper.h"

namespace {
constexpr char kVersion[] = "0.2.0";
}

bool LaunchOptions::isEmpty() const
{
    return apkPath.isEmpty() && obbPath.isEmpty() && profile.isEmpty()
           && joystick.isEmpty() && !fullscreen && !noGamepad;
}

QString LaunchOptions::versionString()
{
    return QStringLiteral("bouya %1").arg(QString::fromLatin1(kVersion));
}

QString LaunchOptions::usage()
{
    return QStringLiteral(
        "Usage: bouya [options]\n"
        "\n"
        "  --run <apk>        install and start an APK once the guest has booted\n"
        "  --obb <path>       push an OBB file, or every file in a directory\n"
        "  --package <name>   package to start (read from the APK by default)\n"
        "  --fullscreen       start in fullscreen\n"
        "  --profile <name>   gamepad profile: %1\n"
        "  --joystick <dev>   joystick device (default: first /dev/input/js*)\n"
        "  --no-gamepad       do not open a joystick\n"
        "  --version          print the version and exit\n"
        "  --help             print this help and exit\n")
        .arg(GamepadMapper::profileNames().join(QStringLiteral(", ")));
}

LaunchOptions LaunchOptions::parse(const QStringList &arguments, QString *error)
{
    LaunchOptions options;
    auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        options.help = true;
        return options;
    };

    for (int i = 0; i < arguments.size(); ++i) {
        const QString arg = arguments.at(i);
        auto value = [&](const QString &name) -> QString {
            if (i + 1 >= arguments.size()) {
                if (error)
                    *error = QStringLiteral("%1 needs a value").arg(name);
                return QString();
            }
            return arguments.at(++i);
        };

        if (arg == QLatin1String("--help") || arg == QLatin1String("-h")) {
            options.help = true;
        } else if (arg == QLatin1String("--version")) {
            options.version = true;
        } else if (arg == QLatin1String("--fullscreen") || arg == QLatin1String("-f")) {
            options.fullscreen = true;
        } else if (arg == QLatin1String("--no-gamepad")) {
            options.noGamepad = true;
        } else if (arg == QLatin1String("--run") || arg == QLatin1String("--apk")) {
            options.apkPath = value(arg);
            if (options.apkPath.isEmpty())
                return fail(QStringLiteral("--run needs an APK path"));
        } else if (arg == QLatin1String("--obb")) {
            options.obbPath = value(arg);
            if (options.obbPath.isEmpty())
                return fail(QStringLiteral("--obb needs a path"));
        } else if (arg == QLatin1String("--package")) {
            options.packageName = value(arg);
            if (options.packageName.isEmpty())
                return fail(QStringLiteral("--package needs a package name"));
        } else if (arg == QLatin1String("--profile")) {
            const QString name = value(arg);
            bool ok = false;
            GamepadMapper::profileFromName(name, &ok);
            if (!ok)
                return fail(QStringLiteral("unknown profile '%1' (known: %2)")
                                .arg(name, GamepadMapper::profileNames()
                                               .join(QStringLiteral(", "))));
            options.profile = name;
        } else if (arg == QLatin1String("--joystick")) {
            options.joystick = value(arg);
            if (options.joystick.isEmpty())
                return fail(QStringLiteral("--joystick needs a device path"));
        } else {
            return fail(QStringLiteral("unknown option '%1'").arg(arg));
        }
    }

    return options;
}
