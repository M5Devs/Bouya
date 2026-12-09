/*
 * Bouya - APK launch sequence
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

#include "app/LaunchSequence.h"

#include "app/ApkManifest.h"
#include "tools/AdbClient.h"

#include <QDir>
#include <QFileInfo>

LaunchSequence::LaunchSequence(AdbClient *adb, QObject *parent)
    : QObject(parent)
    , m_adb(adb)
{
}

QString LaunchSequence::obbRemoteDirectory(const QString &packageName)
{
    return QStringLiteral("/sdcard/Android/obb/%1").arg(packageName);
}

QStringList LaunchSequence::obbFiles(const QString &obbPath)
{
    if (obbPath.isEmpty())
        return {};

    const QFileInfo info(obbPath);
    if (info.isDir()) {
        // Push every regular file, sorted so the log and the plan are stable.
        const QStringList names = QDir(obbPath).entryList(
            QDir::Files | QDir::Readable, QDir::Name);
        QStringList files;
        files.reserve(names.size());
        for (const QString &name : names)
            files.append(QDir(obbPath).filePath(name));
        return files;
    }
    if (info.isFile())
        return { info.absoluteFilePath() };
    return {};
}

QStringList LaunchSequence::monkeyArguments(const QString &packageName)
{
    return {
        QStringLiteral("shell"), QStringLiteral("monkey"),
        QStringLiteral("-p"), packageName,
        QStringLiteral("-c"), QStringLiteral("android.intent.category.LAUNCHER"),
        QStringLiteral("1"),
    };
}

QList<LaunchSequence::Step> LaunchSequence::plan(const QString &apkPath,
                                                 const QString &packageName,
                                                 const QStringList &obbFiles)
{
    QList<Step> steps;

    // -g grants the runtime permissions at install time.  Without it a game
    // that asks for storage on first run shows a permission dialog the console
    // has no way to answer.
    steps.append({ QStringLiteral("Installing %1").arg(QFileInfo(apkPath).fileName()),
                   AdbClient::installArguments(apkPath, QString(),
                                               /*grantPermissions=*/true) });

    const QString remoteDir = obbRemoteDirectory(packageName);
    for (const QString &file : obbFiles) {
        const QString remote = remoteDir + QLatin1Char('/')
                               + QFileInfo(file).fileName();
        steps.append({ QStringLiteral("Pushing %1").arg(QFileInfo(file).fileName()),
                       AdbClient::pushArguments(file, remote, QString()) });
    }

    steps.append({ QStringLiteral("Starting %1").arg(packageName),
                   monkeyArguments(packageName) });
    return steps;
}

bool LaunchSequence::prepare(const LaunchOptions &options, QString *error)
{
    if (options.apkPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("no APK to launch");
        return false;
    }

    m_package = options.packageName;
    if (m_package.isEmpty()) {
        QString manifestError;
        m_package = ApkManifest::packageName(options.apkPath, &manifestError);
        if (m_package.isEmpty()) {
            if (error) {
                *error = QStringLiteral("could not determine the package name of "
                                        "%1 (%2); pass --package")
                             .arg(QFileInfo(options.apkPath).fileName(), manifestError);
            }
            return false;
        }
    }

    m_steps = plan(options.apkPath, m_package, obbFiles(options.obbPath));
    m_index = 0;
    return true;
}

bool LaunchSequence::start()
{
    if (m_steps.isEmpty() || !m_adb)
        return false;
    if (m_running)
        return false;

    m_running = true;
    connect(m_adb, &AdbClient::finished, this, &LaunchSequence::onAdbFinished,
            Qt::UniqueConnection);
    connect(m_adb, &AdbClient::outputLine, this, &LaunchSequence::logLine,
            Qt::UniqueConnection);
    runNext();
    return true;
}

void LaunchSequence::runNext()
{
    if (m_index >= m_steps.size()) {
        m_running = false;
        emit finished(true, tr("Started %1").arg(m_package));
        return;
    }

    const Step step = m_steps.at(m_index);
    emit stepStarted(step.label);
    emit logLine(QStringLiteral("adb %1").arg(step.args.join(QLatin1Char(' '))));
    if (!m_adb->run(step.args)) {
        m_running = false;
        emit finished(false, tr("could not run adb"));
    }
}

void LaunchSequence::onAdbFinished(bool success, int exitCode)
{
    if (!m_running)
        return;

    if (!success) {
        m_running = false;
        emit finished(false, tr("%1 failed (exit %2)")
                                 .arg(m_steps.value(m_index).label)
                                 .arg(exitCode));
        return;
    }

    ++m_index;
    runNext();
}
