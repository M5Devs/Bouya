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

#ifndef BOUYA_LAUNCHSEQUENCE_H
#define BOUYA_LAUNCHSEQUENCE_H

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include "app/LaunchOptions.h"

class AdbClient;

/**
 * Installs and starts an APK inside a booted guest.
 *
 * ``bouya --run game.apk`` has to wait for Android to finish booting, install
 * the package with runtime permissions granted, push the OBB next to it and
 * start the launcher activity.  Each step is an adb command, run one at a time
 * because adb itself serialises them.
 *
 * The command plan is built by a static function so the whole sequence can be
 * asserted in a test without a device or an adb binary.
 */
class LaunchSequence : public QObject
{
    Q_OBJECT

public:
    struct Step
    {
        QString label;      ///< Shown in the log.
        QStringList args;   ///< adb arguments (no program name).
    };

    explicit LaunchSequence(AdbClient *adb, QObject *parent = nullptr);

    /**
     * Build the plan.  *obbFiles* are the host paths to push; they land in
     * ``/sdcard/Android/obb/<package>/``.
     */
    static QList<Step> plan(const QString &apkPath, const QString &packageName,
                            const QStringList &obbFiles);

    /** OBB files named by *obbPath*: the file itself, or a directory's files. */
    static QStringList obbFiles(const QString &obbPath);

    /** Remote directory OBB files belong in for *packageName*. */
    static QString obbRemoteDirectory(const QString &packageName);

    /** ``monkey -p <pkg> -c android.intent.category.LAUNCHER 1``. */
    static QStringList monkeyArguments(const QString &packageName);

    /** Resolve the package (from the APK when the options do not name one). */
    bool prepare(const LaunchOptions &options, QString *error = nullptr);

    QString packageName() const { return m_package; }
    bool isRunning() const { return m_running; }

    /** Begin running the plan; requires a prepared package. */
    bool start();

signals:
    void stepStarted(const QString &label);
    void logLine(const QString &line);
    void finished(bool success, const QString &message);

private:
    void runNext();
    void onAdbFinished(bool success, int exitCode);

    AdbClient *m_adb = nullptr;
    QString m_package;
    QList<Step> m_steps;
    int m_index = 0;
    bool m_running = false;
};

#endif // BOUYA_LAUNCHSEQUENCE_H
