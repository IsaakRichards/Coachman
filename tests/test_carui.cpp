// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Draws the car screen, presses its buttons, encodes it, and drives a pretend
// music player over D-Bus.  coachman-carui-test <directory for the pictures>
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
#include <QNetworkAccessManager>
#include <QPainter>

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

    // a head unit (e.g. Bosch/Nissan) that reports swapped touch dimensions (480x800) for an 800x480 screen
    s.setDisplay(sizes[0], QSize(0, 0), QSize(480, 800));
    s.setPage(CarScreen::Page::Home);
    press(s, CarScreen::NavMusic);
    CHECK(s.page() == CarScreen::Page::Music);
    press(s, CarScreen::Next);
    CHECK(nexts == 3);
    press(s, CarScreen::NavHome);
    CHECK(s.page() == CarScreen::Page::Home);

    // square touch coordinate space (e.g. 4096x4096) scales cleanly without transposing
    s.setDisplay(sizes[0], QSize(0, 0), QSize(4096, 4096));
    {
        const QPointF c = s.buttonRect(CarScreen::NavMusic).center();
        s.touch(CarScreen::Touch::Down, int(c.x() * 4096 / 800), int(c.y() * 4096 / 480));
        s.touch(CarScreen::Touch::Up, int(c.x() * 4096 / 800), int(c.y() * 4096 / 480));
        CHECK(s.page() == CarScreen::Page::Music);
    }

    // portrait crop of a landscape video keeps both full-frame and scaled portrait touch coordinates intact
    s.setDisplay(sizes[0], QSize(400, 0), sizes[0]);
    s.setPage(CarScreen::Page::Home);
    press(s, CarScreen::NavMusic);
    CHECK(s.page() == CarScreen::Page::Music);
    s.setDisplay(sizes[0], QSize(400, 0), QSize(800, 960));
    s.setPage(CarScreen::Page::Home);
    press(s, CarScreen::NavMusic, 2.0, QPointF(200, 0));
    CHECK(s.page() == CarScreen::Page::Music);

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

    CHECK(s.key(87, true) && s.key(87, false) && nexts == 4);
    CHECK(s.key(126, true) && plays == 1); // PLAY while playing does nothing
    CHECK(s.key(127, true) && plays == 2); // PAUSE
    CHECK(!s.key(9999, true));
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
    testVideo(out);
    testMusic(art, out);
    testAndroid(art, out);
    std::printf("%d failed\n", g_failed);
    return g_failed ? 1 : 0;
}

#include "test_carui.moc"
