// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Draws the car screen, presses its buttons, encodes it, and drives a pretend
// music player over D-Bus.  coachman-carui-test <directory for the pictures>
#include "AppScreen.h"
#include "CarScreen.h"
#include "MediaPlayer.h"
#include "VideoSource.h"

#include <QCoreApplication>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QNetworkAccessManager>
#include <QPainter>
#include <QSettings>

#include <cstdio>

static int g_failed = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++g_failed;                                                        \
            std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #cond);     \
        }                                                                      \
    } while (0)

template <typename F> static bool waitFor(F done, int ms = 3000)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

class FakePlayer : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ status)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(bool CanGoNext READ yes)
    Q_PROPERTY(bool CanGoPrevious READ no)
    Q_PROPERTY(qlonglong Position READ position)
public:
    FakePlayer(QObject *parent, QDBusConnection bus) : QDBusAbstractAdaptor(parent), m_bus(bus) {}
    QString status() const { return playing ? QStringLiteral("Playing") : QStringLiteral("Paused"); }
    QVariantMap metadata() const
    {
        QVariantMap m;
        m.insert(QStringLiteral("mpris:trackid"), QVariant::fromValue(QDBusObjectPath("/t/1")));
        m.insert(QStringLiteral("xesam:title"), title);
        m.insert(QStringLiteral("xesam:artist"), QStringList{QStringLiteral("One"), QStringLiteral("Two")});
        m.insert(QStringLiteral("mpris:length"), qlonglong(200) * 1000000);
        m.insert(QStringLiteral("mpris:artUrl"), art);
        return m;
    }
    bool yes() const { return true; }
    bool no() const { return false; }
    qlonglong position() const { return 61000000; }
    void announce(const QVariantMap &changed)
    {
        QDBusMessage s = QDBusMessage::createSignal("/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
                                                    "PropertiesChanged");
        s << QStringLiteral("org.mpris.MediaPlayer2.Player") << changed << QStringList();
        m_bus.send(s);
    }
    bool playing = false;
    int nexts = 0;
    QString title = QStringLiteral("First song");
    QString art;
public slots:
    void Play() { set(true); }
    void Pause() { set(false); }
    void set(bool on)
    {
        playing = on;
        announce({{QStringLiteral("PlaybackStatus"), status()}});
    }
    void Next()
    {
        ++nexts;
        title = QStringLiteral("Second song");
        announce({{QStringLiteral("Metadata"), metadata()}});
    }
    void Previous() {}

private:
    QDBusConnection m_bus;
};

class FakeRoot : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(QString Identity READ identity)
public:
    explicit FakeRoot(QObject *parent) : QDBusAbstractAdaptor(parent) {}
    QString identity() const { return QStringLiteral("Balladeer"); }
};

static QImage picture(CarScreen &s, const QSize &size)
{
    QImage img(size, QImage::Format_RGB32);
    s.paint(&img);
    return img;
}

static void press(CarScreen &s, CarScreen::Button b, qreal scale = 1, QPointF offset = QPointF())
{
    const QPointF c = (s.buttonRect(b).center() - offset) * scale;
    s.touch(CarScreen::Touch::Down, int(c.x()), int(c.y()));
    s.touch(CarScreen::Touch::Up, int(c.x()), int(c.y()));
}

static void testScreen(const QDir &out, const QImage &art)
{
    CarScreen s;
    int plays = 0, nexts = 0, previouses = 0;
    QObject::connect(&s, &CarScreen::playPause, [&] { ++plays; });
    QObject::connect(&s, &CarScreen::next, [&] { ++nexts; });
    QObject::connect(&s, &CarScreen::previous, [&] { ++previouses; });

    const QSize sizes[] = {QSize(800, 480), QSize(1280, 720), QSize(1920, 1080)};
    s.setDisplay(sizes[0], QSize(0, 0), sizes[0]);
    CHECK(picture(s, sizes[0]).save(out.filePath("home-empty.png")));
    press(s, CarScreen::PlayPause);
    CHECK(plays == 0); // there is nothing to play

    NowPlaying np;
    np.available = np.playing = np.canNext = true;
    np.player = QStringLiteral("Balladeer");
    np.title = QStringLiteral("A Song With Rather a Long Name That Goes On");
    np.artist = QStringLiteral("The Travelling Coachmen");
    np.album = QStringLiteral("Post Road");
    np.lengthMs = 225000;
    np.positionMs = 83000;
    s.setNowPlaying(np);
    s.setArt(art);
    for (const QSize &size : sizes) {
        s.setDisplay(size, QSize(0, 0), QSize(800, 480)); // touches in other units than the picture
        const qreal scale = 800.0 / size.width();
        s.setPage(CarScreen::Page::Home);
        CHECK(picture(s, size).save(out.filePath(QStringLiteral("home-%1.png").arg(size.width()))));
        press(s, CarScreen::OpenMusic, scale); // its middle is not a control
        CHECK(s.page() == CarScreen::Page::Music || size.width() != 800);
        s.setPage(CarScreen::Page::Home);
        press(s, CarScreen::NavMusic, 1.0 * 800 / size.width(), QPointF());
        CHECK(picture(s, size).save(out.filePath(QStringLiteral("music-%1.png").arg(size.width()))));
    }

    s.setDisplay(sizes[0], QSize(0, 0), QSize());
    for (CarScreen::Page page : {CarScreen::Page::Home, CarScreen::Page::Music}) {
        s.setPage(page);
        plays = nexts = previouses = 0;
        press(s, CarScreen::PlayPause);
        press(s, CarScreen::Next);
        press(s, CarScreen::Previous); // disabled
        CHECK(plays == 1 && nexts == 1 && previouses == 0);
        CHECK(s.page() == page);
    }
    // sliding off a button cancels it
    const QPointF c = s.buttonRect(CarScreen::Next).center();
    s.touch(CarScreen::Touch::Down, int(c.x()), int(c.y()));
    s.touch(CarScreen::Touch::Move, 5, 5);
    s.touch(CarScreen::Touch::Up, 5, 5);
    CHECK(nexts == 1 && s.page() == CarScreen::Page::Music);
    press(s, CarScreen::NavHome);
    CHECK(s.page() == CarScreen::Page::Home);

    // a car that shows only the middle 800x380 and counts touches from there
    s.setDisplay(sizes[0], QSize(0, 100), QSize(800, 380));
    CHECK(s.buttonRect(CarScreen::NavHome).top() >= 50 && s.buttonRect(CarScreen::NavMusic).bottom() < 430.01);
    CHECK(picture(s, sizes[0]).save(out.filePath("home-margins.png")));
    press(s, CarScreen::Next, 1, QPointF(0, 50));
    CHECK(nexts == 2);

    s.setNowPlaying(NowPlaying()); // nothing runs, but SimpMusic is installed
    s.setPage(CarScreen::Page::Home);
    s.setDisplay(sizes[0], QSize(0, 0), QSize());
    NowPlaying off;
    off.canOpen = true;
    off.player = QStringLiteral("SimpMusic");
    s.setNowPlaying(off);
    CHECK(picture(s, sizes[0]).save(out.filePath("home-open.png")));
    const int playsBefore = plays;
    press(s, CarScreen::PlayPause);
    CHECK(plays == playsBefore + 1);
    off.opening = true;
    s.setNowPlaying(off);
    press(s, CarScreen::PlayPause); // once is enough
    CHECK(plays == playsBefore + 1);
    plays = playsBefore;
    s.setNowPlaying(np);

    CHECK(s.key(87, true) && s.key(87, false) && nexts == 3);
    CHECK(s.key(126, true) && plays == 1); // PLAY while playing does nothing
    CHECK(s.key(127, true) && plays == 2); // PAUSE
    CHECK(!s.key(9999, true));
}

// An Android app's page: its place, its touches, and the menu drawn over it.
static void testAppPage(const QDir &out)
{
    CarScreen s;
    CHECK(s.buttonRect(CarScreen::NavApp).isEmpty()); // not installed: no button
    s.setApp(QStringLiteral("Waze"));
    CHECK(!s.buttonRect(CarScreen::NavApp).isEmpty());
    QVector<QPointF> at;
    QVector<CarScreen::Touch> phases;
    int backs = 0;
    QObject::connect(&s, &CarScreen::appTouch, [&](CarScreen::Touch t, const QPointF &p) { phases << t; at << p; });
    QObject::connect(&s, &CarScreen::appBack, [&] { ++backs; });
    CHECK(!s.key(4, true) || backs == 0);
    press(s, CarScreen::NavApp);
    CHECK(s.showsApp());
    s.setAppStatus(QStringLiteral("Opening…"));
    CHECK(picture(s, QSize(800, 480)).save(out.filePath("app-opening.png")));

    const QRect r = s.appRect();
    CHECK(r == QRect(104, 0, 696, 480));
    s.touch(CarScreen::Touch::Down, 204, 50);
    s.touch(CarScreen::Touch::Move, 20, 60); // over the menu, but it began in the app
    s.touch(CarScreen::Touch::Up, 20, 60);
    CHECK(s.showsApp());
    CHECK(phases == (QVector<CarScreen::Touch>{CarScreen::Touch::Down, CarScreen::Touch::Move, CarScreen::Touch::Up}));
    CHECK(at.value(0) == QPointF(100, 50) && at.value(2) == QPointF(-84, 60));
    CHECK(s.key(4, true) && s.key(4, false) && backs == 1);

    const QImage menu = s.appOverlay();
    CHECK(menu.save(out.filePath("app-menu.png")));
    CHECK(qAlpha(menu.pixel(r.center())) == 0 && qAlpha(menu.pixel(r.topLeft())) == 0);
    CHECK(qAlpha(menu.pixel(r.left() - 1, 240)) == 255);

    // The keyboard.
    QString typed;
    int erased = 0, entered = 0;
    QObject::connect(&s, &CarScreen::appType, [&](const QString &t) { typed += t; });
    QObject::connect(&s, &CarScreen::appErase, [&] { ++erased; });
    QObject::connect(&s, &CarScreen::appEnter, [&] { ++entered; });
    press(s, CarScreen::NavApp); // already there: shows the keys
    CHECK(s.appKeyboard() && s.showsApp());
    press(s, CarScreen::Button(CarScreen::Key0 + 10));
    press(s, CarScreen::Space);
    press(s, CarScreen::Button(CarScreen::Key0));
    press(s, CarScreen::Erase);
    CHECK(typed == "q 1" && erased == 1 && phases.size() == 3); // and the app got no touches
    s.touch(CarScreen::Touch::Down, 300, 50); // above the keys it still does
    s.touch(CarScreen::Touch::Up, 300, 50);
    CHECK(phases.size() == 5);
    phases.resize(3);
    const QImage keys = s.appOverlay();
    CHECK(keys.save(out.filePath("app-keys.png")));
    CHECK(qAlpha(keys.pixel(450, 100)) == 0 && qAlpha(keys.pixel(450, 400)) == 255);
    press(s, CarScreen::DoSearch);
    CHECK(entered == 1 && !s.appKeyboard());
    s.setAppKeyboard(true); // a text field was entered
    CHECK(s.appKeyboard());
    press(s, CarScreen::HideKeys);
    CHECK(!s.appKeyboard() && s.showsApp());

    s.setCall(CarScreen::Call::Incoming, QStringLiteral("Ann"), QStringLiteral("1"), false);
    CHECK(!s.showsApp()); // a call covers it
    s.touch(CarScreen::Touch::Down, 204, 50);
    s.touch(CarScreen::Touch::Up, 204, 50);
    CHECK(phases.size() == 3);
    s.setCall(CarScreen::Call::None, QString(), QString(), false);
    CHECK(s.showsApp());

    s.setMenuAtBottom(true);
    CHECK(s.appRect() == QRect(0, 0, 800, 408));
    // Hidden edges, and touches counted from the visible part.
    s.setMenuAtBottom(false);
    s.setDisplay(QSize(1280, 720), QSize(0, 90), QSize(1280, 630));
    const QRect cut = s.appRect();
    CHECK(cut.top() >= 45 && cut.bottom() < 675 && !(cut.x() & 1) && !(cut.y() & 1) && !(cut.width() & 1) && !(cut.height() & 1));
    phases.clear();
    at.clear();
    s.touch(CarScreen::Touch::Down, 640, 0);
    CHECK(phases.isEmpty() || at.value(0).y() >= 0);
    s.touch(CarScreen::Touch::Up, 640, 0);

    // The touch coordinate space is detected from the taps, not the declared size. A
    // Continental VP2 (Fiat): declares touch (1280x704) larger than the video (800x480)
    // and reports taps in the video's own pixels — map them 1:1, not shrunk to the left.
    s.setDisplay(QSize(800, 480), QSize(0, 32), QSize(1280, 704));
    phases.clear();
    at.clear();
    s.touch(CarScreen::Touch::Down, 700, 300); // video pixels, well to the right
    s.touch(CarScreen::Touch::Up, 700, 300);
    CHECK(at.value(0) == QPointF(700, 300) - QPointF(s.appRect().topLeft()));
    // A Chinese "Linux Sink": touch frame (1280x480) shorter than the video (1280x720), so
    // the car counts from the 1280x480 visible part; lift it back by the 0x240 margin.
    s.setDisplay(QSize(1280, 720), QSize(0, 240), QSize(1280, 480));
    phases.clear();
    at.clear();
    s.touch(CarScreen::Touch::Down, 900, 400); // in the visible-area space
    s.touch(CarScreen::Touch::Up, 900, 400);
    CHECK(at.value(0) == QPointF(900, 120 + 400) - QPointF(s.appRect().topLeft()));
    s.setDisplay(QSize(1280, 720), QSize(0, 90), QSize(1280, 630)); // restore for the rest

    press(s, CarScreen::NavHome, 1, QPointF(0, 45));
    CHECK(s.page() == CarScreen::Page::Home);
    press(s, CarScreen::NavApp, 1, QPointF(0, 45));
    const QRectF tall = s.buttonRect(CarScreen::OpenMusic);
    CHECK(tall.isEmpty()); // the app's page has no music
    s.setApp(QString()); // uninstalled
    CHECK(s.page() == CarScreen::Page::Home);

    const QRectF withClock = s.buttonRect(CarScreen::OpenMusic);
    s.setClockOnHome(false);
    CHECK(s.buttonRect(CarScreen::OpenMusic).center().y() < withClock.center().y());
    s.setDisplay(QSize(800, 480), QSize(), QSize());
    CHECK(picture(s, QSize(800, 480)).save(out.filePath("app-noclock.png")));
}

// The app in place of Coachman's own maps.
static void testAppForMaps(const QDir &out)
{
    QNetworkAccessManager net;
    QTemporaryDir tiles;
    QSettings settings(tiles.path() + QStringLiteral("/settings"), QSettings::IniFormat);
    Navigator nav(tiles.path(), &net, &settings);
    CarScreen s;
    s.setNavigator(&nav);
    s.setAppForMaps(true);
    CHECK(!s.buttonRect(CarScreen::NavMaps).isEmpty()); // the app is not installed: the maps stay
    CHECK(!s.buttonRect(CarScreen::OpenMap).isEmpty());
    press(s, CarScreen::NavMaps);
    CHECK(s.page() == CarScreen::Page::Maps);
    s.setApp(QStringLiteral("Waze"));
    CHECK(s.page() == CarScreen::Page::Home);
    CHECK(s.buttonRect(CarScreen::NavMaps).isEmpty() && s.buttonRect(CarScreen::OpenMap).isEmpty());
    CHECK(s.buttonRect(CarScreen::WhereTo).isEmpty() && s.buttonRect(CarScreen::Speak).isEmpty());
    CHECK(s.showsApp()); // beside the music
    const QRect beside = s.appRect();
    CHECK(beside == QRect(104, 0, 406, 480));
    s.setAppKeyboard(true); // needs the whole page
    CHECK(s.page() == CarScreen::Page::App && s.appKeyboard());
    press(s, CarScreen::NavHome);
    CHECK(!s.appKeyboard());
    CHECK(!s.buttonRect(CarScreen::OpenMusic).intersects(beside) && s.buttonRect(CarScreen::OpenApp).isEmpty());
    int touches = 0, plays = 0;
    QObject::connect(&s, &CarScreen::appTouch, [&] { ++touches; });
    QObject::connect(&s, &CarScreen::playPause, [&] { ++plays; });
    NowPlaying np;
    np.available = true;
    np.player = np.title = QStringLiteral("A song");
    s.setNowPlaying(np);
    s.touch(CarScreen::Touch::Down, 300, 100);
    s.touch(CarScreen::Touch::Up, 300, 100);
    press(s, CarScreen::PlayPause);
    CHECK(touches == 2 && plays == 1 && s.page() == CarScreen::Page::Home);
    const QImage around = s.appOverlay();
    CHECK(qAlpha(around.pixel(beside.center())) == 0 && qAlpha(around.pixel(700, 240)) == 255);
    CHECK(around.save(out.filePath("app-home-beside.png")));
    press(s, CarScreen::NavApp);
    CHECK(s.showsApp() && s.appRect() == QRect(104, 0, 696, 480));
    press(s, CarScreen::NavMusic);
    CHECK(!s.showsApp());
    press(s, CarScreen::NavHome);
    s.setMapOnHome(false); // a button in its place
    CHECK(!s.showsApp());
    CHECK(picture(s, QSize(800, 480)).save(out.filePath("app-home-clock.png")));
    for (const bool bottom : {true, false}) {
        s.setMenuAtBottom(bottom);
        for (const bool clock : {true, false}) {
            s.setClockOnHome(clock);
            const QRectF go = s.buttonRect(CarScreen::OpenApp), music = s.buttonRect(CarScreen::OpenMusic);
            CHECK(go.height() >= 70 && go.width() >= 200 && go.top() >= 0 && !go.intersects(music));
            CHECK(QRectF(0, 0, 800, 480).contains(go) && QRectF(0, 0, 800, 480).contains(music));
        }
    }
    CHECK(picture(s, QSize(800, 480)).save(out.filePath("app-home.png")));
    press(s, CarScreen::OpenApp);
    CHECK(s.showsApp());
    press(s, CarScreen::NavMusic);
    CHECK(s.page() == CarScreen::Page::Music);
    CHECK(s.key(84, true)); // the steering wheel's button for speaking
    CHECK(s.showsApp());
    press(s, CarScreen::NavPhone);
    CHECK(s.page() == CarScreen::Page::Phone);
    press(s, CarScreen::NavHome);
    s.setMapOnHome(true);
    s.setAppForMaps(false);
    CHECK(!s.showsApp());
    CHECK(!s.buttonRect(CarScreen::NavMaps).isEmpty() && !s.buttonRect(CarScreen::NavApp).isEmpty());
    CHECK(s.buttonRect(CarScreen::OpenApp).isEmpty() && !s.buttonRect(CarScreen::OpenMap).isEmpty());
    CHECK(picture(s, QSize(800, 480)).save(out.filePath("app-home-map.png")));
}

// The link to the program in Android, against a pretend one.
static void testAppLink()
{
    QTemporaryDir dir;
    const QString path = dir.path() + QStringLiteral("/app");
    QLocalServer server;
    CHECK(server.listen(path));
    AppScreen a(path);
    QVector<QByteArray> units;
    QVector<bool> keys;
    int stops = 0;
    QStringList log;
    QObject::connect(&a, &AppScreen::accessUnit, [&](const QByteArray &d, bool k) { units << d; keys << k; });
    QObject::connect(&a, &AppScreen::stopped, [&] { ++stops; });
    QObject::connect(&a, &AppScreen::logLine, [&](const QString &l) { log << l; });
    const auto record = [](char type, const QByteArray &d) {
        const int n = d.size();
        return QByteArray(1, type) + char(n >> 24) + char(n >> 16) + char(n >> 8) + char(n) + d;
    };

    a.start(QStringLiteral("com.waze/.A"), QSize(800, 480), QRect(104, 0, 696, 480), 25);
    QImage overlay(800, 480, QImage::Format_ARGB32_Premultiplied);
    overlay.fill(Qt::transparent);
    a.setOverlay(overlay);
    a.setShown(true);
    CHECK(waitFor([&] { return server.hasPendingConnections(); }));
    QLocalSocket *peer = server.nextPendingConnection();
    a.touch("down", QPointF(10.4, 20.6));
    a.back();
    a.type(QStringLiteral("a "));
    a.erase();
    QByteArray got;
    CHECK(waitFor([&] { got += peer->readAll(); return got.contains("code 67\n"); }));
    CHECK(got.contains("back\n") && got.contains("text 6120\n"));
    CHECK(got.startsWith("start 800 480 104 0 696 480 160 25 com.waze/.A\n"));
    const int o = got.indexOf("overlay ");
    const int nl = got.indexOf('\n', o);
    const int size = got.mid(o + 8, nl - o - 8).toInt();
    CHECK(o > 0 && QImage::fromData(got.mid(nl + 1, size)).size() == QSize(800, 480));
    CHECK(got.contains("show\n") && got.contains("down 10 21\n"));

    QVector<bool> typing;
    QObject::connect(&a, &AppScreen::typing, [&](bool on) { typing << on; });
    const QByteArray all = record(5, "1") + record(5, "0") + record(4, "hello") + record(1, "CFG") + record(2, "delta") + record(3, "key") + record(2, "after");
    for (const char c : all) { // however it is cut up
        peer->write(&c, 1);
        peer->flush();
    }
    CHECK(waitFor([&] { return units.size() == 3; }));
    CHECK(units == (QVector<QByteArray>{"delta", "CFGkey", "after"}) && keys == (QVector<bool>{false, true, false}));
    CHECK(log.last() == "Android app: hello" && typing == (QVector<bool>{true, false}));
    a.setShown(false);
    peer->write(record(2, "late"));
    waitFor([] { return false; }, 100);
    CHECK(units.size() == 3);
    a.setPage(QRect(104, 0, 696, 480)); // the same: nothing to say
    a.setPage(QRect(104, 0, 406, 480));
    got.clear();
    CHECK(waitFor([&] { got += peer->readAll(); return got.contains("page "); }));
    CHECK(got.contains("page 104 0 406 480 160\n") && got.count("page") == 1);

    peer->write(record(4, "why"));
    peer->disconnectFromServer();
    CHECK(waitFor([&] { return stops == 1; }));
    CHECK(!a.isRunning() && log.contains("Android app: why"));

    a.start(QStringLiteral("com.waze/.A"), QSize(800, 480), QRect(104, 0, 696, 480), 25);
    CHECK(waitFor([&] { return server.hasPendingConnections(); }));
    server.nextPendingConnection()->write(QByteArray("\x02\xff\xff\xff\xff", 5)); // nonsense
    CHECK(waitFor([&] { return stops == 2; }));
    a.stop(); // on purpose: no signal
    CHECK(stops == 2);
    server.close();
    a.start(QStringLiteral("com.waze/.A"), QSize(800, 480), QRect(104, 0, 696, 480), 25); // no helper
    CHECK(waitFor([&] { return stops == 3; }));
}

static void testVideo(const QDir &out)
{
    CarScreen s;
    VideoSource v;
    bool ready = true;
    int units = 0, paints = 0;
    QFile file(out.filePath("screen.h264"));
    CHECK(file.open(QIODevice::WriteOnly));
    v.setPainter([&](QImage *i) { ++paints; s.paint(i); });
    v.setReady([&] { return ready; });
    QObject::connect(&s, &CarScreen::changed, &v, &VideoSource::update);
    QObject::connect(&v, &VideoSource::accessUnit, [&](const QByteArray &d, qint64) { ++units; file.write(d); });
    QString err;
    CHECK(v.start(800, 480, 30, &err));
    CHECK(waitFor([&] { return units >= 5; })); // unchanged, yet repeated
    CHECK(paints == 1);
    s.setPage(CarScreen::Page::Music);
    CHECK(waitFor([&] { return paints == 2; }));
    CHECK(waitFor([&] { return units >= 8; }));
    ready = false; // the car is behind
    waitFor([] { return false; }, 100);
    const int had = units;
    waitFor([] { return false; }, 500);
    CHECK(units == had);
    v.stop();
    CHECK(!v.isRunning() && v.start(1280, 720, 60, &err)); // and it can start again
    v.stop();
}

static void testMusic(const QImage &art, const QDir &out)
{
    const QString artFile = QDir(out).absoluteFilePath("art.png");
    CHECK(art.save(artFile));
    QDBusConnection theirs = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "player");
    CHECK(theirs.isConnected());
    QObject object;
    new FakeRoot(&object);
    auto *player = new FakePlayer(&object, theirs);
    player->art = QUrl::fromLocalFile(artFile).toString();
    CHECK(theirs.registerObject("/org/mpris/MediaPlayer2", &object, QDBusConnection::ExportAdaptors));

    QNetworkAccessManager net;
    MediaPlayer media(QDBusConnection::sessionBus(), &net, QStringLiteral("com.maxrave.simpmusic"));
    QImage got;
    QObject::connect(&media, &MediaPlayer::artChanged, [&](const QImage &i) { got = i; });
    CHECK(!media.nowPlaying().available);

    CHECK(theirs.registerService("org.mpris.MediaPlayer2.balladeer")); // started after us
    CHECK(waitFor([&] { return media.nowPlaying().title == "First song" && media.nowPlaying().positionMs > 0; }));
    CHECK(waitFor([&] { return media.nowPlaying().player == "Balladeer"; }));
    const NowPlaying np = media.nowPlaying();
    CHECK(np.available && !np.playing && np.canNext && !np.canPrevious);
    CHECK(np.artist == "One, Two" && np.lengthMs == 200000 && np.positionMs == 61000);
    CHECK(!got.isNull());

    media.playPause();
    CHECK(waitFor([&] { return media.nowPlaying().playing; }));
    media.next();
    CHECK(waitFor([&] { return media.nowPlaying().title == "Second song"; }));
    CHECK(player->nexts == 1 && media.nowPlaying().playing);
    CHECK(theirs.unregisterService("org.mpris.MediaPlayer2.balladeer"));
    CHECK(waitFor([&] { return !media.nowPlaying().available; }));
    CHECK(got.isNull());
}

// SimpMusic as Android AppSupport shows it: started from its launcher entry, one art
// file for every song, and sharing a connection with another Android player.
static void testAndroid(const QImage &art, const QDir &out)
{
    const QString dir = QDir(out).absoluteFilePath("launchers");
    QDir().mkpath(dir);
    const QString mark = dir + "/started", artFile = dir + "/cover.png";
    QFile::remove(mark);
    QFile::remove(artFile);
    QFile f(dir + "/apkd_launcher_com_maxrave_simpmusic-main.desktop");
    CHECK(f.open(QIODevice::WriteOnly));
    f.write("[Desktop Entry]\nName=SimpMusic\nExec=touch \"" + mark.toUtf8()
            + "\" %U\nX-apkd-packageName=com.maxrave.simpmusic\n[Desktop Action x]\nExec=false\n");
    f.close();
    CHECK(!AndroidApp::find("com.maxrave", {dir}).installed());
    CHECK(AndroidApp::find("com.maxrave.simpmusic", {dir}).exec == "touch \"" + mark + "\"");

    QDBusConnection bridge = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "bridge");
    QObject object;
    auto *player = new FakePlayer(&object, bridge);
    player->art = QUrl::fromLocalFile(artFile).toString();
    CHECK(bridge.registerObject("/org/mpris/MediaPlayer2", &object, QDBusConnection::ExportAdaptors));

    QNetworkAccessManager net;
    MediaPlayer media(QDBusConnection::sessionBus(), &net, "com.maxrave.simpmusic");
    media.setLauncherDirs({dir});
    QImage got;
    QObject::connect(&media, &MediaPlayer::artChanged, [&](const QImage &i) { got = i; });
    CHECK(!media.nowPlaying().available && media.nowPlaying().canOpen && media.nowPlaying().player == "SimpMusic");

    media.playPause();
    CHECK(media.nowPlaying().opening);
    CHECK(waitFor([&] { return QFile::exists(mark); }));
    CHECK(bridge.registerService("org.mpris.MediaPlayer2.AppSupport.com.maxrave.simpmusic"));
    CHECK(waitFor([&] { return media.nowPlaying().playing; })); // by itself, once it is there
    CHECK(media.nowPlaying().player == "SimpMusic" && !media.nowPlaying().opening);
    CHECK(got.isNull());
    CHECK(art.save(artFile)); // the picture comes late
    CHECK(waitFor([&] { return !got.isNull(); }));

    CHECK(bridge.registerService("org.mpris.MediaPlayer2.AppSupport.org.videolan.vlc"));
    waitFor([] { return false; }, 200);
    CHECK(media.nowPlaying().player == "SimpMusic");
    media.next(); // announced on the shared connection
    CHECK(waitFor([&] { return media.nowPlaying().title == "Second song"; }));
    media.playPause();
    CHECK(waitFor([&] { return !media.nowPlaying().playing; }));
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QDir out(argc > 1 ? argv[1] : ".");
    out.mkpath(".");
    QImage art(400, 300, QImage::Format_RGB32);
    {
        QPainter p(&art);
        QLinearGradient g(0, 0, 400, 300);
        g.setColorAt(0, QColor(0xc8, 0x4b, 0x31));
        g.setColorAt(1, QColor(0x2d, 0x42, 0x63));
        p.fillRect(art.rect(), g);
    }
    testScreen(out, art);
    testAppPage(out);
    testAppForMaps(out);
    testAppLink();
    testVideo(out);
    testMusic(art, out);
    testAndroid(art, out);
    std::printf("%d failed\n", g_failed);
    return g_failed ? 1 : 0;
}

#include "test_carui.moc"
