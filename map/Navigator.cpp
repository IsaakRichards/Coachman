// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Navigator.h"

#include "Cameras.h"
#include "GoogleTraffic.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QSet>
#include <QUrlQuery>

#include <algorithm>

namespace {
constexpr int kRecent = 8;
constexpr qint64 kRerouteMs = 10000; // the servers are shared: do not ask more often
constexpr int kPrefetchTiles = 500;

const char kRouter[] = "https://routing.openstreetmap.de/routed-car/route/v1/driving/";
const char kGeocoder[] = "https://photon.komoot.io/";
const char kGeocoder2[] = "https://nominatim.openstreetmap.org/search";
const char kLimits[] = "https://valhalla1.openstreetmap.de/trace_attributes";
const char kTollFreeRouter[] = "https://valhalla1.openstreetmap.de/route"; // Valhalla, for avoiding tolls
constexpr double kLimitsMetres = 40000; // asked for at a time

// A Valhalla /route request that avoids tolls, asking for OSRM-format output so the
// same Route::fromOsrm parser reads it.
QByteArray valhallaTollFreeBody(const QVector<LatLon> &points, int alternates)
{
    QJsonArray locations;
    for (const LatLon &p : points)
        locations.append(QJsonObject{{QStringLiteral("lat"), p.lat}, {QStringLiteral("lon"), p.lon}});
    QJsonObject body{
        {QStringLiteral("locations"), locations},
        {QStringLiteral("costing"), QStringLiteral("auto")},
        {QStringLiteral("costing_options"),
         QJsonObject{{QStringLiteral("auto"), QJsonObject{{QStringLiteral("use_tolls"), 0}}}}},
        {QStringLiteral("format"), QStringLiteral("osrm")}};
    if (alternates > 0)
        body.insert(QStringLiteral("alternates"), alternates);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}
constexpr double kNearRoute = 2500;     // metres off the route still count as along it

QNetworkRequest request(const QUrl &url)
{
    QNetworkRequest r(url);
    r.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("Coachman/0.1 (Sailfish OS; +https://github.com/IsaakRichards/Coachman)"));
    return r;
}

bool usesMiles()
{
    return QLocale::system().measurementSystem() != QLocale::MetricSystem;
}

bool samePlace(const QVariantMap &a, const QVariantMap &b)
{
    return a.value(QStringLiteral("name")) == b.value(QStringLiteral("name"))
           && qAbs(a.value(QStringLiteral("lat")).toDouble() - b.value(QStringLiteral("lat")).toDouble()) < 1e-4
           && qAbs(a.value(QStringLiteral("lon")).toDouble() - b.value(QStringLiteral("lon")).toDouble()) < 1e-4;
}

LatLon placeAt(const QVariantMap &place)
{
    LatLon p;
    p.lat = place.value(QStringLiteral("lat")).toDouble();
    p.lon = place.value(QStringLiteral("lon")).toDouble();
    return p;
}

// Delay from the congested stretches Google marks along the whole route, so jams hours
// ahead count too (the summary figure leans on conditions near the start). Each jam's
// free-flow time is stretched by how slow it is: light ~1.3x, medium ~2x, heavy ~3.3x.
// Initial bearing from a to b, in degrees (0 = north, clockwise).
double bearingDeg(const LatLon &a, const LatLon &b)
{
    const double lat1 = radians(a.lat), lat2 = radians(b.lat), dLon = radians(b.lon - a.lon);
    const double y = std::sin(dLon) * std::cos(lat2);
    const double x = std::cos(lat1) * std::sin(lat2) - std::sin(lat1) * std::cos(lat2) * std::cos(dLon);
    const double deg = std::atan2(y, x) * 180.0 / M_PI;
    return deg < 0 ? deg + 360 : deg;
}

double jamDelaySeconds(const QVector<GoogleTraffic::Jam> &jams, double metres, double seconds)
{
    if (metres <= 0 || seconds <= 0)
        return 0;
    const double freeFlowSpeed = metres / seconds; // m/s over the whole route
    double extra = 0;
    for (const GoogleTraffic::Jam &j : jams) {
        const double slower = j.level >= 3 ? 2.3 : j.level == 2 ? 1.0 : 0.33; // added fraction of time
        extra += (j.length / freeFlowSpeed) * slower;
    }
    return extra;
}

QString minutesText(double seconds)
{
    const int minutes = qMax(1, qRound(seconds / 60));
    return minutes < 60 ? Navigator::tr("%1 min").arg(minutes)
                        : Navigator::tr("%1 h %2").arg(minutes / 60).arg(minutes % 60, 2, 10, QLatin1Char('0'));
}

QString timeOfDay(const QDateTime &t)
{
    const QLocale locale = QLocale::system();
    QString format = locale.timeFormat(QLocale::ShortFormat);
    format.remove(QStringLiteral(":ss"));
    return locale.toString(t.time(), format);
}
} // namespace

Navigator::Navigator(const QString &tileDir, QNetworkAccessManager *net, QSettings *settings, QObject *parent)
    : QObject(parent), m_net(net), m_settings(settings), m_tiles(tileDir, net), m_map(&m_tiles, &m_follower),
      m_demoTimer(new QTimer(this))
{
    connect(&m_tiles, &TileStore::logLine, this, &Navigator::logLine);
    m_demoTimer->setInterval(1000);
    connect(m_demoTimer, &QTimer::timeout, this, &Navigator::demoStep);
    LatLon last;
    last.lat = m_settings->value(QStringLiteral("map/lat")).toDouble();
    last.lon = m_settings->value(QStringLiteral("map/lon")).toDouble();
    m_pos = last; // enough to search nearby
    m_map.setStart(last);
    updateColours();
    auto *sun = new QTimer(this);
    connect(sun, &QTimer::timeout, this, &Navigator::updateColours);
    sun->start(60000);
    m_traffic = new GoogleTraffic(this);
    connect(m_traffic, &GoogleTraffic::logLine, this, &Navigator::logLine);
    if (traffic())
        m_traffic->refreshCalibration();

    m_cameras = new Cameras(net, this);
    connect(m_cameras, &Cameras::logLine, this, &Navigator::logLine);
    connect(m_cameras, &Cameras::changed, this, &Navigator::changed); // repaint when the set loads
}

QString Navigator::distanceText(double metres, bool miles)
{
    if (miles) {
        const double feet = metres * 3.28084;
        if (feet < 1000)
            return tr("%1 ft").arg(qRound(feet / 50) * 50);
        const double mi = metres / 1609.344;
        return tr("%1 mi").arg(mi, 0, 'f', mi < 10 ? 1 : 0);
    }
    if (metres < 1000)
        return tr("%1 m").arg(metres < 100 ? qRound(metres / 10) * 10 : qRound(metres / 50) * 50);
    return tr("%1 km").arg(metres / 1000, 0, 'f', metres < 10000 ? 1 : 0);
}

NavState Navigator::state() const
{
    NavState s;
    const bool miles = usesMiles();
    if (m_map.hasFix() && m_speed >= 0)
        s.speed = QString::number(qRound(m_speed * (miles ? 2.23694 : 3.6)));
    s.speedUnit = miles ? tr("mph") : tr("km/h");
    s.cameraDistance = m_camDist; // shown with or without an active route
    s.cameraType = m_camType;
    s.cameraLimit = m_camLimit > 0 ? qRound(m_camLimit * (miles ? 0.621371 : 1.0)) : 0;
    s.message = m_message;
    if (!m_follower.active())
        return s;
    s.active = true;
    if (const RouteStep *step = m_follower.next()) {
        s.turn = step->turn;
        s.text = step->text;
        s.distance = distanceText(m_follower.metresToNext(), miles);
        if (m_follower.metresToNext() < 1200)
            s.lanes = step->lanes;
        const RouteStep *after = m_follower.next(1);
        if (after && after->start - step->start < 250)
            s.then = after->text;
    }
    if (m_follower.onRoute())
        if (const int limit = m_follower.route().limitAt(m_follower.along())) {
            s.limit = miles ? qRound(limit / 1.609344 / 5) * 5 : limit;
            s.speeding = m_speed * 3.6 > limit + (miles ? 5 : 4);
        }
    const double seconds = m_follower.secondsLeft() * m_trafficFactor;
    s.minutes = minutesText(seconds);
    s.arrival = timeOfDay(QDateTime::currentDateTime().addSecs(qRound(seconds)));
    s.left = distanceText(m_follower.metresLeft(), miles);
    return s;
}

void Navigator::setMessage(const QString &text)
{
    m_message = text;
    if (!text.isEmpty())
        emit logLine(QStringLiteral("Map: ") + text);
    emit changed();
}

// ---- where we are ----

void Navigator::setPosition(double lat, double lon, double accuracy, double course, double speed)
{
    if (m_demo && m_follower.active())
        return;
    LatLon p;
    p.lat = lat;
    p.lon = lon;
    applyFix(p, accuracy, course, speed);
}

void Navigator::applyFix(const LatLon &pos, double accuracy, double course, double speed)
{
    if (!m_map.hasFix())
        emit logLine(QStringLiteral("Map: have a position, good to %1 m").arg(qRound(accuracy)));
    if (!m_demo && distanceMetres(pos, placeAt(m_settings->value(QStringLiteral("map/last")).toMap())) > 500) {
        m_settings->setValue(QStringLiteral("map/lat"), pos.lat);
        m_settings->setValue(QStringLiteral("map/lon"), pos.lon);
        m_settings->setValue(QStringLiteral("map/last"), QVariantMap{{QStringLiteral("lat"), pos.lat}, {QStringLiteral("lon"), pos.lon}});
    }
    m_pos = pos;
    m_course = course;
    m_speed = speed;
    m_accuracy = accuracy;
    const bool driving = m_follower.active();
    m_follower.update(pos, accuracy, speed > 2 ? course : -1);
    m_map.setFix(pos, accuracy, course, speed);

    const auto say = [this](const QString &text) {
        if (!text.isEmpty() && voice())
            emit speak(text);
    };
    if (m_planning && m_plans.isEmpty() && m_planRequest == 0)
        requestPlan(); // it waited for a position
    if (driving) {
        while (!m_stops.isEmpty() && !m_follower.route().stops.isEmpty()
               && m_follower.along() > m_follower.route().stops.first() - 30) {
            emit logLine(QStringLiteral("Map: reached a stop"));
            m_stops.removeFirst();
            m_follower.route().stops.removeFirst();
        }
        if (m_follower.onRoute() && !m_follower.arrived())
            say(m_guidance.update(m_follower, speed, usesMiles(), sayStreets()));
        requestLimits();
    }

    if (m_wantRoute) {
        requestRoute();
    } else if (driving && m_follower.arrived()) {
        emit logLine(QStringLiteral("Map: arrived"));
        say(tr("You have arrived at %1.").arg(Guidance::spokenRoad(destination())));
        stop();
        m_message = tr("You have arrived");
        QTimer::singleShot(20000, this, [this] {
            if (m_message == tr("You have arrived"))
                setMessage(QString());
        });
    } else if (driving && m_follower.offRoute() && !m_routing
               && QDateTime::currentMSecsSinceEpoch() - m_lastRouteMs > kRerouteMs) {
        emit logLine(QStringLiteral("Map: left the route"));
        requestRoute();
    }
    updateCameras();
    emit changed();
}

void Navigator::updateCameras()
{
    if (!cameras() || !m_cameras || !m_map.hasFix()) {
        m_camDist = m_camType = m_camLimit = 0;
        m_camWarnKey.clear();
        return;
    }
    m_cameras->ensureAround(m_pos);

    constexpr double kWarnMetres = 500;
    constexpr double kMinSpeed = 4.0; // m/s (~14 km/h): don't warn while crawling or parked
    int bestDist = 0, bestType = 0, bestLimit = 0;
    QString bestKey;
    if (m_speed >= kMinSpeed) {
        double nearest = kWarnMetres + 1;
        for (const Cameras::Cam &c : m_cameras->all()) {
            const double d = distanceMetres(m_pos, c.pos);
            if (d > kWarnMetres || d >= nearest)
                continue;
            if (m_course >= 0) { // only cameras ahead, within a forward cone
                double diff = std::fabs(bearingDeg(m_pos, c.pos) - m_course);
                if (diff > 180)
                    diff = 360 - diff;
                if (diff > 75)
                    continue;
            }
            nearest = d;
            bestDist = qRound(d);
            bestType = c.type;
            bestLimit = c.limitKmh;
            bestKey = QStringLiteral("%1,%2").arg(c.pos.lat, 0, 'f', 5).arg(c.pos.lon, 0, 'f', 5);
        }
    }
    m_camDist = bestDist;
    m_camType = bestType;
    m_camLimit = bestLimit;
    if (!bestKey.isEmpty() && bestKey != m_camWarnKey)
        emit cameraAlert(); // one chime as it comes into range
    m_camWarnKey = bestKey;
}

void Navigator::setDemo(bool on)
{
    m_demo = on;
    if (!on)
        m_demoTimer->stop();
    else if (m_follower.active()) {
        m_demoAlong = m_follower.along();
        m_demoTimer->start();
    }
    emit changed();
}

// Drives along the route by itself, to try the map out without moving.
void Navigator::demoStep()
{
    if (!m_follower.active()) {
        m_demoTimer->stop();
        return;
    }
    const Route &r = m_follower.route();
    const double speed = qBound(8.0, r.seconds > 0 ? r.metres() / r.seconds : 13.0, 30.0);
    m_demoAlong = qMin(m_demoAlong + speed, r.metres());
    double course = 0;
    const LatLon at = fromWorld(r.at(m_demoAlong, &course));
    applyFix(at, 5, course, speed);
}

// ---- routes ----

void Navigator::go(const QVariantMap &place)
{
    if (!placeAt(place).valid())
        return;
    stop();
    m_destination = place;
    m_wantRoute = true;
    m_tollFallback = false; // try toll-free routing afresh for this trip
    m_trafficFactor = 1.0;
    remember(place);

    if (m_map.hasFix())
        requestRoute();
    else
        setMessage(tr("Waiting for GPS"));
}

void Navigator::remember(const QVariantMap &place)
{
    QVariantMap entry = place;
    entry.insert(QStringLiteral("kind"), QStringLiteral("recent"));
    QVariantList recent = m_settings->value(QStringLiteral("map/recent")).toList();
    for (int i = recent.size() - 1; i >= 0; --i)
        if (samePlace(recent[i].toMap(), entry))
            recent.removeAt(i);
    recent.prepend(entry);
    while (recent.size() > kRecent)
        recent.removeLast();
    m_settings->setValue(QStringLiteral("map/recent"), recent);
    emit placesChanged();
}

QUrl Navigator::routeUrl(const QVector<LatLon> &points, int alternatives) const
{
    QStringList at;
    for (const LatLon &p : points)
        at.append(QString::number(p.lon, 'f', 6) + QLatin1Char(',') + QString::number(p.lat, 'f', 6));
    QUrl url(QString::fromLatin1(kRouter) + at.join(QLatin1Char(';')));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("overview"), QStringLiteral("full"));
    q.addQueryItem(QStringLiteral("geometries"), QStringLiteral("polyline6"));
    q.addQueryItem(QStringLiteral("steps"), QStringLiteral("true"));
    if (alternatives > 0)
        q.addQueryItem(QStringLiteral("alternatives"), QString::number(alternatives));
    if (m_speed > 3 && m_course >= 0) // go on the way we are going
        q.addQueryItem(QStringLiteral("bearings"), QStringLiteral("%1,60").arg(qRound(m_course) % 360)
                                                       + QString(points.size() - 1, QLatin1Char(';')));
    url.setQuery(q);
    return url;
}

QNetworkReply *Navigator::sendRoute(const QVector<LatLon> &points, int alternatives)
{
    if (avoidTolls() && !m_tollFallback) { // Valhalla, tolls avoided, OSRM-format answer
        QNetworkRequest req = request(QUrl(QString::fromLatin1(kTollFreeRouter)));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        return m_net->post(req, valhallaTollFreeBody(points, alternatives));
    }
    return m_net->get(request(routeUrl(points, alternatives)));
}

void Navigator::requestRoute()
{
    m_wantRoute = false;
    m_routing = true;
    m_lastRouteMs = QDateTime::currentMSecsSinceEpoch();
    if (!m_follower.active())
        setMessage(tr("Finding a route…"));
    if (!m_net)
        return;
    QVector<LatLon> points{m_pos};
    for (const QVariantMap &stop : m_stops)
        points.append(placeAt(stop));
    points.append(placeAt(m_destination));
    const int id = ++m_routeRequest;
    QNetworkReply *reply = sendRoute(points, 0);
    QTimer::singleShot(20000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        if (id != m_routeRequest)
            return;
        const QByteArray body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError && !body.contains("\"code\"")) {
            if (avoidTolls() && !m_tollFallback) { // the toll-free router did not answer; use the normal one
                m_tollFallback = true;
                emit logLine(QStringLiteral("Map: toll-free router unreachable; routing normally"));
                requestRoute();
                return;
            }
            m_routing = false;
            emit logLine(QStringLiteral("Map: no answer from the route server: ") + reply->errorString());
            if (m_follower.active())
                return; // keep the old route; the next fix tries again
            setMessage(tr("No connection. Trying again…"));
            QTimer::singleShot(int(kRerouteMs), this, [this, id] {
                if (id == m_routeRequest && !m_follower.active() && !m_destination.isEmpty())
                    requestRoute();
            });
            return;
        }
        useRoute(body);
    });
}

void Navigator::useRoute(const QByteArray &osrm)
{
    m_routing = false;
    QString error;
    const Route route = Route::fromOsrm(osrm, &error);
    if (route.isEmpty()) {
        if (avoidTolls() && !m_tollFallback) { // toll-free routing gave nothing; use the normal router
            m_tollFallback = true;
            emit logLine(QStringLiteral("Map: no toll-free route; routing normally"));
            requestRoute();
            return;
        }
        if (!m_follower.active())
            setMessage(error);
        return;
    }
    adopt(route, m_follower.active());
}

void Navigator::adopt(const Route &route, bool rerouted)
{
    m_follower.start(route);
    m_guidance.start(destination(), rerouted);
    ++m_limitsRequest;
    m_limitsTo = 0;
    m_limitsRetryMs = 0;
    if (m_demo) {
        m_demoAlong = 0;
        m_demoTimer->start();
        if (!m_map.hasFix())
            m_map.setFix(fromWorld(route.line.first()), 5, 0, 0);
    } else {
        m_follower.update(m_pos, m_accuracy, m_speed > 2 ? m_course : -1);
    }
    m_map.routeChanged();
    m_message.clear();
    emit logLine(QStringLiteral("Map: route of %1 km, %2 min, %3 turns").arg(route.metres() / 1000, 0, 'f', 1)
                     .arg(qRound(route.seconds / 60)).arg(route.steps.size()));
    prefetchAlong();
    requestLimits();
    m_trafficFactor = 1.0; // the new route's free-flow time, until Google answers
    askTraffic();
    emit changed();
}

void Navigator::prefetchAlong()
{
    const Route &r = m_follower.route();
    QSet<TileKey> seen;
    QVector<TileKey> keys;
    const int n = 1 << TileStore::kMaxZoom;
    for (double m = 0; m < r.metres() && keys.size() < kPrefetchTiles; m += 400) {
        const QPointF at = r.at(m) * n;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                // Only the neighbours that would show: within a third of a tile.
                TileKey k;
                k.z = TileStore::kMaxZoom;
                k.x = int(std::floor(at.x() + dx * 0.34));
                k.y = int(std::floor(at.y() + dy * 0.34));
                if (!seen.contains(k)) {
                    seen.insert(k);
                    keys.append(k);
                }
            }
        }
    }
    m_tiles.prefetch(keys);
}

void Navigator::stop()
{
    ++m_routeRequest; // forget an answer still on its way
    m_wantRoute = m_routing = false;
    ++m_limitsRequest;
    m_destination.clear();
    m_stops.clear();
    m_demoTimer->stop();
    m_follower.clear();
    m_message.clear();
    m_map.routeChanged();
    emit changed();
}

// ---- before a drive ----

void Navigator::planRoute(const QVariantMap &place, bool asStop)
{
    if (!placeAt(place).valid())
        return;
    m_planning = true;
    m_planAsStop = asStop && m_follower.active();
    m_planPlace = place;
    requestPlan();
}

void Navigator::switchPlan()
{
    if (m_planning && m_follower.active()) {
        m_planAsStop = !m_planAsStop;
        requestPlan();
    }
}

void Navigator::requestPlan()
{
    const int id = ++m_planRequest;
    m_plans.clear();
    m_planChosen = 0;
    m_map.setChoices(m_plans, 0);
    if (!m_map.hasFix()) {
        m_planRequest = 0;
        m_planMessage = tr("Waiting for GPS");
        emit planChanged();
        return;
    }
    m_planMessage = tr("Finding routes…");
    emit planChanged();
    if (!m_net)
        return;
    QVector<LatLon> points{m_pos, placeAt(m_planPlace)};
    if (m_planAsStop) {
        for (const QVariantMap &stop : m_stops)
            points.append(placeAt(stop));
        points.append(placeAt(m_destination));
    }
    QNetworkReply *reply = sendRoute(points, m_planAsStop ? 0 : 3);
    QTimer::singleShot(15000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        if (id != m_planRequest || !m_planning)
            return;
        const QByteArray body = reply->readAll();
        if (reply->error() == QNetworkReply::NoError || body.contains("\"code\"")) {
            usePlan(body);
        } else if (avoidTolls() && !m_tollFallback) { // toll-free router unreachable; use the normal one
            m_tollFallback = true;
            requestPlan();
        } else {
            m_planMessage = tr("No connection to the route server");
            emit planChanged();
        }
    });
}

void Navigator::usePlan(const QByteArray &osrm)
{
    QString error;
    m_plans = Route::allFromOsrm(osrm, &error).mid(0, 3);
    if (m_plans.isEmpty() && avoidTolls() && !m_tollFallback) { // toll-free routing gave nothing; route normally
        m_tollFallback = true;
        emit logLine(QStringLiteral("Map: no toll-free route; routing normally"));
        requestPlan();
        return;
    }
    m_planMessage = m_plans.isEmpty() ? error : QString();
    m_planChosen = 0;
    m_planFactor = 1.0; // a fresh set of routes: no traffic delay until Google answers
    m_planJamDelay = 0;
    // Ask Google how much the current traffic adds, to show a delay on each route.
    m_planTrafficBusy = m_traffic && traffic() && !m_planAsStop && !m_plans.isEmpty();
    m_map.setChoices(m_plans, 0);
    emit planChanged();
    if (m_planTrafficBusy) {
        const LatLon dest = placeAt(m_planPlace);
        const int id = m_planRequest;
        m_traffic->factorFor(m_pos, dest, [this, id](double factor, const QVector<GoogleTraffic::Jam> &jams) {
            if (id != m_planRequest)
                return; // a newer plan took over; leave its status alone
            m_planTrafficBusy = false; // answered or failed: the "checking" note goes away
            if (factor > 0)
                m_planFactor = factor;
            // Whole-route delay from the jams, as a floor under the summary figure.
            if (!m_plans.isEmpty())
                m_planJamDelay = jamDelaySeconds(jams, m_plans.first().metres(), m_plans.first().seconds);
            emit logLine(QStringLiteral("Traffic: plan delay %1 s from summary, %2 s from %3 jams on the route")
                             .arg(qRound(m_plans.isEmpty() ? 0 : m_plans.first().seconds * (m_planFactor - 1.0)))
                             .arg(qRound(m_planJamDelay))
                             .arg(jams.size()));
            emit planChanged();
        });
    }
}

PlanState Navigator::plan() const
{
    PlanState s;
    s.active = m_planning;
    s.asStop = m_planAsStop;
    s.canSwitch = m_follower.active();
    s.place = m_planPlace.value(QStringLiteral("name")).toString();
    s.detail = m_planPlace.value(QStringLiteral("detail")).toString();
    s.message = m_planMessage;
    s.chosen = m_planChosen;
    if (m_planTrafficBusy)
        s.trafficStatus = tr("Checking traffic…");
    for (int idx = 0; idx < m_plans.size(); ++idx) {
        const Route &r = m_plans[idx];
        PlanState::Option o;
        o.minutes = minutesText(r.seconds);
        o.distance = distanceText(r.metres(), usesMiles());
        o.via = r.summary;
        if (!m_planAsStop) { // how much current + predicted traffic adds
            double extra = r.seconds * (m_planFactor - 1.0);
            if (idx == 0) // the jam spans are Google's best route, i.e. this one
                extra = qMax(extra, m_planJamDelay);
            if (extra >= 45)
                o.delay = minutesText(extra);
        }
        if (m_planAsStop) {
            const double more = r.seconds - m_follower.secondsLeft();
            o.minutes = more < 60 ? tr("No detour") : tr("+%1").arg(minutesText(more));
        }
        s.options.append(o);
    }
    return s;
}

void Navigator::choosePlan(int index)
{
    if (index < 0 || index >= m_plans.size())
        return;
    m_planChosen = index;
    m_map.setChoices(m_plans, index);
    emit planChanged();
}

void Navigator::startPlan()
{
    if (!m_planning || m_plans.isEmpty())
        return;
    const Route route = m_plans[m_planChosen];
    const QVariantMap place = m_planPlace;
    const bool asStop = m_planAsStop;
    cancelPlan();
    if (asStop) {
        ++m_routeRequest; // forget another route on its way
        m_routing = false;
        m_stops.prepend(place);
    } else {
        stop();
        m_destination = place;
    }
    remember(place);
    adopt(route, asStop);
}

void Navigator::cancelPlan()
{
    m_planning = false;
    ++m_planRequest;
    m_plans.clear();
    m_planMessage.clear();
    m_map.setChoices(m_plans, 0);
    emit planChanged();
}

// ---- speed limits ----

void Navigator::requestLimits()
{
    const Route &r = m_follower.route();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!m_net || !m_follower.active() || m_limitsTo >= r.metres() || m_follower.along() < m_limitsTo - 5000
        || now < m_limitsRetryMs)
        return;
    const double from = qMax(m_limitsTo, m_follower.along()), to = qMin(from + kLimitsMetres, r.metres());
    const double before = m_limitsTo;
    m_limitsTo = to;
    const QJsonObject question{
        {QStringLiteral("encoded_polyline"), QString::fromLatin1(r.shape(from, to))},
        {QStringLiteral("costing"), QStringLiteral("auto")},
        {QStringLiteral("shape_match"), QStringLiteral("walk_or_snap")},
        {QStringLiteral("filters"),
         QJsonObject{{QStringLiteral("action"), QStringLiteral("include")},
                     {QStringLiteral("attributes"), QJsonArray{QStringLiteral("edge.speed_limit"), QStringLiteral("edge.length")}}}}};
    QNetworkRequest req = request(QUrl(QString::fromLatin1(kLimits)));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const int id = m_limitsRequest;
    QNetworkReply *reply = m_net->post(req, QJsonDocument(question).toJson(QJsonDocument::Compact));
    QTimer::singleShot(20000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, from, to, before] {
        reply->deleteLater();
        if (id != m_limitsRequest)
            return; // for another route
        if (reply->error() == QNetworkReply::NoError && m_follower.route().addLimits(reply->readAll(), from, to)) {
            emit changed();
            return;
        }
        emit logLine(QStringLiteral("Map: no speed limits: ") + reply->errorString());
        m_limitsTo = before;
        m_limitsRetryMs = QDateTime::currentMSecsSinceEpoch() + 120000;
    });
}

// ---- how it looks and sounds ----

bool Navigator::voice() const
{
    return m_settings->value(QStringLiteral("map/voice"), true).toBool();
}

void Navigator::setVoice(bool on)
{
    if (on == voice())
        return;
    m_settings->setValue(QStringLiteral("map/voice"), on);
    emit changed();
}

int Navigator::colours() const
{
    return m_settings->value(QStringLiteral("map/colours"), 0).toInt();
}

void Navigator::setColours(int mode)
{
    if (mode == colours())
        return;
    m_settings->setValue(QStringLiteral("map/colours"), mode);
    updateColours();
    emit changed();
}
bool Navigator::avoidTolls() const
{
    return m_settings->value(QStringLiteral("map/avoidTolls"), false).toBool();
}
void Navigator::setAvoidTolls(bool on)
{
    if (on == avoidTolls())
        return;
    m_settings->setValue(QStringLiteral("map/avoidTolls"), on);
    m_tollFallback = false; // give the new choice a fresh try
    emit changed();
    if (navigating() && !m_destination.isEmpty())
        requestRoute(); // recompute the current route with the new choice
}
bool Navigator::traffic() const
{
    return m_settings->value(QStringLiteral("map/traffic"), false).toBool();
}
void Navigator::setTraffic(bool on)
{
    if (on == traffic())
        return;
    m_settings->setValue(QStringLiteral("map/traffic"), on);
    emit changed();
    if (on && m_traffic)
        m_traffic->refreshCalibration();
    if (!on) {
        m_trafficFactor = 1.0; // back to free-flow times at once
        emit changed();
    } else if (navigating()) {
        askTraffic(); // apply it to the trip we are on
    }
}

bool Navigator::cameras() const
{
    return m_settings->value(QStringLiteral("map/cameras"), false).toBool();
}
void Navigator::setCameras(bool on)
{
    if (on == cameras())
        return;
    m_settings->setValue(QStringLiteral("map/cameras"), on);
    if (!on && m_cameras) {
        m_cameras->clear();
        m_camDist = m_camType = m_camLimit = 0;
        m_camWarnKey.clear();
    } else if (on && m_map.hasFix()) {
        m_cameras->ensureAround(m_pos); // start loading right away
    }
    emit changed();
}
bool Navigator::sayStreets() const
{
    return m_settings->value(QStringLiteral("map/sayStreets"), true).toBool();
}
void Navigator::setSayStreets(bool on)
{
    if (on == sayStreets())
        return;
    m_settings->setValue(QStringLiteral("map/sayStreets"), on);
    emit changed();
}

bool Navigator::routeChoice() const
{
    return m_settings->value(QStringLiteral("map/routeChoice"), true).toBool();
}
void Navigator::setRouteChoice(bool on)
{
    if (on == routeChoice())
        return;
    m_settings->setValue(QStringLiteral("map/routeChoice"), on);
    emit changed();
}

void Navigator::askTraffic()
{
    if (!m_traffic || !traffic() || !navigating() || m_destination.isEmpty())
        return;
    const LatLon dest = placeAt(m_destination);
    const int id = m_routeRequest;
    m_traffic->factorFor(m_pos, dest, [this, id](double factor, const QVector<GoogleTraffic::Jam> &jams) {
        if (id != m_routeRequest || factor <= 0)
            return; // superseded, or nothing usable: keep the free-flow time
        m_trafficFactor = factor;
        QVector<Route::Congestion> cong;
        for (const GoogleTraffic::Jam &j : jams)
            cong.append({j.start, j.start + j.length, j.level});
        m_follower.route().congestion = cong; // colour the drawn route by traffic
        emit changed();
    });
}

void Navigator::updateColours()
{
    const int mode = colours();
    const double now = double(QDateTime::currentMSecsSinceEpoch()) / 1000;
    m_map.setDay(mode == 1 || (mode == 0 && m_pos.valid() && sunElevation(m_pos, now) > -2));
}

// ---- places ----

void Navigator::ask(const QNetworkRequest &req, const std::function<void(bool, const QByteArray &)> &answer)
{
    QNetworkReply *reply = m_net->get(req);
    QTimer::singleShot(15000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [reply, answer] {
        reply->deleteLater();
        answer(reply->error() == QNetworkReply::NoError, reply->readAll());
    });
}

const QVector<Navigator::Category> &Navigator::categories()
{
    // The button labels are translated in CarScreen (tr(cat.label)); the "single" names in
    // Navigator (tr(c.single)). Mark both for lupdate in their own contexts.
    static const QVector<Category> all{
        {"gas", QT_TRANSLATE_NOOP("CarScreen", "Gas"), QT_TRANSLATE_NOOP("Navigator", "Gas station"),
         "amenity:fuel", "fuel"},
        {"food", QT_TRANSLATE_NOOP("CarScreen", "Food"), QT_TRANSLATE_NOOP("Navigator", "Restaurant"),
         "amenity:restaurant amenity:fast_food", "restaurant fast_food"},
        {"coffee", QT_TRANSLATE_NOOP("CarScreen", "Coffee"), QT_TRANSLATE_NOOP("Navigator", "Coffee shop"),
         "amenity:cafe", "cafe"},
        {"groceries", QT_TRANSLATE_NOOP("CarScreen", "Groceries"), QT_TRANSLATE_NOOP("Navigator", "Supermarket"),
         "shop:supermarket", "supermarket grocery"},
        {"parking", QT_TRANSLATE_NOOP("CarScreen", "Parking"), QT_TRANSLATE_NOOP("Navigator", "Parking"),
         "amenity:parking", "parking"},
        {"hotels", QT_TRANSLATE_NOOP("CarScreen", "Hotels"), QT_TRANSLATE_NOOP("Navigator", "Hotel"),
         "tourism:hotel tourism:motel", "hotel motel lodging"},
    };
    return all;
}

void Navigator::searchNearby(int index)
{
    if (index < 0 || index >= categories().size())
        return;
    const Category c = categories()[index];
    const int id = ++m_searchRequest;
    m_results.clear();
    m_searchMessage.clear();
    m_searching = m_pos.valid();
    if (!m_pos.valid())
        m_searchMessage = tr("Waiting for GPS");
    emit resultsChanged();
    if (!m_searching)
        return;
    const QStringList kinds = QString::fromLatin1(c.kinds).split(QLatin1Char(' '));
    if (!m_net) {
        askTiles(kinds, tr(c.single));
        return;
    }
    LatLon at = m_pos;
    if (m_follower.active()) // a little ahead: what is behind us is of no use
        at = fromWorld(m_follower.route().at(qMin(m_follower.along() + 6000, m_follower.route().metres())));
    QUrl url(QString::fromLatin1(kGeocoder) + QStringLiteral("reverse"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("lat"), QString::number(at.lat, 'f', 2)); // no need to say exactly where
    q.addQueryItem(QStringLiteral("lon"), QString::number(at.lon, 'f', 2));
    q.addQueryItem(QStringLiteral("radius"), QStringLiteral("20"));
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("40"));
    q.addQueryItem(QStringLiteral("lang"), QStringLiteral("en"));
    const QStringList tags = QString::fromLatin1(c.tags).split(QLatin1Char(' '));
    for (const QString &tag : tags)
        q.addQueryItem(QStringLiteral("osm_tag"), tag);
    url.setQuery(q);
    const QString unnamed = tr(c.single);
    ask(request(url), [this, id, unnamed, tags, kinds](bool ok, const QByteArray &body) {
        if (id != m_searchRequest)
            return;
        const QVariantList found = ok ? parsePhoton(body) : QVariantList();
        if (found.isEmpty())
            askNominatim(QLatin1Char('[') + tags.first().section(QLatin1Char(':'), 1) + QLatin1Char(']'), 0.18, unnamed, kinds);
        else
            showResults(found, unnamed, true);
    });
}

void Navigator::search(const QString &text, bool done)
{
    const int id = ++m_searchRequest;
    m_searchMessage.clear();
    if (text.trimmed().size() < 2 || !m_net) {
        m_searching = false;
        m_results.clear();
        emit resultsChanged();
        return;
    }
    m_searching = true;
    emit resultsChanged();
    QUrl url(QString::fromLatin1(kGeocoder) + QStringLiteral("api/"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), QString::fromLatin1(QUrl::toPercentEncoding(text.trimmed())));
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("12"));
    q.addQueryItem(QStringLiteral("lang"), QStringLiteral("en"));
    if (m_pos.valid()) { // nearer ones first; no need to say exactly where we are
        q.addQueryItem(QStringLiteral("lat"), QString::number(m_pos.lat, 'f', 2));
        q.addQueryItem(QStringLiteral("lon"), QString::number(m_pos.lon, 'f', 2));
    }
    url.setQuery(q);
    ask(request(url), [this, id, text, done](bool ok, const QByteArray &body) {
        if (id != m_searchRequest)
            return;
        const QVariantList found = ok ? parsePhoton(body) : QVariantList();
        if (found.isEmpty() && done) {
            askNominatim(text.trimmed(), 0.5, QString(), QStringList());
        } else {
            showResults(found, QString(), false);
            if (!ok) {
                m_searchMessage = tr("Press search when the name is complete");
                emit resultsChanged();
            }
        }
    });
}

// The second opinion. It asks not to be sent unfinished words, nor more than one question a second.
void Navigator::askNominatim(const QString &query, double degrees, const QString &unnamed, const QStringList &kinds)
{
    const bool nearby = !kinds.isEmpty();
    QUrl url(QString::fromLatin1(kGeocoder2));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), QString::fromLatin1(QUrl::toPercentEncoding(query)));
    q.addQueryItem(QStringLiteral("format"), QStringLiteral("jsonv2"));
    q.addQueryItem(QStringLiteral("addressdetails"), QStringLiteral("1"));
    q.addQueryItem(QStringLiteral("limit"), nearby ? QStringLiteral("40") : QStringLiteral("12"));
    q.addQueryItem(QStringLiteral("accept-language"), QStringLiteral("en"));
    if (m_pos.valid()) {
        const double lat = qRound(m_pos.lat * 100) / 100.0, lon = qRound(m_pos.lon * 100) / 100.0;
        q.addQueryItem(QStringLiteral("viewbox"), QStringLiteral("%1,%2,%3,%4").arg(lon - degrees, 0, 'f', 2)
                                                      .arg(lat + degrees, 0, 'f', 2).arg(lon + degrees, 0, 'f', 2)
                                                      .arg(lat - degrees, 0, 'f', 2));
        if (nearby)
            q.addQueryItem(QStringLiteral("bounded"), QStringLiteral("1"));
    }
    url.setQuery(q);
    const int id = m_searchRequest;
    ask(request(url), [this, id, unnamed, nearby, kinds](bool ok, const QByteArray &body) {
        if (id != m_searchRequest)
            return;
        const QVariantList found = ok ? parseNominatim(body) : QVariantList();
        if (found.isEmpty() && nearby) {
            askTiles(kinds, unnamed);
            return;
        }
        showResults(found, unnamed, nearby);
        if (!ok) {
            m_searchMessage = tr("Search cannot be reached");
            emit resultsChanged();
        }
    });
}

// The last resort: what the phone knows already, around us and along the route.
void Navigator::askTiles(const QStringList &kinds, const QString &unnamed)
{
    const int n = 1 << TileStore::kMaxZoom;
    QSet<TileKey> keys;
    const auto around = [&](const QPointF &world, int by) {
        TileKey k;
        k.z = TileStore::kMaxZoom;
        for (k.y = int(world.y() * n) - by; k.y <= int(world.y() * n) + by; ++k.y)
            for (k.x = int(world.x() * n) - by; k.x <= int(world.x() * n) + by; ++k.x)
                keys.insert(k);
    };
    around(toWorld(m_pos), 3);
    if (m_follower.active())
        for (double m = m_follower.along(); m < qMin(m_follower.along() + 60000, m_follower.route().metres()); m += 1000)
            around(m_follower.route().at(m), 1);
    const int id = m_searchRequest;
    m_tiles.findStored(keys.toList().toVector(), kinds, [this, id, unnamed](const QVector<TileStore::Found> &found) {
        if (id != m_searchRequest)
            return;
        QVariantList places;
        for (const TileStore::Found &f : found) {
            const LatLon at = fromWorld(f.world);
            places.append(QVariantMap{{QStringLiteral("name"), f.text}, {QStringLiteral("lat"), at.lat}, {QStringLiteral("lon"), at.lon}});
        }
        showResults(places, unnamed, true);
    });
}

void Navigator::showResults(const QVariantList &found, const QString &unnamed, bool nearby)
{
    m_searching = false;
    m_results.clear();
    const bool along = nearby && m_follower.active();
    QVector<QPair<double, QVariantMap>> sorted;
    for (const QVariant &v : found) {
        QVariantMap place = v.toMap();
        if (place.value(QStringLiteral("name")).toString().isEmpty()) {
            if (unnamed.isEmpty())
                continue;
            place.insert(QStringLiteral("name"), unnamed);
        }
        const LatLon at = placeAt(place);
        double metres = m_pos.valid() ? distanceMetres(m_pos, at) : 0;
        if (along) { // how far to drive until it is near, leaving out what is behind or far off
            const Route &r = m_follower.route();
            double best = kNearRoute, where = -1;
            for (double m = m_follower.along(); m < qMin(r.metres(), m_follower.along() + 60000); m += 250) {
                const double off = distanceMetres(fromWorld(r.at(m)), at);
                if (off < best) {
                    best = off;
                    where = m - m_follower.along() + off;
                }
            }
            if (where < 0)
                continue;
            metres = where;
        }
        if (m_pos.valid())
            place.insert(QStringLiteral("distance"), distanceText(metres, usesMiles()));
        sorted.append(qMakePair(metres, place));
    }
    if (nearby)
        std::stable_sort(sorted.begin(), sorted.end(), [](const QPair<double, QVariantMap> &a, const QPair<double, QVariantMap> &b) {
            return a.first < b.first;
        });
    for (const auto &s : sorted)
        if (m_results.size() < 20)
            m_results.append(s.second);
    if (m_results.isEmpty())
        m_searchMessage = along ? tr("Nothing found along the route") : tr("Nothing found");
    emit resultsChanged();
}

QVariantList Navigator::parseNominatim(const QByteArray &json)
{
    QVariantList out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject(), a = o.value(QStringLiteral("address")).toObject();
        const auto text = [&](const char *key) { return a.value(QLatin1String(key)).toString(); };
        const QString address = (text("house_number") + QLatin1Char(' ') + text("road")).trimmed();
        QString name = o.value(QStringLiteral("name")).toString();
        if (name.isEmpty() && o.value(QStringLiteral("category")).toString() == QLatin1String("place"))
            name = address; // a house
        QStringList detail;
        if (!address.isEmpty() && address != name)
            detail.append(address);
        for (const char *key : {"city", "town", "village", "state"})
            if (!text(key).isEmpty() && text(key) != name && !detail.contains(text(key)))
                detail.append(text(key));
        bool ok = false, ok2 = false;
        const double lat = o.value(QStringLiteral("lat")).toString().toDouble(&ok);
        const double lon = o.value(QStringLiteral("lon")).toString().toDouble(&ok2);
        if (ok && ok2)
            out.append(QVariantMap{{QStringLiteral("name"), name}, {QStringLiteral("detail"), detail.join(QStringLiteral(", "))},
                                   {QStringLiteral("lat"), lat}, {QStringLiteral("lon"), lon}});
    }
    return out;
}

QVariantList Navigator::parsePhoton(const QByteArray &json)
{
    QVariantList out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).object().value(QStringLiteral("features")).toArray()) {
        const QJsonObject p = v.toObject().value(QStringLiteral("properties")).toObject();
        const QJsonArray at = v.toObject().value(QStringLiteral("geometry")).toObject().value(QStringLiteral("coordinates")).toArray();
        const auto text = [&](const char *key) { return p.value(QLatin1String(key)).toString(); };
        const QString address = (text("housenumber") + QLatin1Char(' ') + text("street")).trimmed();
        QString name = text("name");
        QStringList detail;
        if (name.isEmpty())
            name = address;
        else if (!address.isEmpty())
            detail.append(address);
        for (const char *key : {"city", "state", "country"})
            if (!text(key).isEmpty() && text(key) != name && !detail.contains(text(key)))
                detail.append(text(key));
        if (at.size() < 2)
            continue;
        out.append(QVariantMap{{QStringLiteral("name"), name}, {QStringLiteral("detail"), detail.join(QStringLiteral(", "))},
                               {QStringLiteral("lat"), at.at(1).toDouble()}, {QStringLiteral("lon"), at.at(0).toDouble()}});
    }
    return out;
}

QVariantList Navigator::places() const
{
    QVariantList out;
    for (const char *kind : {"home", "work"}) {
        const QVariantMap p = m_settings->value(QStringLiteral("map/") + QLatin1String(kind)).toMap();
        if (!p.isEmpty())
            out.append(p);
    }
    out += m_settings->value(QStringLiteral("map/recent")).toList();
    return out;
}

void Navigator::save(const QString &kind, const QVariantMap &place)
{
    if (kind != QLatin1String("home") && kind != QLatin1String("work"))
        return;
    QVariantMap p = place;
    p.insert(QStringLiteral("kind"), kind);
    m_settings->setValue(QStringLiteral("map/") + kind, p);
    emit placesChanged();
}

void Navigator::forget(const QVariantMap &place)
{
    const QString kind = place.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("home") || kind == QLatin1String("work")) {
        m_settings->remove(QStringLiteral("map/") + kind);
    } else {
        QVariantList recent = m_settings->value(QStringLiteral("map/recent")).toList();
        for (int i = recent.size() - 1; i >= 0; --i)
            if (samePlace(recent[i].toMap(), place))
                recent.removeAt(i);
        m_settings->setValue(QStringLiteral("map/recent"), recent);
    }
    emit placesChanged();
}
