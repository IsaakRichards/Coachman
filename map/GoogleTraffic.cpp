// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GoogleTraffic.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace {
// The honest identifier for fetching Vela's calibration from its repo (never the
// browser user-agent, which is only for the Google request itself).
const char kCalibrationUrl[] = "https://raw.githubusercontent.com/PimpinPumpkin/Vela/main/calibration.json";
const char kCalibrationUa[] = "Coachman (+https://github.com/IsaakRichards/Coachman)";
const char kMapsReferer[] = "https://www.google.com/maps/";

QJsonValue at(const QJsonValue &v, int i)
{
    const QJsonArray a = v.toArray();
    return i >= 0 && i < a.size() ? a.at(i) : QJsonValue();
}
} // namespace

// Compiled defaults: Vela's calibration.json as of version 32 (Chrome 160). These let
// traffic work out of the box; refreshCalibration() replaces them with anything newer
// Vela has published, so a later Google change is picked up without a Coachman build.
GoogleTraffic::Calibration GoogleTraffic::defaults()
{
    GoogleTraffic::Calibration c;
    c.version = 32;
    c.directionsEndpoint = QStringLiteral("https://www.google.com/maps/preview/directions?authuser=0&hl=en&gl=us");
    c.directionsPb = QStringLiteral(
        "!1m4!3m2!3d{OLAT}!4d{OLNG}!6e2!1m4!3m2!3d{DLAT}!4d{DLNG}!6e2"
        "!3m12!1m3!1d24960.741896132306!2d-121.7527808!3d38.554674999999996!2m3!1f0.0!2f0.0!3f0.0"
        "!3m2!1i1024!2i768!4f13.1!6m56!1m5!18b1!30b1!31m1!1b1!34e1!2m4!5m1!6e2!20e3!39b1!6m27!32i1"
        "!49b1!63m0!66b1!85b1!114b1!149b1!206b1!209b1!212b1!216b1!222b1!223b1!232b1!234b1!235b1"
        "!244b1!246b1!250b1!253b1!260b1!266b1!270b1!273b1!279b1!281b1!291m0!10b1!12b1!13b1!14b1"
        "!16b1!17m1!3e1!20m5!1e{MODE}!2e3!5e2!6b1!14b1!46m1!1b0!96b1!99b1!15i10142!20m28!1m6!1m2"
        "!1i0!2i0!2m2!1i530!2i768!1m6!1m2!1i974!2i0!2m2!1i1024!2i768!1m6!1m2!1i0!2i0!2m2!1i1024"
        "!2i20!1m6!1m2!1i0!2i748!2m2!1i1024!2i768!27b1!40i783!47m2!8b1!10e2");
    c.sessionWarmUrl = QStringLiteral("https://www.google.com/maps?hl=en&gl=us");
    c.userAgent = QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                                 "(KHTML, like Gecko) Chrome/160.0.0.0 Safari/537.36");
    c.secChUa = QStringLiteral("\"Chromium\";v=\"160\", \"Google Chrome\";v=\"160\", \"Not)A;Brand\";v=\"99\"");
    return c;
}

GoogleTraffic::GoogleTraffic(QObject *parent)
    : QObject(parent), m_net(new QNetworkAccessManager(this)), m_cal(defaults())
{
}

QNetworkAccessManager *GoogleTraffic::newGoogleSession()
{
    auto *net = new QNetworkAccessManager(this);
    // Seed a consent cookie so a logged-out request is less likely to hit the EU
    // consent wall. Best effort; the warm GET may set the real cookies anyway.
    QNetworkCookie consent("CONSENT", "YES+");
    consent.setDomain(QStringLiteral(".google.com"));
    consent.setPath(QStringLiteral("/"));
    net->cookieJar()->insertCookie(consent);
    return net;
}

QNetworkReply *GoogleTraffic::get(QNetworkAccessManager *net, const QString &url, bool navigation)
{
    QNetworkRequest req((QUrl(url)));
    req.setRawHeader("User-Agent", m_cal.userAgent.toUtf8());
    req.setRawHeader("Accept-Language", "en-US,en;q=0.9");
    req.setRawHeader("Sec-CH-UA", m_cal.secChUa.toUtf8());
    req.setRawHeader("Sec-CH-UA-Mobile", "?0");
    req.setRawHeader("Sec-CH-UA-Platform", "\"Windows\"");
    if (navigation) {
        req.setRawHeader("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
        req.setRawHeader("Sec-Fetch-Dest", "document");
        req.setRawHeader("Sec-Fetch-Mode", "navigate");
        req.setRawHeader("Sec-Fetch-Site", "none");
    } else {
        req.setRawHeader("Accept", "*/*");
        req.setRawHeader("Sec-Fetch-Dest", "empty");
        req.setRawHeader("Sec-Fetch-Mode", "cors");
        req.setRawHeader("Sec-Fetch-Site", "same-origin");
        req.setRawHeader("Referer", kMapsReferer);
    }
    QNetworkReply *reply = net->get(req);
    QTimer::singleShot(20000, reply, &QNetworkReply::abort);
    return reply;
}

void GoogleTraffic::warm(QNetworkAccessManager *net, const std::function<void()> &then)
{
    QNetworkReply *reply = get(net, m_cal.sessionWarmUrl, true);
    connect(reply, &QNetworkReply::finished, this, [reply, then] {
        reply->deleteLater();
        then(); // even on error: we tried, the cookies we have are what we have
    });
}

void GoogleTraffic::factorFor(const LatLon &origin, const LatLon &dest,
                             const std::function<void(double, const QVector<Jam> &)> &done)
{
    if (!origin.valid() || !dest.valid()) {
        done(0, {});
        return;
    }
    const int id = ++m_request;
    QNetworkAccessManager *net = newGoogleSession(); // a fresh session for this one request
    auto ask = [this, net, origin, dest, id, done] {
        if (id != m_request) {
            net->deleteLater();
            return; // superseded by a newer call
        }
        QString pb = m_cal.directionsPb;
        pb.replace(QStringLiteral("{OLAT}"), QString::number(origin.lat, 'f', 7));
        pb.replace(QStringLiteral("{OLNG}"), QString::number(origin.lon, 'f', 7));
        pb.replace(QStringLiteral("{DLAT}"), QString::number(dest.lat, 'f', 7));
        pb.replace(QStringLiteral("{DLNG}"), QString::number(dest.lon, 'f', 7));
        pb.replace(QStringLiteral("{MODE}"), QStringLiteral("0")); // drive
        const QString url = m_cal.directionsEndpoint + QStringLiteral("&pb=")
            + QString::fromLatin1(QUrl::toPercentEncoding(pb));
        QNetworkReply *reply = get(net, url, false);
        connect(reply, &QNetworkReply::finished, this, [this, net, reply, id, done] {
            reply->deleteLater();
            net->deleteLater(); // done with this session, whatever happened
            if (id != m_request)
                return;
            const QByteArray body = reply->readAll();
            if (reply->error() != QNetworkReply::NoError) {
                emit logLine(QStringLiteral("Traffic: no answer from Google: ") + reply->errorString());
                done(0, {});
                return;
            }
            QVector<Jam> jams;
            double typical = 0, traffic = 0;
            const double factor = parse(body, jams, &typical, &traffic);
            if (factor <= 0) {
                // Likely a consent page or a changed format: log a short head to calibrate.
                emit logLine(QStringLiteral("Traffic: could not read Google's answer (%1 bytes): %2")
                                 .arg(body.size())
                                 .arg(QString::fromUtf8(body.left(160)).simplified()));
            } else {
                // Raw seconds too, so an implausible factor is easy to spot in the log.
                emit logLine(QStringLiteral("Traffic: factor %1 (free-flow %2 s, in-traffic %3 s), %4 jams")
                                 .arg(factor, 0, 'f', 2)
                                 .arg(qRound(typical))
                                 .arg(qRound(traffic))
                                 .arg(jams.size()));
            }
            done(factor, jams);
        });
    };
    warm(net, ask); // always warm first: a fresh session has no Google cookies yet
}

double GoogleTraffic::parse(const QByteArray &body, QVector<Jam> &jams,
                            double *typicalSec, double *trafficSec) const
{
    int i = 0; // the reply starts with )]}' then the JSON
    while (i < body.size() && body.at(i) != '[' && body.at(i) != '{')
        ++i;
    const QJsonDocument doc = QJsonDocument::fromJson(body.mid(i));
    if (!doc.isArray())
        return 0;
    const QJsonValue route = at(at(at(doc.array(), 0), 1), 0); // root[0][1][0] = first route
    const QJsonValue summary = at(route, 0);                   // route[0]
    const double typical = at(at(summary, 3), 0).toDouble(-1); // [3][0], free-flow seconds
    if (typical <= 0)
        return 0;
    if (typicalSec)
        *typicalSec = typical;
    // Congested stretches: route[3][5][0], each [level, startMetres, lengthMetres].
    for (const QJsonValue &s : at(at(at(route, 3), 5), 0).toArray()) {
        const int level = at(s, 0).toInt(0);
        const double start = at(s, 1).toDouble(-1), length = at(s, 2).toDouble(-1);
        if (level >= 1 && start >= 0 && length > 0)
            jams.append({start, length, level});
    }
    const double traffic = at(at(at(summary, 10), 0), 0).toDouble(-1); // [10][0][0], in-traffic seconds
    if (traffic <= 0)
        return 1.0; // Google gave no live figure (e.g. off-peak): leave the time unchanged
    if (trafficSec)
        *trafficSec = traffic;
    return qBound(0.5, traffic / typical, 4.0);
}

void GoogleTraffic::refreshCalibration()
{
    QNetworkRequest req((QUrl(QString::fromLatin1(kCalibrationUrl))));
    req.setRawHeader("User-Agent", kCalibrationUa);
    QNetworkReply *reply = m_net->get(req);
    QTimer::singleShot(20000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return; // keep the compiled defaults
        const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
        const int version = o.value(QStringLiteral("version")).toInt();
        if (version <= m_cal.version)
            return;
        // Only adopt a bundle that still points at google.com (the request host).
        const QString endpoint = o.value(QStringLiteral("directionsEndpoint")).toString();
        const QString pb = o.value(QStringLiteral("directionsPb")).toString();
        if (!endpoint.contains(QStringLiteral("google.com")) || !pb.contains(QStringLiteral("{OLAT}")))
            return;
        m_cal.version = version;
        m_cal.directionsEndpoint = endpoint;
        m_cal.directionsPb = pb;
        const auto str = [&o](const char *k, const QString &fallback) {
            const QString v = o.value(QString::fromLatin1(k)).toString();
            return v.isEmpty() ? fallback : v;
        };
        m_cal.sessionWarmUrl = str("sessionWarmUrl", m_cal.sessionWarmUrl);
        m_cal.userAgent = str("userAgent", m_cal.userAgent);
        m_cal.secChUa = str("secChUa", m_cal.secChUa);
        emit logLine(QStringLiteral("Traffic: calibration updated to version %1").arg(version));
    });
}
