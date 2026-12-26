// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Drives through Zürich on stored tiles, checks the guidance and saves pictures.
//   coachman-map-test <tests/data> <directory for the pictures>
#include "CarScreen.h"

#include "coachman/Protobuf.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdio>

static int g_failed = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++g_failed;                                                        \
            std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #cond);     \
        }                                                                      \
    } while (0)

template <typename F> static bool waitFor(F done, int ms = 20000)
{
    QElapsedTimer t;
    t.start();
    // Asked once more after a yes, it might start something new and say no.
    while (!done()) {
        if (t.elapsed() >= ms)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return true;
}

static QByteArray read(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static void testGeo()
{
    LatLon a, b;
    a.lat = 30.4213; a.lon = -87.2169; // Pensacola
    b.lat = 30.6954; b.lon = -88.0399; // Mobile
    CHECK(qAbs(distanceMetres(a, b) - 84500) < 1500);
    const LatLon back = fromWorld(toWorld(a));
    CHECK(qAbs(back.lat - a.lat) < 1e-9 && qAbs(back.lon - a.lon) < 1e-9);
    CHECK(turnAngle(350, 10) == 20 && turnAngle(10, 350) == -20);
    CHECK(Navigator::distanceText(100, true) == "350 ft" && Navigator::distanceText(3000, true) == "1.9 mi");
    CHECK(Navigator::distanceText(430, false) == "450 m" && Navigator::distanceText(25000, false) == "25 km");
}

static void testTile(const QDir &data)
{
    VectorTile t;
    CHECK(VectorTile::decode(qUncompress(read(data.filePath("tiles/14/8580/5737"))), &t));
    CHECK(!t.fills[VectorTile::Water].isEmpty() && !t.fills[VectorTile::Building].isEmpty());
    CHECK(t.roads[VectorTile::Minor].size() > 100);
    bool found = false;
    for (const VectorTile::RoadName &n : t.names)
        found = found || n.text == QString::fromUtf8("Bahnhofstrasse");
    CHECK(found);
    // Broken data must do no harm.
    const QByteArray whole = qUncompress(read(data.filePath("tiles/14/8580/5737")));
    for (int cut = 1; cut < whole.size(); cut += whole.size() / 23) {
        VectorTile u, v;
        VectorTile::decode(whole.left(cut), &u);
        VectorTile::decode(whole.mid(cut), &v);
    }
}

static void testFollower(const Route &route)
{
    CHECK(route.steps.size() > 5 && route.steps.first().turn == RouteStep::Turn::Depart);
    CHECK(route.steps.last().turn == RouteStep::Turn::Arrive);
    CHECK(qAbs(route.metres() - 3515) < 20);
    RouteFollower f;
    f.start(route);
    double last = 0;
    for (double m = 0; m < route.metres() - 30; m += 13) {
        double course;
        LatLon p = fromWorld(route.at(m, &course));
        p.lat += 0.00005; // GPS is never quite right
        f.update(p, 8, course);
        CHECK(f.onRoute() && !f.offRoute());
        CHECK(f.along() >= last - 12 && qAbs(f.along() - m) < 20);
        last = f.along();
        CHECK(f.next() && f.metresToNext() >= 0);
    }
    CHECK(!f.arrived());
    f.update(fromWorld(route.line.last()), 8, -1);
    CHECK(f.arrived());

    f.start(route);
    LatLon away = fromWorld(route.at(900));
    away.lat += 0.002;
    for (int i = 0; i < 3; ++i)
        f.update(away, 8, -1);
    CHECK(f.offRoute());
    f.update(fromWorld(route.at(1500)), 8, -1); // and back again further on
    CHECK(!f.offRoute() && qAbs(f.along() - 1500) < 5);
    QString error;
    CHECK(Route::fromOsrm("{\"code\":\"NoRoute\",\"message\":\"Impossible\"}", &error).isEmpty() && error == "Impossible");
    CHECK(Route::fromOsrm("junk", &error).isEmpty() && !error.isEmpty());
}

// A second route, a stop on the way, lanes and an exit, made out of the first.
static QByteArray variant(const QByteArray &osrm, bool stop)
{
    QJsonObject root = QJsonDocument::fromJson(osrm).object();
    QJsonObject route = root["routes"].toArray().first().toObject();
    QJsonArray legs = route["legs"].toArray(), steps = legs[0].toObject()["steps"].toArray();
    const auto lane = [](const char *arrow, bool valid) {
        return QJsonObject{{"valid", valid}, {"indications", QJsonArray{arrow}}};
    };
    QJsonObject second = steps[6].toObject();
    second["intersections"] = QJsonArray{QJsonObject{
        {"lanes", QJsonArray{lane("left", true), lane("slight left", true), lane("straight", false), lane("right", false)}}}};
    steps[6] = second;
    QJsonObject leg = legs[0].toObject();
    leg["steps"] = steps;
    leg["summary"] = "Seilergraben, Hirschengraben";
    legs[0] = leg;
    if (stop) { // cut the leg in two
        QJsonArray one, two;
        for (int i = 0; i < steps.size(); ++i)
            (i < 4 ? one : two).append(steps[i]);
        one.append(QJsonObject{{"distance", 0}, {"duration", 0}, {"name", ""}, {"maneuver", QJsonObject{{"type", "arrive"}}}});
        two.prepend(QJsonObject{{"distance", 0}, {"duration", 0}, {"name", ""}, {"maneuver", QJsonObject{{"type", "depart"}}}});
        legs = QJsonArray{QJsonObject{{"steps", one}}, QJsonObject{{"steps", two}}};
    }
    route["legs"] = legs;
    QJsonArray routes{route};
    if (!stop) {
        QJsonObject slow = route;
        slow["duration"] = route["duration"].toDouble() * 1.4;
        slow["legs"] = QJsonArray{QJsonObject{{"steps", steps}, {"summary", "Limmatquai"}}};
        routes.append(slow);
    }
    root["routes"] = routes;
    return QJsonDocument(root).toJson();
}

// The tiles here have no shops: adds a layer of them to one, as a map tile has it.
static QByteArray withShops(const QByteArray &tile)
{
    using coachman::PbWriter;
    const auto packed = [](const std::vector<unsigned> &numbers) {
        std::string out;
        for (unsigned n : numbers) {
            for (; n >= 128; n >>= 7)
                out += char(n | 128);
            out += char(n);
        }
        return out;
    };
    PbWriter layer;
    layer.uint(15, 2).string(1, "poi");
    std::vector<std::string> values{"restaurant", "cafe"};
    for (unsigned i = 0; i < 14; ++i) {
        PbWriter f;
        std::vector<unsigned> tags{0, i % 3 ? 0u : 1u};
        if (i != 5) { // one without a name
            values.push_back("Shop " + std::to_string(i));
            tags.push_back(1);
            tags.push_back(unsigned(values.size()) - 1);
        }
        f.string(2, packed(tags)).uint(3, 1).string(4, packed({9, 2 * (200 + 250 * i), 2 * (3900 - 200 * i)}));
        layer.message(2, f);
    }
    layer.string(3, "class").string(3, "name");
    for (const std::string &v : values)
        layer.message(4, PbWriter().string(1, v));
    layer.uint(5, 4096);
    PbWriter whole;
    whole.message(3, layer);
    return tile + QByteArray(reinterpret_cast<const char *>(whole.data().data()), int(whole.data().size()));
}

static void testRoutes(const QByteArray &osrm)
{
    QString error;
    const QVector<Route> two = Route::allFromOsrm(variant(osrm, false), &error);
    CHECK(two.size() == 2 && two[0].summary == "Seilergraben, Hirschengraben" && two[1].seconds > two[0].seconds);
    int withLanes = 0;
    for (const RouteStep &s : two[0].steps)
        if (!s.lanes.isEmpty()) {
            ++withLanes;
            CHECK(s.lanes.size() == 4 && s.lanes[0].good && !s.lanes[3].good);
            CHECK(s.lanes[1].arrows == 1 << int(RouteStep::Turn::SlightLeft));
        }
    CHECK(withLanes == 1);

    Route r = Route::fromOsrm(variant(osrm, true), &error);
    CHECK(r.stops.size() == 1 && r.stops[0] > 100 && r.stops[0] < r.metres() - 100);
    RouteFollower f;
    f.start(r);
    bool toStop = false, past = false;
    for (double m = 0; m < r.metres(); m += 10) {
        f.update(fromWorld(r.at(m)), 5, -1);
        const RouteStep *next = f.next();
        CHECK(next);
        toStop = toStop || (next && next->stop);
        past = past || (m > r.stops[0] + 20 && next && !next->stop);
    }
    CHECK(toStop && past);
    CHECK(qAbs(r.secondsAt(r.metres()) - r.seconds) < 5 && r.secondsAt(0) == 0);

    // The shape asked about, and what Valhalla answers.
    CHECK(r.shape(0, 500).size() > 20 && r.shape(0, r.metres()).size() > r.shape(0, 500).size());
    CHECK(r.addLimits("{\"units\":\"kilometers\",\"edges\":[{\"speed_limit\":56,\"length\":0.5},{\"speed_limit\":56,\"length\":0.3},"
                      "{\"speed_limit\":72,\"length\":0.2},{\"length\":0.1},{\"speed_limit\":\"unlimited\",\"length\":0.1}]}", 0, 1200));
    CHECK(r.limitAt(100) == 56 && r.limitAt(799) == 56 && r.limitAt(900) == 72 && r.limitAt(1050) == 0 && r.limitAt(3000) == 0);
    CHECK(!r.addLimits("{\"error\":\"no\"}", 0, 100) && r.limitAt(900) == 72);
}

static void testVoice(const QByteArray &osrm)
{
    QString error;
    const Route r = Route::fromOsrm(variant(osrm, false), &error);
    RouteFollower f;
    f.start(r);
    Guidance g;
    g.start("Joe's", false);
    QStringList said;
    for (double m = 0; m < r.metres() - 26; m += 12) {
        f.update(fromWorld(r.at(m)), 5, -1);
        const QString text = g.update(f, 12, true, true);
        if (!text.isEmpty()) {
            said << text;
            std::fprintf(stderr, "  %5.0f m: %s\n", m, qPrintable(text));
        }
    }
    CHECK(said.first().startsWith("Starting route to Joe's."));
    CHECK(said.filter("use the left 2 lanes to").size() == 1);
    CHECK(said.last().contains("arrive at Joe's") && said.last().startsWith("In "));
    int turns = 0;
    for (const RouteStep &s : r.steps)
        turns += s.turn != RouteStep::Turn::Depart;
    CHECK(said.size() > turns && said.size() <= 3 * turns);

    CHECK(Guidance::spokenRoad("US 90") == "U S 90" && Guidance::spokenRoad("FL 289") == "Florida 289");
    CHECK(Guidance::spokenRoad("NE 5th St") == "Northeast 5th Street" && Guidance::spokenRoad("St. Mary Ave") == "St. Mary Avenue");
    CHECK(Guidance::spokenDistance(152, true) == "500 feet" && Guidance::spokenDistance(400, true) == "a quarter mile");
    CHECK(Guidance::spokenDistance(5000, true) == "3 miles" && Guidance::spokenDistance(300, false) == "300 meters");
}

static void testSun()
{
    LatLon p;
    p.lat = 30.42; p.lon = -87.22;
    CHECK(qAbs(sunElevation(p, 1797962400) - 36) < 1.5);  // 22 December 2026, 18:00 UTC: noon in Pensacola
    CHECK(sunElevation(p, 1797919200) < -50);             // midnight there
}

static void testPlaces(QSettings *settings, Navigator *nav)
{
    const QVariantList found = Navigator::parsePhoton(
        "{\"features\":[{\"geometry\":{\"coordinates\":[-87.21,30.42]},\"properties\":{\"name\":\"Joe's\","
        "\"housenumber\":\"12\",\"street\":\"Main Street\",\"city\":\"Pensacola\",\"state\":\"Florida\"}},"
        "{\"geometry\":{\"coordinates\":[1,2]},\"properties\":{\"housenumber\":\"5\",\"street\":\"Oak Road\"}},"
        "{\"geometry\":{\"coordinates\":[1]},\"properties\":{\"name\":\"broken\"}}]}");
    CHECK(found.size() == 2);
    CHECK(found[0].toMap()["name"] == "Joe's" && found[0].toMap()["detail"] == "12 Main Street, Pensacola, Florida");
    CHECK(found[0].toMap()["lat"].toDouble() == 30.42 && found[1].toMap()["name"] == "5 Oak Road");
    const QVariantList second = Navigator::parseNominatim(
        "[{\"lat\":\"30.4234983\",\"lon\":\"-87.2068055\",\"category\":\"amenity\",\"type\":\"fuel\",\"name\":\"BP\","
        "\"address\":{\"house_number\":\"900\",\"road\":\"East Cervantes Street\",\"city\":\"Pensacola\",\"state\":\"Florida\"}},"
        "{\"lat\":\"30.4\",\"lon\":\"-87.2\",\"category\":\"amenity\",\"name\":\"\"},{\"name\":\"nowhere\"}]");
    CHECK(second.size() == 2 && second[0].toMap()["name"] == "BP");
    CHECK(second[0].toMap()["detail"] == "900 East Cervantes Street, Pensacola, Florida" && second[1].toMap()["name"] == "");
    nav->go(found[0].toMap());
    nav->go(found[1].toMap());
    nav->go(found[0].toMap()); // moves to the front, once
    nav->save("home", found[1].toMap());
    settings->sync();
    CHECK(nav->places().size() == 3);
    CHECK(nav->places()[0].toMap()["kind"] == "home" && nav->places()[1].toMap()["name"] == "Joe's");
    nav->stop();
    CHECK(nav->destination().isEmpty() && nav->message().isEmpty());
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QDir data(argc > 1 ? argv[1] : "tests/data"), out(argc > 2 ? argv[2] : ".");
    out.mkpath(".");
    const QByteArray osrm = read(data.filePath("osrm-zurich.json"));
    testGeo();
    testTile(data);
    QString error;
    const Route route = Route::fromOsrm(osrm, &error);
    CHECK(!route.isEmpty());
    testFollower(route);
    testRoutes(osrm);
    testVoice(osrm);
    testSun();

    QTemporaryDir temp;
    QSettings settings(temp.path() + "/settings.ini", QSettings::IniFormat);
    settings.setValue("map/colours", 2); // night, whenever this runs
    const QDir tiles(temp.path() + "/tiles");
    QDirIterator it(data.filePath("tiles"), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString from = it.next(), to = tiles.filePath(QDir(data.filePath("tiles")).relativeFilePath(from));
        QDir().mkpath(QFileInfo(to).path());
        QByteArray tile = read(from);
        if (to.endsWith("14/8580/5737"))
            tile = qCompress(withShops(qUncompress(tile)));
        QFile f(to);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(tile) == tile.size());
    }
    Navigator nav(tiles.path(), nullptr, &settings);
    testPlaces(&settings, &nav);

    CarScreen screen;
    const QSize size(800, 480);
    screen.setNavigator(&nav);
    screen.setDisplay(size, QSize(0, 0), size);
    QImage image(size, QImage::Format_RGB32);
    const auto save = [&](const char *name) { CHECK(image.save(out.filePath(name))); };
    const auto press = [&](CarScreen::Button b) {
        const QPointF c = screen.buttonRect(b).center();
        screen.touch(CarScreen::Touch::Down, int(c.x()), int(c.y()));
        screen.touch(CarScreen::Touch::Up, int(c.x()), int(c.y()));
    };
    // Paints as in the car until the ground for this place is there.
    const auto settle = [&](double seconds) {
        for (int i = 0; i < 12; ++i) {
            nav.map()->advanceBy(seconds / 12);
            screen.paint(&image);
        }
        CHECK(waitFor([&] {
            screen.paint(&image);
            return nav.map()->groundReady();
        }));
    };

    // The same from far away, where these tests lack tiles.
    const auto settleFar = [&] {
        waitFor([&] {
            nav.map()->advanceBy(0.1);
            screen.paint(&image);
            return false;
        }, 1200);
    };

    screen.setPage(CarScreen::Page::Maps);
    screen.paint(&image); // nothing known yet: must not crash
    save("map-waiting.png");
    double course = 0;
    LatLon at = fromWorld(route.at(700, &course));
    nav.setPosition(at.lat, at.lon, 6, -1, 0);
    settle(6);
    save("map-parked.png");

    press(CarScreen::WhereTo);
    CHECK(screen.page() == CarScreen::Page::Places);
    screen.paint(&image);
    save("map-places.png");

    // Typing, which only works while the car stands still.
    press(CarScreen::SearchField);
    CHECK(screen.page() == CarScreen::Page::Keyboard);
    for (char c : {'j', 'o', 'e'})
        press(CarScreen::Button(CarScreen::Key0 + QString("1234567890qwertyuiopasdfghjkl'zxcvbnm-&.").indexOf(c)));
    screen.paint(&image);
    save("search-typing.png");
    nav.setPosition(at.lat, at.lon, 6, course, 12);
    CHECK(screen.buttonRect(CarScreen::DoSearch).isEmpty());
    screen.paint(&image);
    save("search-driving.png");
    nav.setPosition(at.lat, at.lon, 6, -1, 0);
    CHECK(!screen.buttonRect(CarScreen::DoSearch).isEmpty());
    press(CarScreen::Back);
    CHECK(screen.page() == CarScreen::Page::Places);

    // Without a network, places come from the tiles.
    press(CarScreen::Button(CarScreen::Category0 + 1));
    CHECK(screen.page() == CarScreen::Page::Results && nav.searching());
    CHECK(waitFor([&] { return !nav.searching(); }));
    CHECK(nav.results().size() > 5 && !nav.results()[0].toMap()["distance"].toString().isEmpty());
    screen.paint(&image);
    save("search-results.png");
    const QString firstName = nav.results()[0].toMap()["name"].toString();
    press(CarScreen::MoreDown);
    press(CarScreen::MoreUp);
    press(CarScreen::Button(CarScreen::Result0));
    CHECK(screen.page() == CarScreen::Page::Plan && nav.plan().place == firstName && !nav.plan().asStop);
    CHECK(nav.plan().options.isEmpty() && !nav.plan().message.isEmpty());
    press(CarScreen::StartRoute); // not yet
    CHECK(screen.page() == CarScreen::Page::Plan);
    nav.usePlan(variant(osrm, false));
    CHECK(nav.plan().options.size() == 2 && nav.plan().chosen == 0);
    settleFar();
    save("plan.png");
    press(CarScreen::Button(CarScreen::Option0 + 1));
    CHECK(nav.plan().chosen == 1);
    press(CarScreen::Back);
    CHECK(screen.page() == CarScreen::Page::Results && !nav.plan().active && nav.map()->following());
    press(CarScreen::Button(CarScreen::Result0));
    nav.usePlan(variant(osrm, false));
    press(CarScreen::StartRoute);
    CHECK(screen.page() == CarScreen::Page::Maps && nav.navigating() && nav.destination() == firstName);
    settle(4);

    // A stop on the way.
    press(CarScreen::WhereTo);
    press(CarScreen::Button(CarScreen::Category0 + 2));
    CHECK(waitFor([&] { return !nav.searching(); }));
    CHECK(!nav.results().isEmpty());
    press(CarScreen::Button(CarScreen::Result0));
    CHECK(nav.plan().asStop && nav.navigating());
    nav.usePlan(variant(osrm, true));
    settleFar();
    save("plan-stop.png");
    press(CarScreen::StartRoute);
    CHECK(nav.navigating() && nav.destination() == firstName);
    screen.setPage(CarScreen::Page::Maps);
    press(CarScreen::Overview);
    CHECK(nav.map()->overview());
    settleFar();
    save("map-overview.png");
    press(CarScreen::Recenter);
    CHECK(!nav.map()->overview());
    const bool voice = nav.voice();
    press(CarScreen::Mute);
    CHECK(nav.voice() != voice);
    press(CarScreen::Mute);
    press(CarScreen::EndRoute);
    CHECK(!nav.navigating());

    int spoken = 0;
    QObject::connect(&nav, &Navigator::speak, [&] { ++spoken; });
    nav.go({{"name", "Hottingerplatz"}, {"lat", 47.369}, {"lon", 8.556}});
    CHECK(!nav.message().isEmpty() && !nav.navigating());
    screen.paint(&image);
    save("map-finding.png");
    nav.useRoute(variant(osrm, false));
    nav.useLimits("{\"edges\":[{\"speed_limit\":40,\"length\":3.5}]}", 0, 3500);
    CHECK(nav.navigating() && nav.state().active && !nav.state().text.isEmpty());

    QElapsedTimer clock;
    int frames = 0;
    double painting = 0;
    for (double m = 700; m < 2100; m += 12) {
        at = fromWorld(route.at(m, &course));
        nav.setPosition(at.lat, at.lon, 5, course, 12);
        for (int i = 0; i < 4; ++i) {
            nav.map()->advanceBy(0.25);
            clock.start();
            screen.paint(&image);
            painting += double(clock.nsecsElapsed()) / 1e6;
            ++frames;
            QCoreApplication::processEvents();
        }
        if (m == 1168) {
            settle(0.1);
            save("map-lanes.png");
            CHECK(nav.state().lanes.size() == 4);
        }
        if (m == 1048) {
            settle(0.1);
            save("map-driving.png");
            nav.setColours(1);
            settle(0.1);
            save("map-day.png");
            screen.setPage(CarScreen::Page::Home);
            settle(1);
            save("dash-day.png");
            nav.setColours(2);
            settle(0.1);
            save("dash-driving.png");
            screen.setPage(CarScreen::Page::Maps);
        }
    }
    std::printf("%.1f ms per frame of the moving map\n", painting / frames);
    CHECK(spoken > 3);
    settle(0.1);
    save("map-driving-2.png");

    screen.touch(CarScreen::Touch::Down, 600, 200);
    screen.touch(CarScreen::Touch::Move, 560, 260);
    screen.touch(CarScreen::Touch::Move, 520, 300);
    screen.touch(CarScreen::Touch::Up, 520, 300);
    CHECK(!nav.map()->following());
    settle(0.1);
    save("map-panned.png");
    press(CarScreen::ZoomOut);
    press(CarScreen::Recenter);
    CHECK(nav.map()->following());
    settle(6);

    at = fromWorld(route.line.last());
    nav.setPosition(at.lat, at.lon, 5, -1, 0);
    CHECK(!nav.navigating() && !nav.message().isEmpty()); // arrived
    nav.useRoute(osrm);
    CHECK(nav.navigating());
    press(CarScreen::EndRoute);
    CHECK(!nav.navigating());
    screen.setPage(CarScreen::Page::Home);
    settle(1);
    save("dash.png");
    press(CarScreen::OpenMap);
    CHECK(screen.page() == CarScreen::Page::Maps);
    // The menu at the bottom: every button is on the page, and none on another.
    const LatLon begin = fromWorld(Route::fromOsrm(osrm, nullptr).at(0));
    nav.setPosition(begin.lat, begin.lon, 6, -1, 0);
    NowPlaying np;
    np.available = np.playing = np.canNext = np.canPrevious = true;
    np.player = "SimpMusic";
    np.title = "A Song With Quite a Long Title Indeed";
    np.artist = "The Band";
    np.album = "The Album";
    np.lengthMs = 200000;
    np.positionMs = 60000;
    screen.setNowPlaying(np);
    const auto check = [&](const char *name) {
        settleFar();
        save(name);
        const QRectF home = screen.buttonRect(CarScreen::NavHome);
        CHECK(home.bottom() == image.height() && home.top() > image.height() * 0.8);
        QVector<QRectF> all;
        for (int b = CarScreen::Previous; b < CarScreen::Key0 + 40; ++b) {
            const QRectF r = screen.buttonRect(CarScreen::Button(b));
            if (r.isEmpty() || b == CarScreen::OpenMap)
                continue; // that lies under the others
            CHECK(QRectF(0, 0, image.width(), home.top()).contains(r));
            for (const QRectF &o : all)
                CHECK(!o.intersects(r));
            all.append(r);
        }
        CHECK(!all.isEmpty());
    };
    screen.setMenuAtBottom(true);
    screen.setPage(CarScreen::Page::Home);
    check("bottom-dash.png");
    screen.setMapOnHome(false);
    CHECK(screen.buttonRect(CarScreen::OpenMap).isEmpty());
    check("bottom-home.png");
    screen.setMapOnHome(true);
    screen.setPage(CarScreen::Page::Music);
    check("bottom-music.png");
    screen.setPage(CarScreen::Page::Places);
    check("bottom-places.png");
    press(CarScreen::SearchField);
    check("bottom-keyboard.png");
    press(CarScreen::Back);
    press(CarScreen::Button(CarScreen::Category0 + 1));
    CHECK(waitFor([&] { return !nav.searching(); }));
    check("bottom-results.png");
    press(CarScreen::Button(CarScreen::Result0));
    QJsonObject three = QJsonDocument::fromJson(variant(osrm, false)).object();
    QJsonArray routes = three["routes"].toArray();
    routes.append(routes[1]);
    three["routes"] = routes;
    nav.usePlan(QJsonDocument(three).toJson());
    check("bottom-plan.png");
    press(CarScreen::StartRoute);
    nav.useLimits("{\"edges\":[{\"speed_limit\":40,\"length\":3.5}]}", 0, 3500);
    check("bottom-driving.png");
    press(CarScreen::WhereTo);
    press(CarScreen::Button(CarScreen::Category0 + 1));
    CHECK(waitFor([&] { return !nav.searching(); }));
    press(CarScreen::Button(CarScreen::Result0));
    nav.usePlan(QJsonDocument(three).toJson());
    CHECK(screen.page() == CarScreen::Page::Plan && nav.plan().asStop && nav.plan().options.size() == 3);
    check("bottom-plan-stop.png");
    press(CarScreen::Back);
    press(CarScreen::NavHome);
    check("bottom-dash-driving.png");
    screen.setMenuAtBottom(false);
    screen.setMapOnHome(false);
    settleFar();
    save("home-plain.png");
    screen.setPage(CarScreen::Page::Music);
    settleFar();
    save("music-left.png");
    std::printf("%d failed\n", g_failed);
    return g_failed ? 1 : 0;
}
