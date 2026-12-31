// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "MediaPlayer.h"

#include <QBuffer>
#include <QDBusArgument>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QFile>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace {
const QString kPrefix = QStringLiteral("org.mpris.MediaPlayer2.");
const QString kPath = QStringLiteral("/org/mpris/MediaPlayer2");
const QString kRootIf = QStringLiteral("org.mpris.MediaPlayer2");
const QString kPlayerIf = QStringLiteral("org.mpris.MediaPlayer2.Player");
const QString kPropsIf = QStringLiteral("org.freedesktop.DBus.Properties");
const QString kAndroid = QStringLiteral("AppSupport.");
constexpr int kOpenMs = 60000; // AppSupport itself may have to start first
constexpr qint64 kMaxArtBytes = 8 * 1024 * 1024;

QVariantMap toMap(const QVariant &v)
{
    if (v.userType() == qMetaTypeId<QDBusArgument>()) {
        QVariantMap map;
        v.value<QDBusArgument>() >> map;
        return map;
    }
    return v.toMap();
}

QString toText(const QVariant &v) // a string or a list of them
{
    if (v.userType() == qMetaTypeId<QDBusArgument>()) {
        QStringList list;
        v.value<QDBusArgument>() >> list;
        return list.join(QStringLiteral(", "));
    }
    return v.type() == QVariant::StringList ? v.toStringList().join(QStringLiteral(", ")) : v.toString();
}

// Reads the picture no larger than the car can use.
QImage readArt(QIODevice *device)
{
    QImageReader reader(device);
    const QSize size = reader.size();
    if (size.width() > 600 || size.height() > 600)
        reader.setScaledSize(size.scaled(600, 600, Qt::KeepAspectRatio));
    return reader.read();
}
} // namespace

MediaPlayer::MediaPlayer(const QDBusConnection &bus, QNetworkAccessManager *net, const QString &preferredPackage,
                         QObject *parent)
    : QObject(parent), m_bus(bus), m_net(net), m_package(preferredPackage)
{
    // Many players report Position on request but never announce it (no Seeked, no property
    // change) while a track plays, so the car's time counter would sit still. Re-read it on a
    // timer whenever something is playing; the car screen interpolates between the readings.
    m_posPoll = new QTimer(this);
    m_posPoll->setInterval(3000);
    connect(m_posPoll, &QTimer::timeout, this, &MediaPlayer::refreshPosition);
    findPreferred();
    m_bus.connect(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                  QStringLiteral("org.freedesktop.DBus"), QStringLiteral("NameOwnerChanged"), this,
                  SLOT(onOwnerChanged(QString, QString, QString)));
    // Without a service name, these match every player; servicesOfSender() tells which.
    m_bus.connect(QString(), kPath, kPropsIf, QStringLiteral("PropertiesChanged"), this,
                  SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
    m_bus.connect(QString(), kPath, kPlayerIf, QStringLiteral("Seeked"), this, SLOT(onSeeked(qlonglong)));

    if (!m_bus.isConnected())
        return;
    const QStringList names = m_bus.interface()->registeredServiceNames();
    for (const QString &name : names)
        if (name.startsWith(kPrefix))
            add(name, m_bus.interface()->serviceOwner(name));
}

void MediaPlayer::setLauncherDirs(const QStringList &dirs)
{
    m_launcherDirs = dirs;
    findPreferred();
}

void MediaPlayer::findPreferred()
{
    m_preferred = AndroidApp::find(m_package, m_launcherDirs);
    publish();
}

void MediaPlayer::onOwnerChanged(const QString &name, const QString &, const QString &after)
{
    if (!name.startsWith(kPrefix))
        return;
    remove(name);
    if (!after.isEmpty())
        add(name, after);
}

void MediaPlayer::add(const QString &service, const QString &owner)
{
    Player p;
    p.owner = owner;
    p.identity = service.mid(kPrefix.size());
    if (p.identity.startsWith(kAndroid)) {
        const AndroidApp app = AndroidApp::find(p.identity.mid(kAndroid.size()), m_launcherDirs);
        p.identity = app.name.isEmpty() ? p.identity.mid(kAndroid.size()) : app.name;
    }
    m_players.insert(service, p);
    if (service.startsWith(kPrefix + kAndroid)) { // named by its launcher, as on the phone
        fetch(service);
        return;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(service, kPath, kPropsIf, QStringLiteral("Get"));
    msg << kRootIf << QStringLiteral("Identity");
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(msg, 5000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, service](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QDBusVariant> r = *w;
        if (r.isError() || !m_players.contains(service) || r.value().variant().toString().isEmpty())
            return;
        m_players[service].identity = r.value().variant().toString();
        publish();
    });
    fetch(service);
}

void MediaPlayer::remove(const QString &service)
{
    if (m_players.remove(service))
        choose();
}

void MediaPlayer::fetch(const QString &service)
{
    QDBusMessage msg = QDBusMessage::createMethodCall(service, kPath, kPropsIf, QStringLiteral("GetAll"));
    msg << kPlayerIf;
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(msg, 5000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, service](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QVariantMap> r = *w;
        if (r.isError())
            emit logLine(QStringLiteral("Music: %1 does not answer: %2").arg(service, r.error().message()));
        else
            apply(service, r.value());
    });
}

QStringList MediaPlayer::servicesOfSender() const
{
    const QString owner = message().service();
    QStringList out;
    for (auto it = m_players.constBegin(); it != m_players.constEnd(); ++it)
        if (it->owner == owner)
            out.append(it.key());
    return out;
}

void MediaPlayer::onPropertiesChanged(const QString &interface, const QVariantMap &changed, const QStringList &gone)
{
    const QStringList services = servicesOfSender();
    if (interface != kPlayerIf)
        return;
    // One program may speak for several players (Android ones, say): ask each what is new.
    // Do the same for properties said to have changed without the new value.
    if (services.size() > 1 || !gone.isEmpty())
        for (const QString &s : services)
            fetch(s);
    if (services.size() == 1)
        apply(services.first(), changed);
}

void MediaPlayer::onSeeked(qlonglong positionUs)
{
    const QStringList services = servicesOfSender();
    if (services.size() != 1) {
        refreshPosition();
        return;
    }
    m_players[services.first()].positionMs = positionUs / 1000;
    publish();
}

void MediaPlayer::apply(const QString &service, const QVariantMap &changed)
{
    const auto it = m_players.find(service);
    if (it == m_players.end())
        return;
    const QString before = toMap(it->props.value(QStringLiteral("Metadata"))).value(QStringLiteral("xesam:title")).toString();
    const bool wasPlaying = it->props.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing");
    for (auto c = changed.constBegin(); c != changed.constEnd(); ++c) {
        // Converted once: reading a QDBusArgument uses it up.
        it->props.insert(c.key(), c.key() == QLatin1String("Metadata") ? QVariant(toMap(c.value())) : c.value());
    }
    const QVariantMap meta = it->props.value(QStringLiteral("Metadata")).toMap();
    if (meta.value(QStringLiteral("xesam:title")).toString() != before)
        it->positionMs = -1;
    const bool playing = it->props.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing");
    if (playing && !wasPlaying)
        it->lastPlayed = ++m_order;
    choose();
    if (service == m_current)
        refreshPosition();
    playIfOpened();
}

void MediaPlayer::choose()
{
    const QString preferred = kPrefix + kAndroid + m_package;
    QString best;
    bool bestPlaying = false;
    qint64 bestOrder = -1;
    for (auto it = m_players.constBegin(); it != m_players.constEnd(); ++it) {
        const bool playing = it->props.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing");
        const qint64 order = it.key() == preferred ? m_order + 1 : it->lastPlayed;
        if (best.isEmpty() || (playing && !bestPlaying) || (playing == bestPlaying && order > bestOrder)) {
            best = it.key();
            bestPlaying = playing;
            bestOrder = order;
        }
    }
    if (best != m_current) {
        m_current = best;
        emit logLine(best.isEmpty() ? QStringLiteral("Music: no player running")
                                    : QStringLiteral("Music: following %1").arg(m_players[best].identity));
        refreshPosition();
    }
    publish();
}

void MediaPlayer::publish()
{
    NowPlaying np;
    QString artUrl;
    np.player = m_preferred.name;
    np.canOpen = m_preferred.installed();
    np.opening = m_opening;
    const auto it = m_players.constFind(m_current);
    if (it != m_players.constEnd()) {
        const QVariantMap meta = it->props.value(QStringLiteral("Metadata")).toMap();
        np.available = true;
        np.playing = it->props.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing");
        np.canNext = it->props.value(QStringLiteral("CanGoNext"), true).toBool();
        np.canPrevious = it->props.value(QStringLiteral("CanGoPrevious"), true).toBool();
        np.canSeek = it->props.value(QStringLiteral("CanSeek"), true).toBool();
        np.player = it->identity;
        np.title = toText(meta.value(QStringLiteral("xesam:title")));
        np.artist = toText(meta.value(QStringLiteral("xesam:artist")));
        if (np.artist.isEmpty())
            np.artist = toText(meta.value(QStringLiteral("xesam:albumArtist")));
        np.album = toText(meta.value(QStringLiteral("xesam:album")));
        np.lengthMs = qMax<qint64>(0, meta.value(QStringLiteral("mpris:length")).toLongLong() / 1000);
        np.positionMs = it->positionMs;
        artUrl = meta.value(QStringLiteral("mpris:artUrl")).toString();
    }
    if (np != m_shown) {
        m_shown = np;
        emit changed(np);
    }
    // Keep the position fresh only while a track is actually playing.
    if (m_posPoll) {
        if (np.available && np.playing) {
            if (!m_posPoll->isActive())
                m_posPoll->start();
        } else {
            m_posPoll->stop();
        }
    }
    loadArt(artUrl, np.title);
}

void MediaPlayer::refreshPosition()
{
    if (m_current.isEmpty())
        return;
    const QString service = m_current;
    QDBusMessage msg = QDBusMessage::createMethodCall(service, kPath, kPropsIf, QStringLiteral("Get"));
    msg << kPlayerIf << QStringLiteral("Position");
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(msg, 3000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, service](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QDBusVariant> r = *w;
        const auto it = m_players.find(service);
        if (r.isError() || it == m_players.end())
            return;
        const qint64 ms = r.value().variant().toLongLong() / 1000;
        // Some players leave it at 0 all the time: then it is unknown.
        it->positionMs = ms > 0 ? ms : -1;
        publish();
    });
}

void MediaPlayer::seek(qint64 ms)
{
    const auto it = m_players.find(m_current);
    if (m_current.isEmpty() || it == m_players.end() || ms < 0)
        return;
    const qlonglong us = qlonglong(ms) * 1000;
    const QVariant tid = it->props.value(QStringLiteral("Metadata")).toMap().value(QStringLiteral("mpris:trackid"));
    const QString track = tid.canConvert<QDBusObjectPath>() ? tid.value<QDBusObjectPath>().path() : tid.toString();
    if (!track.isEmpty() && track != QLatin1String("/org/mpris/MediaPlayer2/TrackList/NoTrack")) {
        // Absolute: the reliable way to land where the finger let go.
        QDBusMessage m = QDBusMessage::createMethodCall(m_current, kPath, kPlayerIf, QStringLiteral("SetPosition"));
        m << QVariant::fromValue(QDBusObjectPath(track)) << us;
        m_bus.asyncCall(m);
    } else {
        // No track id: seek relative to where we think we are.
        const qint64 cur = it->positionMs >= 0 ? it->positionMs : 0;
        QDBusMessage m = QDBusMessage::createMethodCall(m_current, kPath, kPlayerIf, QStringLiteral("Seek"));
        m << qlonglong(ms - cur) * 1000;
        m_bus.asyncCall(m);
    }
    it->positionMs = ms; // optimistic; the follow-up read confirms it
    publish();
    QTimer::singleShot(500, this, [this] { refreshPosition(); });
}

void MediaPlayer::loadArtFile(const QString &path, int tries)
{
    QFile file(path);
    const QImage art = file.open(QIODevice::ReadOnly) ? readArt(&file) : QImage();
    emit artChanged(art);
    if (tries <= 0)
        return;
    // The title may arrive before its picture is written, and the file name may stay the same.
    const int request = m_artRequest;
    QTimer::singleShot(1000, this, [this, path, tries, request] {
        if (request == m_artRequest)
            loadArtFile(path, tries - 1);
    });
}

void MediaPlayer::loadArt(const QString &url, const QString &title)
{
    const QUrl u(url);
    const bool local = u.isLocalFile() || url.startsWith(QLatin1Char('/'));
    if (url == m_artUrl && (!local || title == m_artTitle))
        return;
    m_artUrl = url;
    m_artTitle = title;
    ++m_artRequest;
    if (local) {
        loadArtFile(u.isLocalFile() ? u.toLocalFile() : url, 2);
        return;
    }
    emit artChanged(QImage());
    if (!m_net || (u.scheme() != QLatin1String("https") && u.scheme() != QLatin1String("http")))
        return;
    QNetworkRequest req(u);
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *reply = m_net->get(req);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > kMaxArtBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
        reply->deleteLater();
        if (url != m_artUrl || reply->error() != QNetworkReply::NoError)
            return; // another song by now, or no picture
        QByteArray data = reply->readAll();
        QBuffer buffer(&data);
        buffer.open(QIODevice::ReadOnly);
        const QImage art = readArt(&buffer);
        if (!art.isNull())
            emit artChanged(art);
    });
}

void MediaPlayer::call(const QString &method)
{
    if (m_current.isEmpty())
        return;
    auto *w = new QDBusPendingCallWatcher(
        m_bus.asyncCall(QDBusMessage::createMethodCall(m_current, kPath, kPlayerIf, method), 5000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, method](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (w->isError())
            emit logLine(QStringLiteral("Music: %1 failed: %2").arg(method, w->error().message()));
    });
}

void MediaPlayer::playPause()
{
    if (m_current.isEmpty())
        open();
    else
        call(m_shown.playing ? QStringLiteral("Pause") : QStringLiteral("Play"));
}

bool MediaPlayer::pause()
{
    if (m_current.isEmpty() || !m_shown.playing)
        return false;
    call(QStringLiteral("Pause"));
    return true;
}

void MediaPlayer::play()
{
    if (!m_shown.playing)
        call(QStringLiteral("Play"));
}

void MediaPlayer::open()
{
    if (m_opening)
        return;
    findPreferred();
    if (!m_preferred.installed()) {
        emit logLine(QStringLiteral("Music: %1 is not installed").arg(m_package));
        return;
    }
    emit logLine(QStringLiteral("Music: opening %1").arg(m_preferred.name));
    if (!m_preferred.start()) {
        emit logLine(QStringLiteral("Music: could not run ") + m_preferred.exec);
        return;
    }
    m_opening = true;
    m_openedAt.start();
    publish();
    QTimer::singleShot(kOpenMs, this, [this] {
        if (!m_opening || m_openedAt.elapsed() < kOpenMs - 1000)
            return;
        m_opening = false;
        emit logLine(QStringLiteral("Music: %1 has nothing to play yet; choose a song on the phone").arg(m_preferred.name));
        publish();
    });
}

void MediaPlayer::playIfOpened()
{
    if (!m_opening || m_current != kPrefix + kAndroid + m_package)
        return;
    m_opening = false;
    if (!m_shown.playing)
        call(QStringLiteral("Play"));
    publish();
}

void MediaPlayer::next()
{
    call(QStringLiteral("Next"));
}

void MediaPlayer::previous()
{
    call(QStringLiteral("Previous"));
}
