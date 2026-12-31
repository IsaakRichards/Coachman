// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Cameras.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTimer>
#include <QUrl>

namespace {
const char kEndpoint[] = "https://overpass-api.de/api/interpreter";
constexpr double kRadius = 6000;    // metres fetched around the driver
constexpr double kRefetch = 3000;   // refetch once they are this far from the loaded centre

int limitFromTag(const QString &maxspeed)
{
    if (maxspeed.isEmpty())
        return 0;
    int n = 0;
    for (QChar c : maxspeed) {
        if (c.isDigit())
            n = n * 10 + c.digitValue();
        else if (n > 0)
            break;
    }
    if (n > 0 && maxspeed.contains(QStringLiteral("mph")))
        n = qRound(n * 1.60934); // store everything in km/h
    return n;
}
} // namespace

Cameras::Cameras(QNetworkAccessManager *net, QObject *parent)
    : QObject(parent), m_net(net)
{
}

void Cameras::clear()
{
    m_cams.clear();
    m_haveCenter = false;
    emit changed();
}

void Cameras::ensureAround(const LatLon &here)
{
    if (!here.valid() || m_fetching)
        return;
    if (!m_haveCenter || distanceMetres(here, m_center) > kRefetch)
        fetch(here);
}

void Cameras::fetch(const LatLon &center)
{
    m_fetching = true;
    const QString ll = QStringLiteral("%1,%2").arg(center.lat, 0, 'f', 6).arg(center.lon, 0, 'f', 6);
    const QString around = QStringLiteral("(around:%1,%2)").arg(int(kRadius)).arg(ll);
    const QString query = QStringLiteral("[out:json][timeout:25];(node[\"highway\"=\"speed_camera\"]%1;"
                                         "nwr[\"enforcement\"]%1;);out tags center;")
                              .arg(around);

    QNetworkRequest req((QUrl(QString::fromLatin1(kEndpoint))));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    req.setRawHeader("User-Agent", "Coachman (+https://github.com/IsaakRichards/Coachman)");
    QNetworkReply *reply = m_net->post(req, QByteArray("data=") + QUrl::toPercentEncoding(query));
    QTimer::singleShot(30000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, reply, center] {
        reply->deleteLater();
        m_fetching = false;
        if (reply->error() != QNetworkReply::NoError) {
            emit logLine(QStringLiteral("Cameras: Overpass unreachable: ") + reply->errorString());
            return;
        }
        const QJsonArray elements = QJsonDocument::fromJson(reply->readAll()).object()
                                        .value(QStringLiteral("elements")).toArray();
        QVector<Cam> cams;
        QSet<QString> seen; // dedupe devices and their enforcement relation
        for (const QJsonValue &v : elements) {
            const QJsonObject e = v.toObject();
            double lat, lon;
            if (e.contains(QStringLiteral("lat"))) {
                lat = e.value(QStringLiteral("lat")).toDouble();
                lon = e.value(QStringLiteral("lon")).toDouble();
            } else {
                const QJsonObject c = e.value(QStringLiteral("center")).toObject();
                if (c.isEmpty())
                    continue;
                lat = c.value(QStringLiteral("lat")).toDouble();
                lon = c.value(QStringLiteral("lon")).toDouble();
            }
            const QString key = QStringLiteral("%1,%2").arg(lat, 0, 'f', 5).arg(lon, 0, 'f', 5);
            if (seen.contains(key))
                continue;
            seen.insert(key);
            const QJsonObject tags = e.value(QStringLiteral("tags")).toObject();
            const QString enf = tags.value(QStringLiteral("enforcement")).toString();
            Cam cam;
            cam.pos = {lat, lon};
            cam.type = enf == QLatin1String("traffic_signals") ? 2
                       : enf == QLatin1String("average_speed")  ? 3
                                                                : 1;
            cam.limitKmh = limitFromTag(tags.value(QStringLiteral("maxspeed")).toString());
            cams.append(cam);
        }
        m_cams = cams;
        m_center = center;
        m_haveCenter = true;
        emit logLine(QStringLiteral("Cameras: %1 around").arg(cams.size()));
        emit changed();
    });
}
