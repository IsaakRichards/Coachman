// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Finds places (Photon, or else Nominatim), gets routes to them (OSRM at FOSSGIS) with
// their speed limits (Valhalla at FOSSGIS), follows them and says what to say. All of these
// run on OpenStreetMap data, without an account; none of it goes to Google. Used by the phone's pages and
// by the car screen.
#pragma once

#include "Guidance.h"
#include "MapView.h"

#include <QSettings>
#include <QVariantList>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QTimer;
class GoogleTraffic;
class Cameras;

// What the car screen says during a drive.
struct NavState
{
    bool active = false;
    RouteStep::Turn turn = RouteStep::Turn::Straight;
    QString distance;  // to the turn
    QString text;
    QString then;      // the turn soon after it, if any
    QString minutes, arrival, left;
    QString message;   // instead of all this: "Finding a route…"
    QVector<RouteStep::Lane> lanes; // near a turn, if they matter
    QString speed;     // "35"
    QString speedUnit; // "mph"
    int limit = 0;     // in that unit; 0: unknown
    bool speeding = false;
    int cameraDistance = 0; // metres to a camera ahead, 0: none in range
    int cameraType = 0;     // 1 speed, 2 red-light, 3 average-speed section
    int cameraLimit = 0;    // its limit in the speed unit, 0: unknown
};

// What the car screen shows before a drive: the routes to choose from are on the map.
struct PlanState
{
    struct Option
    {
        QString minutes, distance, via;
        QString delay; // extra time from current traffic ("5 min"), empty if none/unknown
    };
    bool active = false;
    bool asStop = false;    // on the way to where we are going already
    bool canSwitch = false; // between a stop and a new destination
    QString place, detail;
    QString message;        // instead of the options
    QString trafficStatus;  // "Checking traffic…" while asking Google, empty once done/failed
    QVector<Option> options;
    int chosen = 0;
};

class Navigator : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool navigating READ navigating NOTIFY changed)
    Q_PROPERTY(bool hasFix READ hasFix NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString destination READ destination NOTIFY changed)
    Q_PROPERTY(bool demo READ demo WRITE setDemo NOTIFY changed)
    Q_PROPERTY(bool voice READ voice WRITE setVoice NOTIFY changed) // spoken directions
    Q_PROPERTY(bool sayStreets READ sayStreets WRITE setSayStreets NOTIFY changed) // speak road names
    Q_PROPERTY(int colours READ colours WRITE setColours NOTIFY changed) // 0: by the sun, 1: day, 2: night
    Q_PROPERTY(bool avoidTolls READ avoidTolls WRITE setAvoidTolls NOTIFY changed)
    Q_PROPERTY(bool traffic READ traffic WRITE setTraffic NOTIFY changed) // live traffic from Google (experimental)
    Q_PROPERTY(bool routeChoice READ routeChoice WRITE setRouteChoice NOTIFY changed) // offer alternative routes
    Q_PROPERTY(bool cameras READ cameras WRITE setCameras NOTIFY changed) // speed-camera warnings (OSM)
    Q_PROPERTY(bool searching READ searching NOTIFY resultsChanged)
    Q_PROPERTY(QString searchMessage READ searchMessage NOTIFY resultsChanged)
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged)
    Q_PROPERTY(QVariantList places READ places NOTIFY placesChanged) // home, work, then recent ones
public:
    // A place is a map with name, detail, lat and lon; in places(), kind too: home, work or recent.
    Navigator(const QString &tileDir, QNetworkAccessManager *net, QSettings *settings, QObject *parent = nullptr);

    MapView *map() { return &m_map; }
    bool navigating() const { return m_follower.active(); }
    bool hasFix() const { return m_map.hasFix(); }
    QString message() const { return m_message; }
    QString destination() const { return m_destination.value(QStringLiteral("name")).toString(); }
    bool demo() const { return m_demo; }
    void setDemo(bool on);
    bool voice() const;
    void setVoice(bool on);
    bool sayStreets() const;
    void setSayStreets(bool on);
    int colours() const;
    void setColours(int mode);
    bool avoidTolls() const;
    void setAvoidTolls(bool on);
    bool traffic() const;
    void setTraffic(bool on);
    bool routeChoice() const;
    void setRouteChoice(bool on);
    bool cameras() const;
    void setCameras(bool on);
    bool moving() const { return m_speed > 2.5; } // no time to type
    bool searching() const { return m_searching; }
    QString searchMessage() const { return m_searchMessage; }
    QVariantList results() const { return m_results; }
    QVariantList places() const;
    NavState state() const;
    PlanState plan() const;

    // Before a drive: finds the routes to a place, to choose one.
    void planRoute(const QVariantMap &place, bool asStop);
    void switchPlan(); // from a stop to a new destination, or back
    void choosePlan(int index);
    void startPlan();
    void cancelPlan();

    struct Category
    {
        const char *key, *label, *single; // "gas", "Gas", what to call one without a name
        const char *tags;                 // in OpenStreetMap
        const char *kinds;                // in the map's tiles
    };
    static const QVector<Category> &categories();
    void searchNearby(int category); // around us, or along the route

    // done: the text is complete. Until then only a service made for unfinished words is asked.
    Q_INVOKABLE void search(const QString &text, bool done = true);
    Q_INVOKABLE void go(const QVariantMap &place);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void save(const QString &kind, const QVariantMap &place); // home or work
    Q_INVOKABLE void forget(const QVariantMap &place);

    // Tests feed a server's answers in directly.
    void useRoute(const QByteArray &osrm);
    void usePlan(const QByteArray &osrm);
    void useLimits(const QByteArray &valhalla, double from, double to) { m_follower.route().addLimits(valhalla, from, to); }
    static QVariantList parsePhoton(const QByteArray &json);
    static QVariantList parseNominatim(const QByteArray &json);
    static QString distanceText(double metres, bool miles);

public slots:
    void setPosition(double lat, double lon, double accuracy, double course, double speed);

signals:
    void changed();
    void resultsChanged();
    void placesChanged();
    void planChanged();
    void speak(const QString &text);
    void logLine(const QString &line);
    void cameraAlert(); // a camera just came into warning range (play a chime once)

private:
    void applyFix(const LatLon &pos, double accuracy, double course, double speed);
    void requestRoute();
    void requestPlan();
    void askTraffic(); // live-traffic factor for the current trip, applied to the ETA
    void updateCameras(); // nearest camera ahead -> warning state + chime, from the current fix
    void requestLimits();
    void adopt(const Route &route, bool rerouted);
    void remember(const QVariantMap &place);
    QUrl routeUrl(const QVector<LatLon> &points, int alternatives) const;
    // Sends a route query: the normal OSRM server, or Valhalla with tolls avoided when
    // that is asked for (Valhalla's osrm output format parses with Route::fromOsrm).
    QNetworkReply *sendRoute(const QVector<LatLon> &points, int alternatives);
    void ask(const QNetworkRequest &request, const std::function<void(bool ok, const QByteArray &)> &answer);
    void askNominatim(const QString &query, double degrees, const QString &unnamed, const QStringList &kinds);
    void askTiles(const QStringList &kinds, const QString &unnamed);
    void showResults(const QVariantList &found, const QString &unnamed, bool nearby);
    void updateColours();
    void demoStep();
    void setMessage(const QString &text);
    void prefetchAlong();

    QNetworkAccessManager *m_net;
    QSettings *m_settings;
    RouteFollower m_follower;
    TileStore m_tiles;
    MapView m_map;
    QTimer *m_demoTimer;

    LatLon m_pos;
    double m_course = -1, m_speed = -1, m_accuracy = 0;
    QVariantMap m_destination;
    QVector<QVariantMap> m_stops; // on the way there, those still to come
    Guidance m_guidance;
    double m_limitsTo = 0;     // metres of the route whose limits are in or asked for
    qint64 m_limitsRetryMs = 0;
    int m_limitsRequest = 0;

    bool m_planning = false;
    bool m_planAsStop = false;
    QVariantMap m_planPlace;
    QVector<Route> m_plans;
    int m_planChosen = 0;
    QString m_planMessage;
    int m_planRequest = 0;
    bool m_wantRoute = false; // as soon as there is a position
    int m_routeRequest = 0;
    bool m_tollFallback = false; // toll-free (Valhalla) routing failed; use the normal router this trip
    GoogleTraffic *m_traffic = nullptr;
    Cameras *m_cameras = nullptr;
    int m_camDist = 0, m_camType = 0, m_camLimit = 0; // current warning; m_camLimit in km/h
    QString m_camWarnKey;                             // identity of the warned camera, for one chime
    double m_trafficFactor = 1.0; // multiplies the free-flow time to the live one, when known
    double m_planFactor = 1.0;    // same, for the routes shown to choose from before a drive
    double m_planJamDelay = 0;    // seconds of delay from the jams spread along the whole route
    bool m_planTrafficBusy = false; // a traffic request for the plan is in flight
    bool m_routing = false;
    qint64 m_lastRouteMs = 0;
    QString m_message;
    bool m_demo = false;
    double m_demoAlong = 0;

    int m_searchRequest = 0;
    bool m_searching = false;
    QString m_searchMessage;
    QVariantList m_results;
};
