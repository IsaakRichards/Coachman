// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Speed / red-light / average-speed cameras from OpenStreetMap, fetched through Overpass.
// The map tiles do not carry them, so we query the area around the driver (keyless, free)
// and refetch only when they have moved well away from the last fetch. This is advisory and
// illegal to use while driving in some countries — off by default, the driver decides.
#pragma once

#include "Geo.h"

#include <QObject>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;

class Cameras : public QObject
{
    Q_OBJECT
public:
    struct Cam
    {
        LatLon pos;
        int type = 1;     // 1 fixed speed, 2 red-light, 3 average-speed section
        int limitKmh = 0; // the enforced limit if tagged, else 0
    };

    explicit Cameras(QNetworkAccessManager *net, QObject *parent = nullptr);

    const QVector<Cam> &all() const { return m_cams; }
    // Make sure the cameras around here are loaded; cheap to call on every fix. Refetches
    // once the driver has left the loaded area.
    void ensureAround(const LatLon &here);
    void clear(); // drop the loaded set (e.g. when the feature is switched off)

signals:
    void changed();
    void logLine(const QString &line);

private:
    void fetch(const LatLon &center);

    QNetworkAccessManager *m_net;
    QVector<Cam> m_cams;
    LatLon m_center;          // of the loaded set
    bool m_haveCenter = false;
    bool m_fetching = false;
};
