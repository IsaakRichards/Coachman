// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A route from an OSRM server, and following one: how far along we are, what the
// next turn is, and whether we have left it.
#pragma once

#include "Geo.h"

#include <QByteArray>
#include <QString>
#include <QVector>

struct RouteStep
{
    enum class Turn {
        Depart, Straight, SlightLeft, Left, SharpLeft, SlightRight, Right, SharpRight, UTurn,
        Merge, RampLeft, RampRight, KeepLeft, KeepRight, Roundabout, Arrive
    };
    // A lane before the turn. Its arrows are a set of bits: 1 << Turn.
    struct Lane
    {
        int arrows = 0;
        bool good = false; // leads where we go
    };
    Turn turn = Turn::Straight;
    int exit = 0;     // of a roundabout
    QString exitName; // of a motorway: "12B"
    QString road;     // to follow after the turn
    QString text;     // "Turn left onto Main Street"
    QString textPlain; // the manoeuvre without the road: "Turn left" (for not speaking street names)
    QVector<Lane> lanes; // from left to right; empty if not known or all are good
    double start = 0; // metres from the start of the route
    bool stop = false; // Arrive: at a stop on the way, not at the end
};

struct Route
{
    QVector<QPointF> line;  // in map coordinates
    QVector<double> along;  // metres from the start, for each point
    QVector<RouteStep> steps;
    double seconds = 0;
    QString summary;                   // the main roads: "Scenic Highway, I 10"
    QVector<double> stops;             // metres to each stop on the way
    QVector<QPointF> pace;             // metres and seconds from the start, rising
    QVector<QPair<double, int>> limits; // from so many metres on, this many km/h; 0: unknown

    struct Congestion { double from = 0, to = 0; int level = 0; }; // level 1 slow .. 3 heavy
    QVector<Congestion> congestion; // from live traffic, by metres along; empty if unknown
    int congestionAt(double metres) const; // 0 none, 1 slow .. 3 heavy

    bool isEmpty() const { return line.size() < 2; }
    double metres() const { return along.isEmpty() ? 0 : along.last(); }
    QPointF at(double metres, double *bearingDeg = nullptr) const;
    int segmentAt(double metres) const;

    double secondsAt(double metres) const; // from the start
    int limitAt(double metres) const;      // km/h, 0 if unknown

    static Route fromOsrm(const QByteArray &json, QString *error); // the first one
    static QVector<Route> allFromOsrm(const QByteArray &json, QString *error);

    // Speed limits come separately, for a stretch of the route at a time (Valhalla's
    // trace_attributes): the question's shape, and what to make of the answer.
    QByteArray shape(double from, double to) const; // an encoded polyline
    bool addLimits(const QByteArray &valhalla, double from, double to);
};

class RouteFollower
{
public:
    void start(const Route &route);
    void clear() { m_route = Route(); }
    bool active() const { return !m_route.isEmpty(); }
    const Route &route() const { return m_route; }
    Route &route() { return m_route; }

    // courseDeg: -1 if unknown.
    void update(const LatLon &pos, double accuracyMetres, double courseDeg);

    double along() const { return m_along; }
    bool onRoute() const { return m_onRoute; }
    bool offRoute() const { return m_misses >= 3; } // for long enough to want a new one
    bool arrived() const { return active() && m_route.metres() - m_along < 25; }

    const RouteStep *next(int skip = 0) const; // the coming turn; skip: how many after it
    double metresToNext() const;
    double metresLeft() const { return qMax(0.0, m_route.metres() - m_along); }
    double secondsLeft() const;

private:
    Route m_route;
    double m_along = 0;
    bool m_onRoute = true;
    int m_misses = 0;
};
