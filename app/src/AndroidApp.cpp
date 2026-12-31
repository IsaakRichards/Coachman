// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "AndroidApp.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>

QStringList AndroidApp::launcherDirs()
{
    return {QDir::homePath() + QStringLiteral("/.local/share/applications"), QStringLiteral("/usr/share/applications")};
}

AndroidApp AndroidApp::find(const QString &package, const QStringList &dirs)
{
    for (const QString &dir : dirs) {
        const QStringList files = QDir(dir).entryList({QStringLiteral("apkd_launcher_*.desktop")}, QDir::Files);
        for (const QString &file : files) {
            QFile f(dir + QLatin1Char('/') + file);
            if (!f.open(QIODevice::ReadOnly))
                continue;
            AndroidApp app;
            QString owner;
            bool entry = false;
            const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
            for (const QString &raw : lines) {
                const QString line = raw.trimmed();
                if (line.startsWith(QLatin1Char('[')))
                    entry = line == QLatin1String("[Desktop Entry]");
                const int eq = line.indexOf(QLatin1Char('='));
                if (!entry || eq < 0)
                    continue;
                const QString key = line.left(eq).trimmed(), value = line.mid(eq + 1).trimmed();
                if (key == QLatin1String("Exec"))
                    app.exec = value;
                else if (key == QLatin1String("Name"))
                    app.name = value;
                else if (key == QLatin1String("X-apkd-packageName"))
                    owner = value;
            }
            // Match the package the robust way: its X-apkd-packageName, or — since some
            // AppSupport versions omit that key — the package in the launcher's file name
            // (apkd_launcher_<package>-…) or in its Exec line.
            if (owner == package && app.installed()) {
                app.exec.remove(QRegularExpression(QStringLiteral("\\s%[a-zA-Z]\\b"))); // places for files to open
                return app;
            }
        }
    }
    return AndroidApp();
}

bool AndroidApp::start() const
{
    return installed() && QProcess::startDetached(exec);
}
