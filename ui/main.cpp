/*
 * Bouya - application entry point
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
#include "ui/MainWindow.h"

#include <QApplication>
#include <QIcon>
#include <QStyleFactory>
#include <QSurfaceFormat>

int main(int argc, char *argv[])
{
    // The viewport presents guest frames from a texture.  Asking for a plain
    // 2.0 compatibility context with a 1-frame swap interval keeps it working
    // on Mesa, macOS and ANGLE alike, and makes the swap block on vsync so the
    // UI never renders faster than the display can show.
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::DefaultRenderableType);
    format.setSwapInterval(1);
    format.setDepthBufferSize(0);
    format.setStencilBufferSize(0);
    QSurfaceFormat::setDefaultFormat(format);

    QApplication app(argc, argv);

    QApplication::setApplicationName(QStringLiteral("Bouya"));
    QApplication::setApplicationDisplayName(QStringLiteral("Bouya"));
    QApplication::setOrganizationName(QStringLiteral("Bouya"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    // Prefer a dark base style where available; the widget stylesheet refines
    // colours on top of it.
    if (QStyleFactory::keys().contains(QStringLiteral("Fusion"), Qt::CaseInsensitive))
        QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/bouya.svg")));

    // A console is started with a game, so the command line can install and
    // run one directly; with no arguments the library window opens as usual.
    QString parseError;
    const LaunchOptions options =
        LaunchOptions::parse(QApplication::arguments().mid(1), &parseError);
    if (!parseError.isEmpty()) {
        fprintf(stderr, "bouya: %s\n\n%s", qPrintable(parseError),
                qPrintable(LaunchOptions::usage()));
        return 2;
    }
    if (options.version) {
        fprintf(stdout, "%s\n", qPrintable(LaunchOptions::versionString()));
        return 0;
    }
    if (options.help) {
        fprintf(stdout, "%s", qPrintable(LaunchOptions::usage()));
        return 0;
    }

    MainWindow window;
    window.applyLaunchOptions(options);
    window.show();

    return app.exec();
}
