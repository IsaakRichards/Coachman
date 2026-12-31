// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Follows and controls the phone's music apps over MPRIS (session D-Bus).
// Sailfish's Android AppSupport offers Android players there too, each as
// org.mpris.MediaPlayer2.AppSupport.<package>.
// Picks the one that is playing; among equals the preferred Android app, then the
// last one that played. If none runs, play starts the preferred app.
#pragma once

#include "AndroidApp.h"
#include "CarScreen.h" // NowPlaying

#include <QDBusConnection>
#include <QDBusContext>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QVariantMap>

class QNetworkAccessManager;
class QTimer;

class MediaPlayer : public QObject, protected QDBusContext
{
    Q_OBJECT
public:
    MediaPlayer(const QDBusConnection &bus, QNetworkAccessManager *net, const QString &preferredPackage,
                QObject *parent = nullptr);
    void setLauncherDirs(const QStringList &dirs); // for the tests

    const NowPlaying &nowPlaying() const { return m_shown; }

public slots:
    void playPause();
    bool pause(); // false if nothing was playing
    void play();
    void next();
    void previous();
    void seek(qint64 ms); // jump to an absolute position in the current track
    void refreshPosition(); // MPRIS does not announce it
    void findPreferred();   // it may have been installed since

signals:
    void changed(const NowPlaying &np);
    void artChanged(const QImage &art); // null while there is none
    void logLine(const QString &line);

private slots:
    void onOwnerChanged(const QString &name, const QString &before, const QString &after);
    void onPropertiesChanged(const QString &interface, const QVariantMap &changed, const QStringList &gone);
    void onSeeked(qlonglong positionUs);

private:
    struct Player
    {
        QString owner;
        QString identity;
        QVariantMap props;    // org.mpris.MediaPlayer2.Player
        qint64 positionMs = -1;
        qint64 lastPlayed = 0; // for choosing one; larger is later
    };

    void add(const QString &service, const QString &owner);
    void remove(const QString &service);
    void fetch(const QString &service);
    void apply(const QString &service, const QVariantMap &props);
    QStringList servicesOfSender() const;
    void choose();
    void publish();
    void loadArt(const QString &url, const QString &title);
    void loadArtFile(const QString &path, int tries);
    void open();
    void playIfOpened();
    void call(const QString &method);

    QDBusConnection m_bus;
    QNetworkAccessManager *m_net;
    QHash<QString, Player> m_players;
    QString m_current;
    NowPlaying m_shown;
    QString m_artUrl;
    QString m_artTitle;
    int m_artRequest = 0;
    QString m_package;
    QStringList m_launcherDirs = AndroidApp::launcherDirs();
    AndroidApp m_preferred;
    bool m_opening = false; // started from the car; play as soon as it is there
    QElapsedTimer m_openedAt;
    qint64 m_order = 0;
    QTimer *m_posPoll = nullptr; // re-reads Position while playing (players rarely announce it)
};
