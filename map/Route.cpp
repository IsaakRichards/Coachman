// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Route.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <limits>

namespace {

using Turn = RouteStep::Turn;

QVector<LatLon> decodePolyline(const QString &text, double precision)
{
    QVector<LatLon> out;
    const QByteArray s = text.toLatin1();
    int i = 0;
    qint64 v[2] = {0, 0};
    while (i < s.size()) {
        for (qint64 &value : v) {
            qint64 bits = 0;
            int shift = 0, b = 0;
            do {
                if (i >= s.size() || shift > 40)
                    return out;
                b = s.at(i++) - 63;
                bits |= qint64(b & 31) << shift;
                shift += 5;
            } while (b >= 32);
            value += bits & 1 ? ~(bits >> 1) : bits >> 1;
        }
        LatLon p;
        p.lat = double(v[0]) / precision;
        p.lon = double(v[1]) / precision;
        out.append(p);
    }
    return out;
}

QString tr(const char *text)
{
    return QCoreApplication::translate("Route", text);
}

Turn turnOf(const QString &type, const QString &modifier)
{
    const bool left = modifier.contains(QLatin1String("left"));
    if (type == QLatin1String("depart"))
        return Turn::Depart;
    if (type == QLatin1String("arrive"))
        return Turn::Arrive;
    if (type.startsWith(QLatin1String("roundabout")) || type.startsWith(QLatin1String("rotary"))
        || type.startsWith(QLatin1String("exit r")))
        return Turn::Roundabout;
    if (type == QLatin1String("merge"))
        return Turn::Merge;
    if (type == QLatin1String("on ramp") || type == QLatin1String("off ramp"))
        return left ? Turn::RampLeft : Turn::RampRight;
    if (type == QLatin1String("fork") && modifier != QLatin1String("straight"))
        return left ? Turn::KeepLeft : Turn::KeepRight;
    if (modifier == QLatin1String("uturn"))
        return Turn::UTurn;
    if (modifier.startsWith(QLatin1String("slight")))
        return left ? Turn::SlightLeft : Turn::SlightRight;
    if (modifier.startsWith(QLatin1String("sharp")))
        return left ? Turn::SharpLeft : Turn::SharpRight;
    if (left)
        return Turn::Left;
    return modifier == QLatin1String("right") ? Turn::Right : Turn::Straight;
}

// The manoeuvre alone, with no road name ("Turn left").
QString maneuverText(const RouteStep &s)
{
    QString text;
    switch (s.turn) {
    case Turn::Depart: text = tr("Start"); break;
    case Turn::Straight: text = tr("Continue"); break;
    case Turn::SlightLeft: text = tr("Bear left"); break;
    case Turn::Left: text = tr("Turn left"); break;
    case Turn::SharpLeft: text = tr("Sharp left"); break;
    case Turn::SlightRight: text = tr("Bear right"); break;
    case Turn::Right: text = tr("Turn right"); break;
    case Turn::SharpRight: text = tr("Sharp right"); break;
    case Turn::UTurn: text = tr("Make a U-turn"); break;
    case Turn::Merge: text = tr("Merge"); break;
    case Turn::RampLeft: text = tr("Take the ramp on the left"); break;
    case Turn::RampRight: text = tr("Take the ramp on the right"); break;
    case Turn::KeepLeft: text = tr("Keep left"); break;
    case Turn::KeepRight: text = tr("Keep right"); break;
    case Turn::Roundabout:
        // Spell the exit as a word so it is spoken with correct grammar in each language
        // (a bare number like "1." is read wrong — e.g. Czech "jedním" instead of "prvním").
        switch (s.exit) {
        case 0: text = tr("Enter the roundabout"); break;
        case 1: text = tr("At the roundabout, take the first exit"); break;
        case 2: text = tr("At the roundabout, take the second exit"); break;
        case 3: text = tr("At the roundabout, take the third exit"); break;
        case 4: text = tr("At the roundabout, take the fourth exit"); break;
        case 5: text = tr("At the roundabout, take the fifth exit"); break;
        case 6: text = tr("At the roundabout, take the sixth exit"); break;
        default: text = tr("At the roundabout, take exit %1").arg(s.exit); break; // rare
        }
        break;
    case Turn::Arrive: return s.stop ? tr("Arrive at your stop") : tr("Arrive at your destination");
    }
    if (!s.exitName.isEmpty())
        text = tr("Take exit %1").arg(s.exitName);
    return text;
}

// The manoeuvre with the road it leads onto, or towards a destination.
QString describe(const RouteStep &s, const QString &towards)
{
    const QString text = maneuverText(s);
    if (s.turn == Turn::Arrive)
        return text;
    if (!s.road.isEmpty())
        return tr("%1 onto %2").arg(text, s.road);
    return towards.isEmpty() ? text : tr("%1 towards %2").arg(text, towards);
}

} // namespace

Route Route::fromOsrm(const QByteArray &json, QString *error)
{
    const QVector<Route> all = allFromOsrm(json, error);
    return all.isEmpty() ? Route() : all.first();
}

static int arrowsOf(const QJsonArray &indications)
{
    int bits = 0;
    for (const QJsonValue &v : indications) {
        const QString s = v.toString();
        if (s == QLatin1String("none") || s == QLatin1String("straight"))
            bits |= 1 << int(Turn::Straight);
        else if (s.startsWith(QLatin1String("merge")))
            bits |= 1 << int(Turn::Straight);
        else
            bits |= 1 << int(turnOf(QStringLiteral("turn"), s));
    }
    return bits ? bits : 1 << int(Turn::Straight);
}

static Route routeFromOsrm(const QJsonObject &route)
{
    Route r;
    const QVector<LatLon> points = decodePolyline(route.value(QStringLiteral("geometry")).toString(), 1e6);
    if (points.size() < 2)
        return r;
    r.seconds = route.value(QStringLiteral("duration")).toDouble();
    double sum = 0;
    for (int i = 0; i < points.size(); ++i) {
        if (i)
            sum += distanceMetres(points[i - 1], points[i]);
        r.line.append(toWorld(points[i]));
        r.along.append(sum);
    }

    // The steps' own lengths add up to the server's total; ours may differ a little.
    const double total = route.value(QStringLiteral("distance")).toDouble();
    const double scale = total > 0 ? sum / total : 1;
    double at = 0, seconds = 0;
    QStringList roads;
    const QJsonArray legs = route.value(QStringLiteral("legs")).toArray();
    for (int l = 0; l < legs.size(); ++l) {
        const QJsonObject leg = legs[l].toObject();
        for (const QString &road : leg.value(QStringLiteral("summary")).toString().split(QStringLiteral(", ")))
            if (!road.isEmpty() && !roads.contains(road))
                roads.append(road);
        for (const QJsonValue &v : leg.value(QStringLiteral("steps")).toArray()) {
            const QJsonObject o = v.toObject();
            const QJsonObject m = o.value(QStringLiteral("maneuver")).toObject();
            const QString type = m.value(QStringLiteral("type")).toString();
            RouteStep s;
            s.turn = turnOf(type, m.value(QStringLiteral("modifier")).toString());
            s.exit = m.value(QStringLiteral("exit")).toInt();
            s.start = at * scale;
            r.pace.append(QPointF(s.start, seconds));
            at += o.value(QStringLiteral("distance")).toDouble();
            seconds += o.value(QStringLiteral("duration")).toDouble();
            s.road = o.value(QStringLiteral("name")).toString();
            const QString ref = o.value(QStringLiteral("ref")).toString().section(QLatin1Char(';'), 0, 0).trimmed();
            if (s.road.isEmpty())
                s.road = ref;
            if (type == QLatin1String("off ramp"))
                s.exitName = o.value(QStringLiteral("exits")).toString().section(QLatin1Char(';'), 0, 0).trimmed();
            bool choice = false;
            for (const QJsonValue &lane : o.value(QStringLiteral("intersections")).toArray().first().toObject()
                                              .value(QStringLiteral("lanes")).toArray()) {
                RouteStep::Lane x;
                x.good = lane.toObject().value(QStringLiteral("valid")).toBool();
                x.arrows = arrowsOf(lane.toObject().value(QStringLiteral("indications")).toArray());
                choice = choice || !x.good;
                s.lanes.append(x);
            }
            if (!choice || s.lanes.size() > 8)
                s.lanes.clear();
            if (s.turn == Turn::Arrive && l + 1 < legs.size()) {
                s.stop = true;
                r.stops.append(s.start);
            }
            // Not worth telling the driver: the road merely changes its name, or a roundabout ends.
            const bool quiet = type.startsWith(QLatin1String("exit r")) || (s.turn == Turn::Depart && l > 0)
                               || (s.turn == Turn::Straight
                                   && (type == QLatin1String("new name") || type == QLatin1String("turn")
                                       || type == QLatin1String("notification") || type == QLatin1String("continue")));
            if (quiet && !r.steps.isEmpty())
                continue;
            s.textPlain = maneuverText(s);
            s.text = describe(s, o.value(QStringLiteral("destinations")).toString().section(QLatin1Char(','), 0, 0));
            r.steps.append(s);
        }
    }
    r.pace.append(QPointF(sum, seconds > 0 ? seconds : r.seconds));
    r.summary = QStringList(roads.mid(0, 2)).join(QStringLiteral(", "));
    return r;
}

QVector<Route> Route::allFromOsrm(const QByteArray &json, QString *error)
{
    QVector<Route> out;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    for (const QJsonValue &v : root.value(QStringLiteral("routes")).toArray()) {
        const Route r = routeFromOsrm(v.toObject());
        if (!r.isEmpty())
            out.append(r);
    }
    if (out.isEmpty() && error) {
        const QString why = root.value(QStringLiteral("message")).toString();
        *error = why.isEmpty() ? tr("No route found") : why;
    }
    return out;
}

double Route::secondsAt(double metres) const
{
    for (int i = 1; i < pace.size(); ++i) {
        const QPointF a = pace[i - 1], b = pace[i];
        if (metres < b.x() || i + 1 == pace.size())
            return b.x() > a.x() ? a.y() + (b.y() - a.y()) * qBound(0.0, (metres - a.x()) / (b.x() - a.x()), 1.0) : b.y();
    }
    return 0;
}

int Route::limitAt(double metres) const
{
    int limit = 0;
    for (const auto &l : limits) {
        if (l.first > metres)
            break;
        limit = l.second;
    }
    return limit;
}

int Route::congestionAt(double metres) const
{
    for (const Congestion &c : congestion)
        if (metres >= c.from && metres < c.to)
            return c.level;
    return 0;
}

QByteArray Route::shape(double from, double to) const
{
    QByteArray out;
    qint64 last[2] = {0, 0};
    const auto add = [&](const QPointF &world) {
        const LatLon p = fromWorld(world);
        const qint64 now[2] = {qRound64(p.lat * 1e6), qRound64(p.lon * 1e6)};
        for (int i = 0; i < 2; ++i) {
            const qint64 d = now[i] - last[i];
            quint64 bits = quint64(d) << 1;
            if (d < 0)
                bits = ~bits;
            for (; bits >= 32; bits >>= 5)
                out.append(char((bits & 31) + 32 + 63));
            out.append(char(bits + 63));
            last[i] = now[i];
        }
    };
    from = qBound(0.0, from, metres());
    to = qBound(from, to, metres());
    add(at(from));
    for (int i = segmentAt(from) + 1; i < line.size() && along[i] < to; ++i)
        add(line[i]);
    add(at(to));
    return out;
}

bool Route::addLimits(const QByteArray &json, double from, double to)
{
    const QJsonArray edges = QJsonDocument::fromJson(json).object().value(QStringLiteral("edges")).toArray();
    double km = 0;
    for (const QJsonValue &e : edges)
        km += e.toObject().value(QStringLiteral("length")).toDouble();
    if (km <= 0)
        return false;
    while (!limits.isEmpty() && limits.last().first >= from)
        limits.removeLast();
    double at = from;
    const double scale = (qMin(to, metres()) - from) / km;
    for (const QJsonValue &e : edges) {
        // "unlimited", as on a German motorway, is text: no limit to show.
        const int limit = e.toObject().value(QStringLiteral("speed_limit")).toInt();
        if (limits.isEmpty() || limits.last().second != limit)
            limits.append(qMakePair(at, limit));
        at += e.toObject().value(QStringLiteral("length")).toDouble() * scale;
    }
    limits.append(qMakePair(at, 0)); // unknown from there on, for now
    return true;
}

int Route::segmentAt(double metres) const
{
    const auto it = std::upper_bound(along.constBegin(), along.constEnd(), metres);
    return qBound(0, int(it - along.constBegin()) - 1, line.size() - 2);
}

QPointF Route::at(double metres, double *bearingDeg) const
{
    const int i = segmentAt(metres);
    const double len = along[i + 1] - along[i];
    const double t = len > 0 ? qBound(0.0, (metres - along[i]) / len, 1.0) : 0;
    if (bearingDeg)
        *bearingDeg = bearing(line[i], line[i + 1]);
    return line[i] + (line[i + 1] - line[i]) * t;
}

void RouteFollower::start(const Route &route)
{
    m_route = route;
    m_along = 0;
    m_onRoute = true;
    m_misses = 0;
}

void RouteFollower::update(const LatLon &pos, double accuracy, double course)
{
    if (!active())
        return;
    const QPointF p = toWorld(pos);
    const double metres = worldMetres(pos.lat);
    const double limit = qBound(35.0, accuracy * 1.5, 80.0);

    // Search near where we were first, so that a road crossing the route later does not catch us.
    double best = std::numeric_limits<double>::max(), bestAlong = m_along;
    for (int pass = 0; pass < 2 && best > limit; ++pass) {
        for (int i = 0; i + 1 < m_route.line.size(); ++i) {
            if (pass == 0 && (m_route.along[i + 1] < m_along - 150 || m_route.along[i] > m_along + 600))
                continue;
            const QPointF a = m_route.line[i], d = m_route.line[i + 1] - a;
            const double len2 = QPointF::dotProduct(d, d);
            const double t = len2 > 0 ? qBound(0.0, QPointF::dotProduct(p - a, d) / len2, 1.0) : 0;
            const QPointF off = p - (a + d * t);
            double dist = std::sqrt(QPointF::dotProduct(off, off)) * metres;
            if (course >= 0 && len2 > 0 && std::abs(turnAngle(course, bearing(a, a + d))) > 100)
                dist += 30; // the other carriageway, or the way back
            if (dist < best) {
                best = dist;
                bestAlong = m_route.along[i] + t * (m_route.along[i + 1] - m_route.along[i]);
            }
        }
    }
    m_onRoute = best <= limit;
    if (m_onRoute) {
        m_along = bestAlong;
        m_misses = 0;
    } else {
        ++m_misses;
    }
}

const RouteStep *RouteFollower::next(int skip) const
{
    for (const RouteStep &s : m_route.steps)
        if (s.turn != Turn::Depart && (s.start > m_along + 5 || (s.turn == Turn::Arrive && !s.stop)) && skip-- == 0)
            return &s;
    return nullptr;
}

double RouteFollower::metresToNext() const
{
    const RouteStep *s = next();
    return s ? qMax(0.0, s->start - m_along) : 0;
}

double RouteFollower::secondsLeft() const
{
    return active() ? qMax(0.0, m_route.secondsAt(m_route.metres()) - m_route.secondsAt(m_along)) : 0;
}
