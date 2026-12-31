// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Decides what to say during a drive, and when: each turn well ahead, shortly before,
// and at the turn, earlier the faster we go.
#pragma once

#include "Route.h"

class Guidance
{
public:
    void start(const QString &destination, bool rerouted);
    // After the follower's update(). Returns what to say now; empty: nothing.
    // sayStreets false: speak the manoeuvre only ("Turn left"), not the road name.
    QString update(const RouteFollower &follower, double metresPerSecond, bool miles, bool sayStreets);

    static QString spokenDistance(double metres, bool miles);
    static QString spokenRoad(const QString &road); // "US 90" reads as "U S 90"

private:
    QString m_destination;
    bool m_greet = false;
    double m_step = -1;  // the turn we are talking about, by its place on the route
    int m_said = 0;      // how close we were when we last did: 1 far, 2 near, 3 at it
};
