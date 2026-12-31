// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Controller.h"

#include "BluetoothLink.h"
#include "CarScreen.h"
#include "CarSound.h"
#include "MediaPlayer.h"
#include "Navigator.h"
#include "PhoneSpeaker.h"
#include "Task.h"
#include "UsbLink.h"
#include "VideoSource.h"
#include "AndroidApp.h"
#include "AppScreen.h"
#include "Telephony.h"
#include "VoiceSearch.h"
#include "Voice.h"
#include "WifiJoiner.h"

#include "coachman/H264.h"
#include "coachman/Ids.h"
#include "coachman/Tls.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLocale>
#include <QSaveFile>
#include <QUrl>
#include <QGeoPositionInfoSource>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpSocket>
#include <QTime>
#include <QUuid>
#include <QTimer>

#include <cmath>
#include <cstdint>

using coachman::Bytes;
using coachman::PhoneSession;

namespace {
constexpr int kPerDeviceCertificate = 0;
constexpr int kSharedCertificate = 1;
constexpr int kCustomCertificate = 2;
constexpr int kAndroidAutoCertificate = 3; // the default: Google's cert, downloaded

// Where the extracted Android Auto certificate lives, and the SHA-256 of the
// Google Automotive Link CA that must sit in its chain (see README).
QString aaBaseUrl()
{
    return QStringLiteral(
        "https://raw.githubusercontent.com/iscle/android-auto-certificates/main/android-auto/latest/");
}
// The program that streams an Android app; only built into some packages.
const char kDexPath[] = "/usr/share/harbour-coachman/appstream.dex";
// Android apps that can take the maps slot on the car's screen, in preference order.
struct MapApp
{
    const char *name;
    const char *package;
    const char *component; // package/activity to launch
};
const MapApp kMapApps[] = {
    {"Waze", "com.waze", "com.waze/.FreeMapAppActivity"},
    {"Google Maps", "com.google.android.apps.maps",
     "com.google.android.apps.maps/com.google.android.maps.MapsActivity"},
};
const char kGalCaSha256[] =
    "49e52efc13ad2ed09f204c3b10698bd84bb7105f510558aa14b8119a5c4ad17f";

// The music app that play starts when none runs: the first of these that is installed.
QString musicApp()
{
    const QStringList known{QStringLiteral("com.maxrave.simpmusic"), QStringLiteral("com.apple.android.music")};
    for (const QString &package : known)
        if (AndroidApp::find(package).installed())
            return package;
    return known.first();
}

QString dataDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

} // namespace

Controller::Controller(QObject *parent)
    : QObject(parent),
      m_settings(QStringLiteral("org.isaakrichards"), QStringLiteral("harbour-coachman")),
      m_tick(new QTimer(this)),
      m_bt(new BluetoothLink(this)),
      m_wifiJoiner(new WifiJoiner(this)),
      m_socket(new QTcpSocket(this)),
      m_video(new VideoSource(this)),
      m_app(new AppScreen(QStringLiteral("/run/coachman/usbd.app"), this)),
      m_usb(new UsbLink(this)),
      m_net(new QNetworkAccessManager(this)),
      m_screen(new CarScreen(this)),
      m_media(new MediaPlayer(QDBusConnection::sessionBus(), m_net, musicApp(), this)),
      m_navigator(new Navigator(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/tiles"),
                                m_net, &m_settings, this)),
      m_sound(new CarSound(this)),
      m_speechTimer(new QTimer(this)),
      m_speaker(new PhoneSpeaker),
      m_voice(new VoiceSearch(QDBusConnection::sessionBus(),
                              {[this] { return m_session && m_session->hasMicrophone(); },
                               [this] { m_session->openMicrophone(); },
                               [this] {
                                   if (m_session)
                                       m_session->closeMicrophone();
                               }},
                              this))
{
    m_voicePool.setMaxThreadCount(1);
    m_clock.start();
    openLogFile();
    log(QStringLiteral("Coachman " COACHMAN_VERSION "; wired %1, show up as %2; wireless %3")
            .arg(wiredEnabled() ? QStringLiteral("on") : QStringLiteral("off"),
                 usbSwitchMode() ? QStringLiteral("a phone first") : QStringLiteral("an accessory right away"),
                 wirelessAvailable() ? QStringLiteral("on") : QStringLiteral("disabled in this version")));
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, &Controller::onTick);
    m_tick->start();
    m_preferredDevice = m_settings.value(QStringLiteral("preferredDevice")).toString();
    if (certificateMode() == kPerDeviceCertificate)
        ensurePerDeviceCertificate();
    else if (certificateMode() == kAndroidAutoCertificate)
        ensureAndroidAutoCertificate();

    connect(m_bt, &BluetoothLink::connected, this, &Controller::onBluetoothConnected);
    connect(m_bt, &BluetoothLink::dataReceived, this, &Controller::onBluetoothData);
    connect(m_bt, &BluetoothLink::error, this, [this](const QString &e) {
        log(e);
        const bool wasAuto = m_autoAttempting;
        m_autoAttempting = false; // this attempt is over; onTick may try again later
        if (m_session)
            return;
        if (wasAuto) // the car was simply not there: stay quietly idle, don't alarm the user
            setStatus(haveCertificate() ? tr("Ready") : tr("Add a phone certificate in Settings"), false);
        else
            setStatus(tr("Bluetooth connection failed"), false);
    });

    connect(m_wifiJoiner, &WifiJoiner::progress, this, &Controller::log);
    connect(m_wifiJoiner, &WifiJoiner::joined, this, &Controller::onWifiJoined);
    connect(m_wifiJoiner, &WifiJoiner::failed, this, &Controller::onWifiFailed);
    // ConnMan lets only privileged programs join networks: the root helper does it for us.
    m_wifiJoiner->setHelper([this](const QString &servicePath, const QString &passphrase) {
        return m_usb->joinWifi(servicePath, passphrase);
    });
    connect(m_usb, &UsbLink::wifiResult, m_wifiJoiner, &WifiJoiner::onHelperResult);

    connect(m_socket, &QTcpSocket::connected, this, &Controller::onSocketConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &Controller::onSocketData);
    connect(m_socket, &QTcpSocket::disconnected, this, &Controller::onSocketClosed);
    connect(m_socket, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error),
            this, [this](QAbstractSocket::SocketError) {
                log(QStringLiteral("Connection: ") + m_socket->errorString());
                if (m_transport != Transport::Tcp && m_session)
                    return;
                if (!m_session || m_session->state() != PhoneSession::State::Closed)
                    setStatus(tr("Connection lost"), false);
                endSession();
            });

    connect(m_video, &VideoSource::accessUnit, this, &Controller::onAccessUnit);
    m_video->setPainter([this](QImage *image) { m_screen->paint(image); });
    m_video->setReady([this] { return m_session && m_session->canSendVideo(); });

    connect(m_screen, &CarScreen::changed, m_video, &VideoSource::update);
    resolveCarApp();
    m_screen->setApp(m_carApp);
    m_screen->setAppForMaps(!m_carAppComponent.isEmpty());
    connect(m_screen, &CarScreen::changed, this, &Controller::updateApp);
    connect(m_screen, &CarScreen::appBack, m_app, &AppScreen::back);
    connect(m_screen, &CarScreen::appType, m_app, &AppScreen::type);
    connect(m_screen, &CarScreen::appErase, m_app, &AppScreen::erase);
    connect(m_screen, &CarScreen::appEnter, m_app, &AppScreen::enter);
    connect(m_app, &AppScreen::typing, m_screen, &CarScreen::setAppKeyboard);
    connect(m_screen, &CarScreen::appTouch, this, [this](CarScreen::Touch phase, const QPointF &p) {
        static const char *const names[] = {"down", "move", "up", "cancel"};
        if (m_appLive)
            m_app->touch(names[int(phase)], p);
    });
    connect(m_app, &AppScreen::logLine, this, &Controller::log);
    connect(m_app, &AppScreen::accessUnit, this, [this](const QByteArray &data, bool keyframe) {
        if (!m_appLive && !keyframe)
            return; // ours stay until its first whole picture
        setAppLive(true);
        sendPicture(data, m_video->nowUs());
    });
    connect(m_app, &AppScreen::stopped, this, [this] {
        m_appFailed = m_screen->showsApp(); // before the screen changes
        setAppLive(false);
        m_screen->setAppStatus(tr("The app closed. Leave this page and come back to open it again"));
    });
    connect(m_navigator, &Navigator::changed, this, [this] {
        if (!m_navigator->voice() && m_speaker)
            m_speaker->stop();
    });
    connect(m_screen, &CarScreen::playPause, this, [this] {
        if (m_streamer)
            m_streamer->onPlayPressed();
        m_media->playPause();
    });
    connect(m_screen, &CarScreen::next, m_media, &MediaPlayer::next);
    connect(m_screen, &CarScreen::previous, m_media, &MediaPlayer::previous);
    connect(m_screen, &CarScreen::seekRequested, m_media, &MediaPlayer::seek);
    connect(m_sound, &CarSound::logLine, this, &Controller::log);
    connect(m_sound, &CarSound::pcm, this, &Controller::onSamples);
    connect(m_media, &MediaPlayer::changed, m_screen, &CarScreen::setNowPlaying);
    connect(m_media, &MediaPlayer::artChanged, m_screen, &CarScreen::setArt);
    connect(m_media, &MediaPlayer::logLine, this, &Controller::log);
    m_screen->setNowPlaying(m_media->nowPlaying());
    m_screen->setNavigator(m_navigator);
    m_screen->setMenuAtBottom(menuAtBottom());
    m_screen->setMapOnHome(mapOnHome());
    m_screen->setClockOnHome(clockOnHome());
    m_app->setDensity(appZoom() / 100.0);
    connect(m_navigator, &Navigator::logLine, this, &Controller::log);
    connect(m_navigator, &Navigator::speak, this, &Controller::speak);
    connect(m_navigator, &Navigator::cameraAlert, this, &Controller::chime);
    connect(m_screen, &CarScreen::voiceStart, this, &Controller::startVoice);
    connect(m_screen, &CarScreen::voiceFinish, m_voice, &VoiceSearch::finishNow);
    connect(m_screen, &CarScreen::voiceCancel, m_voice, &VoiceSearch::cancel);
    connect(m_voice, &VoiceSearch::microphoneClosed, this, &Controller::soundAfterVoice);
    connect(m_voice, &VoiceSearch::heard, m_screen, &CarScreen::setHeard);
    connect(m_voice, &VoiceSearch::level, m_screen, &CarScreen::setVoiceLevel);
    connect(m_voice, &VoiceSearch::finished, m_screen, &CarScreen::voiceDone);
    connect(m_voice, &VoiceSearch::failed, m_screen, &CarScreen::voiceFailed);
    connect(m_voice, &VoiceSearch::logLine, this, &Controller::log);
    connect(m_voice, &VoiceSearch::stateChanged, this, [this] {
        switch (m_voice->state()) {
        case VoiceSearch::State::Idle: break; // the outcome follows
        case VoiceSearch::State::Starting: m_screen->setVoice(CarScreen::Voice::Starting); break;
        case VoiceSearch::State::Listening: m_screen->setVoice(CarScreen::Voice::Listening); break;
        case VoiceSearch::State::Thinking: m_screen->setVoice(CarScreen::Voice::Thinking); break;
        }
    });

    // Phone calls: oFono drives them, the car screen shows and controls them.
    m_telephony = new Telephony(this);
    const auto pushCall = [this] {
        CarScreen::Call s = CarScreen::Call::None;
        switch (m_telephony->state()) {
        case Telephony::State::None: s = CarScreen::Call::None; break;
        case Telephony::State::Incoming: s = CarScreen::Call::Incoming; break;
        case Telephony::State::Dialing: s = CarScreen::Call::Dialing; break;
        case Telephony::State::Active: s = CarScreen::Call::Active; break;
        }
        m_screen->setCall(s, m_telephony->name(), m_telephony->number(), m_telephony->muted());
        // Fetch the caller's contact photo once per number (the helper reads the privileged
        // image the app cannot), and forget it when the call ends.
        const QString num = m_telephony->number();
        if (s == CarScreen::Call::None) {
            m_callPhotoNumber.clear();
        } else if (!num.isEmpty() && num != m_callPhotoNumber) {
            m_callPhotoNumber = num;
            m_usb->fetchAvatar(num);
        }
    };
    connect(m_telephony, &Telephony::changed, this, pushCall);
    connect(m_usb, &UsbLink::avatarReady, this, [this](const QString &number, const QString &path) {
        if (number != m_telephony->number()) // a stale reply for a previous call
            return;
        QImage img;
        if (!path.isEmpty() && !img.load(path))
            log(QStringLiteral("Phone: could not load contact photo ") + path);
        m_screen->setCallPhoto(img);
    });
    connect(m_telephony, &Telephony::ticked, this, [this] { m_screen->setCallSeconds(m_telephony->seconds()); });
    connect(m_telephony, &Telephony::logLine, this, &Controller::log);
    // oFono denies call actions to the app (AccessDenied); run them through the root helper.
    m_telephony->setCallHelper([this](const QString &command) { return m_usb->sendOfono(command); });
    connect(m_usb, &UsbLink::ofonoResult, m_telephony, &Telephony::onCallActionResult);
    connect(m_screen, &CarScreen::answerCall, m_telephony, &Telephony::answer);
    connect(m_screen, &CarScreen::rejectCall, m_telephony, &Telephony::hangup);
    connect(m_screen, &CarScreen::hangUpCall, m_telephony, &Telephony::hangup);
    connect(m_screen, &CarScreen::toggleCallMute, m_telephony, &Telephony::toggleMute);
    connect(m_screen, &CarScreen::dialNumber, m_telephony, &Telephony::dial);
    connect(m_screen, &CarScreen::phoneOpened, this, [this] { m_usb->fetchContacts(); });
    connect(m_usb, &UsbLink::contactsLoaded, this, [this](const QVector<UsbLink::Contact> &cs) {
        QVector<Telephony::ContactRec> recs;
        for (const UsbLink::Contact &c : cs)
            recs.append({c.name, c.number, c.favorite, c.primary});
        m_telephony->setContacts(recs);
        QVector<CarScreen::Contact> favs;
        for (const Telephony::Entry &e : m_telephony->allContacts())
            favs.append({e.name, e.number});
        m_screen->setFavorites(favs);
    });
    // The dial pad: find contacts matching what is typed and show them on the Phone page.
    connect(m_screen, &CarScreen::dialQueryChanged, this, [this](const QString &q) {
        QVector<CarScreen::Contact> matches;
        for (const Telephony::Entry &e : m_telephony->search(q))
            matches.append({e.name, e.number});
        m_screen->setContactMatches(matches);
    });
    // Load the phonebook once at startup too, so an incoming call can show the caller's name.
    QTimer::singleShot(3000, this, [this] { m_usb->fetchContacts(); });
    m_speechTimer->setInterval(20);
    m_speechTimer->setTimerType(Qt::PreciseTimer);
    connect(m_speechTimer, &QTimer::timeout, this, [this] {
        if (m_speech)
            m_speech->tick(m_clock.nsecsElapsed() / 1000);
        if (!m_speech || !m_speech->busy())
            m_speechTimer->stop();
    });

    connect(m_usb, &UsbLink::stateChanged, this, &Controller::wiredStateChanged);
    connect(m_usb, &UsbLink::logLine, this, &Controller::log);
    connect(m_usb, &UsbLink::carConnected, this, &Controller::onUsbCarConnected);
    connect(m_usb, &UsbLink::dataReceived, this, &Controller::onUsbData);
    connect(m_usb, &UsbLink::carDisconnected, this, &Controller::onUsbCarDisconnected);
    if (wiredEnabled())
        m_usb->setEnabled(true, usbSwitchMode());

    if (wirelessAvailable()) QTimer::singleShot(0, this, [this] {
        QString err;
        if (m_bt->registerProfile(&err))
            log(QStringLiteral("Ready for wireless Android Auto"));
        else
            log(QStringLiteral("Bluetooth profile not registered: ") + err);
    });

    setStatus(haveCertificate() ? tr("Ready") : tr("Add a phone certificate in Settings"), false);
}

Controller::~Controller()
{
    m_video->stop();
    m_sound->stop();
    m_voicePool.waitForDone();
    delete m_speaker;
    keepAwake(false);
}

void Controller::log(const QString &line)
{
    const QString stamped = QTime::currentTime().toString(QStringLiteral("HH:mm:ss ")) + line;
    if (m_logFile.isOpen()) {
        m_logFile.write(stamped.toUtf8() + '\n');
        m_logFile.flush();
    }
    emit logLine(stamped);
}

// ~/Documents/coachman-log.txt, with the previous run's beside it.
void Controller::openLogFile()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString path = dir + QStringLiteral("/coachman-log.txt");
    const QString old = dir + QStringLiteral("/coachman-log-previous.txt");
    QDir().mkpath(dir);
    QFile::remove(old);
    QFile::rename(path, old);
    m_logFile.setFileName(path);
    m_logFile.open(QIODevice::WriteOnly | QIODevice::Truncate);
}

QString Controller::saveLog()
{
    const QString name = QStringLiteral("coachman-log-")
                         + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd-HHmmss"))
                         + QStringLiteral(".txt");
    m_logFile.flush();
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (!m_logFile.isOpen() || !QFile::copy(m_logFile.fileName(), dir + QLatin1Char('/') + name)) {
        log(QStringLiteral("Could not save the log to ") + dir);
        return QString();
    }
    return name;
}

QString Controller::instanceId()
{
    QString id = m_settings.value(QStringLiteral("instanceId")).toString();
    if (id.isEmpty()) {
        id = QUuid::createUuid().toString().mid(1, 36);
        m_settings.setValue(QStringLiteral("instanceId"), id);
    }
    return id;
}

void Controller::onTick()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_bootstrap)
        m_bootstrap->tick(now);
    if (m_session)
        m_session->tick(now * 1000);
    if (m_streamer)
        m_streamer->tick(m_clock.nsecsElapsed() / 1000);
    ++m_ticks;
    if (m_video->isRunning() || m_preview) {
        m_screen->tick();
        if (m_ticks % 5 == 0)
            m_media->refreshPosition();
    }
    if (m_awake && m_ticks % 30 == 0)
        keepAwake(true); // it lapses after a minute
    if (m_ticks - m_lastAutoTry >= 12) // reach for the remembered car about every 12 s
        tryAutoConnect();
}

void Controller::tryAutoConnect()
{
    if (!wirelessAvailable() || !autoConnect() || m_autoPaused)
        return;
    if (m_autoAttempting || m_busy || m_session || m_transport != Transport::None)
        return;
    if (!haveCertificate() || m_preferredDevice.isEmpty())
        return;
    bool known = false; // only if the car is still paired with the phone
    for (const QVariant &v : m_bt->pairedDevices())
        // The adapter's number in the path can change with a restart; the address does not.
        if (v.toMap().value(QStringLiteral("path")).toString().section(QLatin1Char('/'), -1)
            == m_preferredDevice.section(QLatin1Char('/'), -1)) {
            known = true;
            m_preferredDevice = v.toMap().value(QStringLiteral("path")).toString();
            break;
        }
    if (!known)
        return;
    m_lastAutoTry = m_ticks;
    m_autoAttempting = true;
    log(QStringLiteral("Auto-connect: reaching for the car over Bluetooth"));
    if (m_status == tr("Ready")) // a gentle hint, without the busy spinner
        setStatus(tr("Looking for the car…"), false);
    m_bt->connectTo(m_preferredDevice);
}

void Controller::setStatus(const QString &status, bool busy)
{
    m_status = status;
    m_busy = busy;
    emit statusChanged();
}

bool Controller::streaming() const
{
    return m_session && m_session->state() == PhoneSession::State::Streaming && m_video->isRunning();
}

QString Controller::certificatePath() const
{
    return m_settings.value(QStringLiteral("certificatePath"), dataDir() + QStringLiteral("/phone-cert.pem")).toString();
}

QString Controller::keyPath() const
{
    return m_settings.value(QStringLiteral("keyPath"), dataDir() + QStringLiteral("/phone-key.pem")).toString();
}

int Controller::certificateMode() const
{
    if (m_settings.contains(QStringLiteral("certificateMode")))
        return m_settings.value(QStringLiteral("certificateMode"), kPerDeviceCertificate).toInt();
    if (m_settings.contains(QStringLiteral("certificatePath")) || m_settings.contains(QStringLiteral("keyPath")))
        return kCustomCertificate;
    return kAndroidAutoCertificate;
}

void Controller::setCertificateMode(int mode)
{
    if (mode < kPerDeviceCertificate || mode > kAndroidAutoCertificate) {
        log(QStringLiteral("Invalid certificate mode"));
        return;
    }
    if (mode == certificateMode())
        return;
    if (mode == kPerDeviceCertificate && !ensurePerDeviceCertificate()) {
        setStatus(tr("Could not create this phone's certificate"), false);
        return;
    }
    m_settings.setValue(QStringLiteral("certificateMode"), mode);
    emit settingsChanged();
    if (mode == kAndroidAutoCertificate)
        ensureAndroidAutoCertificate();
    if (!m_busy)
        setStatus(haveCertificate() ? QStringLiteral("Ready") : QStringLiteral("Certificate is not usable"), false);
}

void Controller::setCertificatePath(const QString &path)
{
    m_settings.setValue(QStringLiteral("certificatePath"), path);
    m_settings.setValue(QStringLiteral("certificateMode"), kCustomCertificate);
    emit settingsChanged();
}

void Controller::setKeyPath(const QString &path)
{
    m_settings.setValue(QStringLiteral("keyPath"), path);
    m_settings.setValue(QStringLiteral("certificateMode"), kCustomCertificate);
    emit settingsChanged();
}

bool Controller::haveCertificate() const
{
    std::string certPem, keyPem, error;
    return loadCertificateMaterial(certPem, keyPem, error);
}

bool Controller::loadCertificateMaterial(std::string &certPem, std::string &keyPem, std::string &error) const
{
    if (certificateMode() == kSharedCertificate) {
        QFile certFile(QStringLiteral(":/certificates/shared-cert.pem"));
        QFile keyFile(QStringLiteral(":/certificates/shared-key.pem"));
        if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly)) {
            error = "could not read the bundled shared certificate";
            return false;
        }
        certPem = certFile.readAll().toStdString();
        keyPem = keyFile.readAll().toStdString();
        if (certPem.empty() || keyPem.empty()) {
            error = "the bundled shared certificate is empty";
            return false;
        }
        return true;
    }

    QString certPath, privateKeyPath;
    if (certificateMode() == kPerDeviceCertificate) {
        certPath = dataDir() + QStringLiteral("/phone-cert.pem");
        privateKeyPath = dataDir() + QStringLiteral("/phone-key.pem");
    } else if (certificateMode() == kAndroidAutoCertificate) {
        certPath = dataDir() + QStringLiteral("/aa-cert.pem");
        privateKeyPath = dataDir() + QStringLiteral("/aa-key.pem");
    } else {
        certPath = certificatePath();
        privateKeyPath = keyPath();
    }
    return coachman::loadCertificateFiles(QFile::encodeName(certPath).toStdString(),
                                          QFile::encodeName(privateKeyPath).toStdString(),
                                          certPem, keyPem, error);
}

bool Controller::ensurePerDeviceCertificate()
{
    const QString certFile = dataDir() + QStringLiteral("/phone-cert.pem");
    const QString keyFile = dataDir() + QStringLiteral("/phone-key.pem");
    if (QFileInfo::exists(certFile) || QFileInfo::exists(keyFile)) {
        const bool ready = QFileInfo(certFile).isReadable() && QFileInfo(keyFile).isReadable();
        if (!ready)
            log(QStringLiteral("This phone's certificate files are incomplete or unreadable"));
        return ready;
    }

    if (!QDir().mkpath(dataDir())) {
        log(QStringLiteral("Could not create the app data directory for the phone certificate"));
        return false;
    }
    std::string cert, key, error;
    if (!coachman::generateSelfSignedCertificate("Coachman phone", cert, key, error)) {
        log(QStringLiteral("Could not generate this phone's certificate: ") + QString::fromStdString(error));
        return false;
    }

    QSaveFile certOut(certFile), keyOut(keyFile);
    if (!certOut.open(QIODevice::WriteOnly) || !keyOut.open(QIODevice::WriteOnly)) {
        log(QStringLiteral("Could not open files for this phone's certificate"));
        return false;
    }
    if (certOut.write(cert.data(), qint64(cert.size())) != qint64(cert.size())
        || keyOut.write(key.data(), qint64(key.size())) != qint64(key.size())
        || !keyOut.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        log(QStringLiteral("Could not save this phone's certificate"));
        return false;
    }
    if (!keyOut.commit() || !certOut.commit()) {
        QFile::remove(keyFile);
        log(QStringLiteral("Could not save this phone's certificate"));
        return false;
    }
    return true;
}

bool Controller::checkCertificate(QString *info) const
{
    std::string certPem, keyPem, err;
    if (!loadCertificateMaterial(certPem, keyPem, err)) {
        if (info)
            *info = QStringLiteral("Cannot read: ") + QString::fromStdString(err);
        return false;
    }
    std::time_t notAfter = 0;
    if (!coachman::validateCertificatePair(certPem, keyPem, notAfter, err)) {
        if (info)
            *info = QStringLiteral("Not usable: ") + QString::fromStdString(err);
        return false;
    }
    const QDateTime expiry = QDateTime::fromMSecsSinceEpoch(qint64(notAfter) * 1000, Qt::UTC);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString when = expiry.toLocalTime().toString(QStringLiteral("d MMM yyyy"));
    if (expiry <= now) {
        if (info)
            *info = QStringLiteral("Expired on %1").arg(when);
        return false;
    }
    if (info) {
        const qint64 days = now.daysTo(expiry);
        *info = days < 30 ? QStringLiteral("Valid, but expires soon: %1 (%2 days)").arg(when).arg(days)
                          : QStringLiteral("Valid — expires %1").arg(when);
    }
    return true;
}

bool Controller::certificateValid() const
{
    return checkCertificate(nullptr);
}

QString Controller::certificateInfo() const
{
    QString info;
    checkCertificate(&info);
    return info;
}

QString Controller::androidAutoVersion() const
{
    return m_settings.value(QStringLiteral("aaCertVersion")).toString();
}

void Controller::ensureAndroidAutoCertificate()
{
    const QString certFile = dataDir() + QStringLiteral("/aa-cert.pem");
    const QString keyFile = dataDir() + QStringLiteral("/aa-key.pem");
    if (!QFileInfo::exists(certFile) || !QFileInfo::exists(keyFile)) {
        log(QStringLiteral("Fetching the Android Auto certificate..."));
        downloadAndroidAutoCertificate(QString()); // no version yet: download whatever is latest
        return;
    }
    checkForCertificateUpdate(); // have one already; just see if a newer one is out
}

void Controller::checkForCertificateUpdate()
{
    log(QStringLiteral("Checking for a newer Android Auto certificate..."));
    QNetworkRequest req((QUrl(aaBaseUrl() + QStringLiteral("metadata.json"))));
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *reply = m_net->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            log(QStringLiteral("Update check failed: ") + reply->errorString());
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString version = obj.value(QStringLiteral("version")).toString();
        const QString have = androidAutoVersion();
        const QString certFile = dataDir() + QStringLiteral("/aa-cert.pem");
        if (version.isEmpty()) {
            log(QStringLiteral("Could not read the certificate version from the repository"));
            return;
        }
        if (version == have && QFileInfo::exists(certFile)) {
            log(QStringLiteral("Android Auto certificate is up to date (version %1)").arg(version));
            return;
        }
        log(QStringLiteral("Newer certificate available (version %1), downloading...").arg(version));
        downloadAndroidAutoCertificate(version);
    });
}

void Controller::downloadAndroidAutoCertificate(const QString &version)
{
    QNetworkRequest creq((QUrl(aaBaseUrl() + QStringLiteral("certificate.pem"))));
    creq.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *certReply = m_net->get(creq);
    connect(certReply, &QNetworkReply::finished, this, [this, certReply, version] {
        certReply->deleteLater();
        if (certReply->error() != QNetworkReply::NoError) {
            log(QStringLiteral("Certificate download failed: ") + certReply->errorString());
            return;
        }
        const QByteArray cert = certReply->readAll();
        QNetworkRequest kreq((QUrl(aaBaseUrl() + QStringLiteral("private-key.pem"))));
        kreq.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
        QNetworkReply *keyReply = m_net->get(kreq);
        connect(keyReply, &QNetworkReply::finished, this, [this, keyReply, cert, version] {
            keyReply->deleteLater();
            if (keyReply->error() != QNetworkReply::NoError) {
                log(QStringLiteral("Key download failed: ") + keyReply->errorString());
                return;
            }
            QString info;
            if (storeAndroidAutoCertificate(cert, keyReply->readAll(), version, &info)) {
                log(QStringLiteral("Android Auto certificate ready (%1).").arg(info));
                emit settingsChanged();
                if (!m_busy && certificateMode() == kAndroidAutoCertificate)
                    setStatus(tr("Ready"), false);
            } else {
                log(QStringLiteral("Downloaded certificate rejected: ") + info);
            }
        });
    });
}

bool Controller::storeAndroidAutoCertificate(const QByteArray &certPem, const QByteArray &keyPem,
                                             const QString &version, QString *info)
{
    const std::string cert = certPem.toStdString();
    const std::string key = keyPem.toStdString();
    std::string err;
    // It must be the real Android Auto certificate: the Google Automotive Link CA
    // has to be in the chain, and the key must match the leaf and not be expired.
    if (!coachman::certificateChainHasCa(cert, kGalCaSha256, err)) {
        if (info)
            *info = QStringLiteral("not the Android Auto certificate (") + QString::fromStdString(err)
                    + QStringLiteral(")");
        return false;
    }
    std::time_t notAfter = 0;
    if (!coachman::validateCertificatePair(cert, key, notAfter, err)) {
        if (info)
            *info = QString::fromStdString(err);
        return false;
    }

    if (!QDir().mkpath(dataDir())) {
        if (info)
            *info = QStringLiteral("could not create the data directory");
        return false;
    }
    QSaveFile certOut(dataDir() + QStringLiteral("/aa-cert.pem"));
    QSaveFile keyOut(dataDir() + QStringLiteral("/aa-key.pem"));
    if (!certOut.open(QIODevice::WriteOnly) || !keyOut.open(QIODevice::WriteOnly)
        || certOut.write(certPem) != certPem.size() || keyOut.write(keyPem) != keyPem.size()
        || !keyOut.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        || !certOut.commit() || !keyOut.commit()) {
        if (info)
            *info = QStringLiteral("could not save the certificate files");
        return false;
    }
    if (!version.isEmpty())
        m_settings.setValue(QStringLiteral("aaCertVersion"), version);

    const QDateTime expiry = QDateTime::fromMSecsSinceEpoch(qint64(notAfter) * 1000, Qt::UTC);
    const QString when = expiry.toLocalTime().toString(QStringLiteral("d MMM yyyy"));
    if (info) {
        *info = version.isEmpty() ? QStringLiteral("expires %1").arg(when)
                                  : QStringLiteral("version %1, expires %2").arg(version, when);
    }
    return true;
}

bool Controller::generateTestCertificate()
{
    std::string cert, key, err;
    if (!coachman::generateSelfSignedCertificate("Coachman", cert, key, err)) {
        log(QStringLiteral("Certificate: ") + QString::fromStdString(err));
        return false;
    }
    QDir().mkpath(dataDir());
    const QString certFile = dataDir() + QStringLiteral("/test-cert.pem");
    const QString keyFile = dataDir() + QStringLiteral("/test-key.pem");
    QFile c(certFile), k(keyFile);
    if (!c.open(QIODevice::WriteOnly | QIODevice::Truncate) || !k.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        log(QStringLiteral("Could not write the certificate files"));
        return false;
    }
    c.write(cert.data(), qint64(cert.size()));
    k.write(key.data(), qint64(key.size()));
    k.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    setCertificatePath(certFile);
    setKeyPath(keyFile);
    log(QStringLiteral("Made a self-signed test certificate (works with the test head unit; real cars will refuse it)"));
    if (!m_busy)
        setStatus(tr("Ready"), false);
    return true;
}

QString Controller::certUrl() const
{
    return m_settings.value(QStringLiteral("certUrl")).toString();
}

QString Controller::keyUrl() const
{
    return m_settings.value(QStringLiteral("keyUrl")).toString();
}

void Controller::setCertUrl(const QString &url)
{
    m_settings.setValue(QStringLiteral("certUrl"), url);
    emit settingsChanged();
}

void Controller::setKeyUrl(const QString &url)
{
    m_settings.setValue(QStringLiteral("keyUrl"), url);
    emit settingsChanged();
}

bool Controller::writeCertFiles(const QByteArray &cert, const QByteArray &key)
{
    QDir().mkpath(dataDir());
    const QString certFile = dataDir() + QStringLiteral("/loaded-cert.pem");
    QFile c(certFile);
    if (!c.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        log(QStringLiteral("Could not write the certificate file"));
        return false;
    }
    c.write(cert);
    c.close();

    QString keyFile = certFile; // combined PEM: cert and key live in one file
    if (!key.isEmpty()) {
        keyFile = dataDir() + QStringLiteral("/loaded-key.pem");
        QFile k(keyFile);
        if (!k.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            log(QStringLiteral("Could not write the key file"));
            return false;
        }
        k.write(key);
        k.close();
    }
    QFile::setPermissions(keyFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    setCertificatePath(certFile);
    setKeyPath(keyFile);
    return true;
}

bool Controller::useCombinedPemFile(const QString &path)
{
    const QString p = path.startsWith(QStringLiteral("file://")) ? QUrl(path).toLocalFile() : path;
    if (!QFileInfo(p).isReadable()) {
        log(QStringLiteral("Cannot read %1").arg(p));
        return false;
    }
    // Point both cert and key at the one file; OpenSSL reads each from it.
    setCertificatePath(p);
    setKeyPath(p);
    QString info;
    if (checkCertificate(&info)) {
        log(QStringLiteral("Loaded certificate from %1 (%2)").arg(p, info));
        if (!m_busy)
            setStatus(tr("Ready"), false);
        return true;
    }
    log(QStringLiteral("That file is not a usable certificate + key: ") + info);
    return false;
}

void Controller::downloadCertificate(const QString &certUrlIn, const QString &keyUrlIn)
{
    const QString certUrlStr = certUrlIn.trimmed();
    const QString keyUrlStr = keyUrlIn.trimmed();
    if (certUrlStr.isEmpty()) {
        log(QStringLiteral("Enter a certificate URL first"));
        return;
    }
    setCertUrl(certUrlStr);
    setKeyUrl(keyUrlStr);
    log(QStringLiteral("Downloading certificate from %1").arg(certUrlStr));

    QNetworkRequest req((QUrl(certUrlStr)));
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *certReply = m_net->get(req);
    connect(certReply, &QNetworkReply::finished, this, [this, certReply, keyUrlStr] {
        certReply->deleteLater();
        if (certReply->error() != QNetworkReply::NoError) {
            log(QStringLiteral("Certificate download failed: ") + certReply->errorString());
            return;
        }
        const QByteArray cert = certReply->readAll();
        if (keyUrlStr.isEmpty()) {
            QString info;
            if (writeCertFiles(cert, QByteArray()) && checkCertificate(&info)) {
                log(QStringLiteral("Certificate loaded (%1). Fingerprint checks happen when you connect.").arg(info));
                if (!m_busy)
                    setStatus(tr("Ready"), false);
            } else {
                log(QStringLiteral("The downloaded file is not a usable certificate + key: ") + info);
            }
            return;
        }
        log(QStringLiteral("Downloading key from %1").arg(keyUrlStr));
        QNetworkRequest kreq((QUrl(keyUrlStr)));
        kreq.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
        QNetworkReply *keyReply = m_net->get(kreq);
        connect(keyReply, &QNetworkReply::finished, this, [this, keyReply, cert] {
            keyReply->deleteLater();
            if (keyReply->error() != QNetworkReply::NoError) {
                log(QStringLiteral("Key download failed: ") + keyReply->errorString());
                return;
            }
            QString info;
            if (writeCertFiles(cert, keyReply->readAll()) && checkCertificate(&info)) {
                log(QStringLiteral("Certificate and key loaded (%1).").arg(info));
                if (!m_busy)
                    setStatus(tr("Ready"), false);
            } else {
                log(QStringLiteral("Downloaded files are not a usable certificate + key: ") + info);
            }
        });
    });
}

QVariantList Controller::pairedDevices() const
{
    return m_bt->pairedDevices();
}

void Controller::connectWireless(const QString &devicePath)
{
    if (!wirelessAvailable())
        return;
    if (!haveCertificate()) {
        setStatus(tr("Add a phone certificate in Settings"), false);
        return;
    }
    teardown();
    // Remember this car so it can be reached automatically from now on, and lift any pause.
    m_autoPaused = false;
    if (m_preferredDevice != devicePath) {
        m_preferredDevice = devicePath;
        m_settings.setValue(QStringLiteral("preferredDevice"), devicePath);
        for (const QVariant &v : m_bt->pairedDevices()) {
            const QVariantMap d = v.toMap();
            if (d.value(QStringLiteral("path")).toString() == devicePath)
                m_settings.setValue(QStringLiteral("preferredDeviceName"), d.value(QStringLiteral("name")));
        }
        emit settingsChanged();
    }
    setStatus(tr("Calling the car over Bluetooth"), true);
    m_bt->connectTo(devicePath);
}

void Controller::onBluetoothConnected(const QString &name)
{
    log(QStringLiteral("Bluetooth link to %1").arg(name));
    m_autoAttempting = false; // we are in: the retry loop stands down
    if (!haveCertificate()) {
        log(QStringLiteral("Ignoring the car: no phone certificate set"));
        m_bt->close();
        return;
    }
    setStatus(tr("Talking to %1").arg(name), true);

    coachman::WirelessBootstrap::Callbacks cb;
    cb.send = [this](const Bytes &b) {
        m_bt->write(QByteArray(reinterpret_cast<const char *>(b.data()), int(b.size())));
    };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    cb.ready = [this](const coachman::WifiDetails &d) {
        m_wifi = d;
        emit wifiChanged();
        setStatus(tr("Joining the car's Wi-Fi"), true);
        m_wifiJoiner->join(QString::fromStdString(d.ssid), QString::fromStdString(d.key));
    };
    cb.failed = [this](const std::string &s) { log(QString::fromStdString(s)); };
    m_bootstrap.reset(new coachman::WirelessBootstrap(cb, instanceId().toStdString()));
}

void Controller::onBluetoothData(const QByteArray &data)
{
    if (m_bootstrap)
        m_bootstrap->onBytes(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
}

void Controller::onWifiJoined(const QString &ipv4)
{
    log(QStringLiteral("On the car's Wi-Fi as %1").arg(ipv4));
    if (m_bootstrap)
        m_bootstrap->reportWifiResult(0, ipv4.toStdString());
    // The car's Wi-Fi has no internet; keep the internet on mobile data (the head unit is
    // still reachable on-link). The root helper does this and says so in the log.
    m_usb->fixNetwork(QString::fromStdString(m_wifi.headUnitIp));
    startTcp(QString::fromStdString(m_wifi.headUnitIp), m_wifi.headUnitPort);
}

void Controller::onWifiFailed(const QString &reason, int status)
{
    log(reason);
    setStatus(tr("Join \"%1\" by hand, then tap Continue").arg(wifiSsid()), false);
    Q_UNUSED(status); // reported only if the user gives up; the car may retry on its own
}

void Controller::continueAfterManualWifi()
{
    if (m_wifi.headUnitIp.empty()) {
        log(QStringLiteral("The car has not said where to connect yet"));
        return;
    }
    if (m_bootstrap)
        m_bootstrap->reportWifiResult(0, std::string());
    m_usb->fixNetwork(QString::fromStdString(m_wifi.headUnitIp));
    startTcp(QString::fromStdString(m_wifi.headUnitIp), m_wifi.headUnitPort);
}

QString Controller::testHost() const
{
    return m_settings.value(QStringLiteral("testHost")).toString();
}

int Controller::testPort() const
{
    return m_settings.value(QStringLiteral("testPort"), 5288).toInt();
}

void Controller::connectDirect(const QString &host, int port)
{
    m_settings.setValue(QStringLiteral("testHost"), host);
    m_settings.setValue(QStringLiteral("testPort"), port);
    emit settingsChanged();
    if (!haveCertificate()) {
        setStatus(tr("Add a phone certificate in Settings"), false);
        return;
    }
    teardown();
    startTcp(host, quint16(port));
}

void Controller::startTcp(const QString &host, quint16 port)
{
    setStatus(tr("Connecting to %1:%2").arg(host).arg(port), true);
    m_socket->abort();
    m_socket->connectToHost(host, port);
}

void Controller::onSocketConnected()
{
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    log(QStringLiteral("Connected to the head unit"));
    startSession(Transport::Tcp);
}

void Controller::writeToHeadUnit(const Bytes &b)
{
    const QByteArray data(reinterpret_cast<const char *>(b.data()), int(b.size()));
    if (m_transport == Transport::Usb)
        m_usb->write(data);
    else if (m_transport == Transport::Tcp)
        m_socket->write(data);
}

void Controller::closeHeadUnitLink()
{
    if (m_transport == Transport::Usb)
        m_usb->closeData();
    else if (m_transport == Transport::Tcp)
        m_socket->disconnectFromHost();
}

void Controller::startSession(Transport transport)
{
    m_transport = transport;
    QString certInfo;
    if (!checkCertificate(&certInfo))
        log(QStringLiteral("Warning: phone certificate problem (%1); the car will likely refuse it").arg(certInfo));
    PhoneSession::Config cfg;
    std::string certPem, keyPem, certError;
    if (!loadCertificateMaterial(certPem, keyPem, certError)) {
        log(QStringLiteral("Could not load phone certificate: ") + QString::fromStdString(certError));
        setStatus(tr("Certificate is not usable"), false);
        return;
    }
    cfg.certPem = std::move(certPem);
    cfg.keyPem = std::move(keyPem);
    cfg.deviceName = "Coachman";
    cfg.instanceId = instanceId().toStdString();
    // Some cars (a 2016 Honda Accord) show the phone only once it has said, over the car's
    // Bluetooth service, which phone it is.
    cfg.bluetoothAddress = m_bt->adapterAddress().toStdString();
    {
        QStringList paired;
        for (const QVariant &v : m_bt->pairedDevices()) {
            const QVariantMap d = v.toMap();
            paired << d.value(QStringLiteral("name")).toString()
                          + (d.value(QStringLiteral("connected")).toBool() ? QStringLiteral(" (connected)") : QString());
        }
        log(QStringLiteral("Bluetooth: this phone is %1; paired with %2")
                .arg(cfg.bluetoothAddress.empty() ? QStringLiteral("(unknown)") : QString::fromStdString(cfg.bluetoothAddress),
                     paired.isEmpty() ? QStringLiteral("nothing") : paired.join(QStringLiteral(", "))));
    }

    PhoneSession::Callbacks cb;
    cb.send = [this](const Bytes &b) { writeToHeadUnit(b); };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    cb.stateChanged = [this](PhoneSession::State s) { onSessionState(s); };
    cb.videoConfigured = [this](const coachman::VideoConfig &vc) { m_videoConfig = vc; };
    cb.videoFocus = [this](bool f) { onVideoFocus(f); };
    cb.touch = [this](const coachman::TouchEvent &ev) { onTouch(ev); };
    cb.key = [this](const coachman::KeyEvent &ev) {
        if (!m_screen->key(int(ev.code), ev.down) && ev.down)
            log(QStringLiteral("Car button %1 pressed (not used)").arg(ev.code));
    };
    cb.failed = [this](const std::string &why) {
        setStatus(QString::fromStdString(why), false);
        // close after the current callback has returned
        QTimer::singleShot(0, this, [this] { closeHeadUnitLink(); });
    };

    cb.audioReady = [this](PhoneSession::Sound sound, const coachman::AudioConfig &ac) {
        if (sound == PhoneSession::Sound::Speech) {
            startSpeech(ac);
            return;
        }
        m_audioConfig = ac;
        m_audioOffered = true;
        startSound();
    };
    cb.audioFocus = [this](int state, bool unsolicited) {
        const int64_t now = m_clock.nsecsElapsed() / 1000;
        if (m_voiceAsks && !unsolicited) {
            m_voiceAsks = false;
            return;
        }
        if (m_speech && m_speech->onFocus(state, unsolicited, now))
            return;
        if (m_streamer)
            m_streamer->onFocus(state, unsolicited, now);
    };
    cb.microphone = [this](bool open) { m_voice->onCarMicrophone(open, m_session->microphoneConfig()); };
    cb.microphoneData = [this](const uint8_t *samples, size_t size) { m_voice->onCarSamples(samples, size); };
    cb.audioUnderflow = [this](PhoneSession::Sound sound) {
        if (m_streamer && sound == PhoneSession::Sound::Music)
            m_streamer->onUnderflow(m_clock.nsecsElapsed() / 1000);
    };

    dropVoice();
    m_voice->resetCar();
    m_streamer.reset();
    m_speech.reset();
    m_audioOffered = false;
    m_lastCodecConfig.clear();
    m_needKeyframe = true;
    m_session.reset(new PhoneSession(cfg, cb));
    m_session->start();
    keepAwake(true);
    updateGps();
}

// The car takes sound: catch the phone's, and send it whenever there is some.
void Controller::startSound()
{
    if (!m_audioOffered || !carSound()) {
        log(QStringLiteral("Sound: off in Settings, or not offered by the car; it stays on the phone"));
        return;
    }
    m_checkingSound = false;
    coachman::AudioStreamer::Callbacks cb;
    cb.requestFocus = [this](int type) { m_session->requestAudioFocus(type); };
    constexpr auto kMusic = PhoneSession::Sound::Music;
    cb.start = [this] { m_session->startAudio(kMusic); };
    cb.stop = [this] { m_session->stopAudio(kMusic); };
    cb.hasRoom = [this](int64_t now) { return m_session->audioHasRoom(kMusic, now); };
    cb.send = [this](uint64_t ts, const uint8_t *data, size_t size) { m_session->sendAudio(kMusic, ts, data, size); };
    cb.pausePlayer = [this] { return m_media->pause(); };
    cb.resumePlayer = [this] { m_media->play(); };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    m_streamer.reset(new coachman::AudioStreamer(m_audioConfig, cb));
    m_sound->start(int(m_audioConfig.sampleRate), int(m_audioConfig.channels));
}

// The car takes speech, for directions.
void Controller::chime()
{
    if ((!m_speech && !m_preview) || m_voiceListens)
        return;
    // A soft two-note blip, 16 kHz mono, with short fades so it does not click. Goes down
    // the car's speech channel, so it ducks the music exactly like a spoken direction.
    constexpr uint32_t rate = 16000;
    const double freqs[2] = {1318.5, 1568.0}; // E6, G6
    Bytes pcm;
    for (int note = 0; note < 2; ++note) {
        const int samples = int(rate) * 110 / 1000; // 110 ms each
        const int fade = int(rate) * 12 / 1000;
        for (int i = 0; i < samples; ++i) {
            double env = 1.0;
            if (i < fade)
                env = double(i) / fade;
            else if (i > samples - fade)
                env = double(samples - i) / fade;
            const double v = 0.28 * env * std::sin(2.0 * M_PI * freqs[note] * i / rate);
            const auto s = int16_t(qBound(-1.0, v, 1.0) * 32767);
            pcm.push_back(uint8_t(s & 0xff));
            pcm.push_back(uint8_t((s >> 8) & 0xff));
        }
    }
    if (m_speech) {
        m_speech->say(pcm, rate, m_clock.nsecsElapsed() / 1000);
        m_speechTimer->start();
    } else if (m_preview) {
        m_speaker->play(pcm, rate);
    }
}

void Controller::startSpeech(const coachman::AudioConfig &config)
{
    constexpr auto kSpeech = PhoneSession::Sound::Speech;
    coachman::SpeechPlayer::Callbacks cb;
    cb.requestFocus = [this](int type) { m_session->requestAudioFocus(type); };
    cb.musicPlays = [this] { return m_streamer && m_streamer->active(); };
    cb.duckMusic = [this](bool on) {
        if (m_streamer)
            m_streamer->setDucked(on);
    };
    cb.start = [this] { m_session->startAudio(kSpeech); };
    cb.stop = [this] { m_session->stopAudio(kSpeech); };
    cb.hasRoom = [this](int64_t now) { return m_session->audioHasRoom(kSpeech, now); };
    cb.send = [this](uint64_t ts, const uint8_t *data, size_t size) { m_session->sendAudio(kSpeech, ts, data, size); };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    m_speech.reset(new coachman::SpeechPlayer(config, cb));
}

// In the car, or on the phone while its preview is open.
void Controller::speak(const QString &text)
{
    log(QStringLiteral("Says: ") + text);
    if ((!m_speech && !m_preview) || m_voiceListens)
        return; // the microphone would hear it; the turn is on the screen
    struct Words
    {
        Bytes pcm;
        uint32_t rate = 0;
        bool ok = false;
    };
    const auto words = QSharedPointer<Words>::create();
    const std::string lang = QLocale().name().left(2).toStdString(); // "cs" picks the Czech voice
    Task::run(&m_voicePool, this,
              [words, text, lang] { words->ok = coachman::synthesize(text.toStdString(), lang, words->pcm, words->rate); },
              [this, words] {
                  if (!words->ok) {
                      log(QStringLiteral("The voice failed"));
                  } else if (m_voiceListens) {
                      return;
                  } else if (m_speech) {
                      m_speech->say(words->pcm, words->rate, m_clock.nsecsElapsed() / 1000);
                      m_speechTimer->start();
                  } else if (m_preview) {
                      m_speaker->play(words->pcm, words->rate);
                  }
              });
}

void Controller::setPreview(bool on)
{
    if (on == m_preview)
        return;
    m_preview = on;
    if (!on && !m_session)
        dropVoice();
    if (on && !m_video->isRunning())
        m_screen->setDisplay(QSize(800, 480), QSize(), QSize());
    if (on) {
        m_media->findPreferred();
        m_media->refreshPosition();
    }
    updateGps();
}

void Controller::onSamples(const QByteArray &samples)
{
    if (m_checkingSound) {
        for (int i = 0; i + 1 < samples.size(); i += 2)
            m_soundPeak = qMax(m_soundPeak, qAbs(int(qint16(quint8(samples[i]) | (quint8(samples[i + 1]) << 8)))));
    } else if (m_session && m_streamer) {
        m_streamer->feed(reinterpret_cast<const uint8_t *>(samples.constData()), size_t(samples.size()),
                         m_clock.nsecsElapsed() / 1000);
    }
}

bool Controller::menuAtBottom() const
{
    return m_settings.value(QStringLiteral("menuAtBottom"), false).toBool();
}

void Controller::setMenuAtBottom(bool on)
{
    m_settings.setValue(QStringLiteral("menuAtBottom"), on);
    m_screen->setMenuAtBottom(on);
    emit settingsChanged();
}

bool Controller::appForMaps() const
{
    return !m_carAppComponent.isEmpty(); // an installed app has been chosen for the maps slot
}

void Controller::resolveCarApp()
{
    m_carApp.clear();
    m_carAppComponent.clear();
    if (!QFile::exists(QLatin1String(kDexPath))) // app streaming not built into this package
        return;
    const QString pkg = m_settings.value(QStringLiteral("mapApp")).toString();
    for (const MapApp &a : kMapApps) {
        if (pkg != QLatin1String(a.package))
            continue;
        const AndroidApp app = AndroidApp::find(pkg);
        if (app.installed()) {
            m_carApp = app.name.isEmpty() ? QString::fromLatin1(a.name) : app.name;
            m_carAppComponent = QString::fromLatin1(a.component);
        }
        break;
    }
}

QVariantList Controller::mapApps() const
{
    QVariantList out;
    if (!QFile::exists(QLatin1String(kDexPath)))
        return out;
    for (const MapApp &a : kMapApps) {
        const AndroidApp app = AndroidApp::find(QLatin1String(a.package));
        if (!app.installed())
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("name"), app.name.isEmpty() ? QString::fromLatin1(a.name) : app.name);
        m.insert(QStringLiteral("package"), QString::fromLatin1(a.package));
        out.push_back(m);
    }
    return out;
}

QString Controller::mapApp() const
{
    return m_settings.value(QStringLiteral("mapApp")).toString();
}

void Controller::setMapApp(const QString &package)
{
    m_settings.setValue(QStringLiteral("mapApp"), package);
    resolveCarApp();
    if (!m_carAppComponent.isEmpty())
        m_navigator->stop(); // no directions from both the app and our own map
    m_screen->setApp(m_carApp);
    m_screen->setAppForMaps(!m_carAppComponent.isEmpty());
    updateGps();
    updateApp();
    emit settingsChanged();
}

bool Controller::clockOnHome() const
{
    return m_settings.value(QStringLiteral("clockOnHome"), true).toBool();
}

void Controller::setClockOnHome(bool on)
{
    m_settings.setValue(QStringLiteral("clockOnHome"), on);
    m_screen->setClockOnHome(on);
    emit settingsChanged();
}

int Controller::appZoom() const
{
    return qBound(100, m_settings.value(QStringLiteral("appZoom"), 140).toInt(), 220);
}

void Controller::setAppZoom(int percent)
{
    const int p = qBound(100, percent, 220);
    m_settings.setValue(QStringLiteral("appZoom"), p);
    m_app->setDensity(p / 100.0); // re-sends the page live if the app is running
    emit settingsChanged();
}

bool Controller::mapOnHome() const
{
    return m_settings.value(QStringLiteral("mapOnHome"), true).toBool();
}

void Controller::setMapOnHome(bool on)
{
    m_settings.setValue(QStringLiteral("mapOnHome"), on);
    m_screen->setMapOnHome(on);
    emit settingsChanged();
}

QColor Controller::carAccent() const
{
    return m_screen ? m_screen->accent() : QColor();
}

void Controller::setCarAccent(const QColor &c)
{
    if (!m_screen || c == m_screen->accent())
        return;
    m_screen->setAccent(c); // the dark background stays; only the accent follows the ambience
    emit settingsChanged();
}

void Controller::startVoice()
{
    if (m_voice->state() != VoiceSearch::State::Idle)
        return;
    m_voiceListens = true;
    if (m_speaker)
        m_speaker->stop();
    if (m_streamer)
        m_streamer->setHeld(true); // the car's sound stays ours while the music rests
    m_voicePaused = m_media->pause();
    m_voiceFocus = m_session && !(m_streamer && m_streamer->active());
    if (m_voiceFocus) { // the radio
        m_voiceAsks = true;
        m_session->requestAudioFocus(coachman::AudioFocus::GainTransient);
    }
    m_voice->start(carMicrophone());
}

void Controller::dropVoice()
{
    if (m_voice->state() != VoiceSearch::State::Idle)
        m_screen->setPage(CarScreen::Page::Home); // which cancels it
    m_voice->cancel();
}

void Controller::soundAfterVoice()
{
    m_voiceListens = false;
    if (m_streamer)
        m_streamer->setHeld(false);
    if (m_voiceFocus && m_session)
        m_session->requestAudioFocus(coachman::AudioFocus::Release);
    m_voiceFocus = m_voiceAsks = false;
    if (m_voicePaused)
        m_media->play();
    m_voicePaused = false;
}

bool Controller::carMicrophone() const
{
    return m_settings.value(QStringLiteral("carMicrophone"), true).toBool();
}

void Controller::setCarMicrophone(bool on)
{
    if (on == carMicrophone())
        return;
    m_settings.setValue(QStringLiteral("carMicrophone"), on);
    m_voice->resetCar();
    emit settingsChanged();
}

bool Controller::carSound() const
{
    return m_settings.value(QStringLiteral("carSound"), true).toBool();
}

void Controller::setCarSound(bool on)
{
    if (on == carSound())
        return;
    m_settings.setValue(QStringLiteral("carSound"), on);
    emit settingsChanged();
    if (on && m_session && m_audioOffered) {
        startSound();
    } else if (!on && !m_checkingSound) {
        m_sound->stop();
        if (m_streamer)
            m_streamer->finish(m_clock.nsecsElapsed() / 1000);
        m_streamer.reset();
    }
}

void Controller::checkSound()
{
    if (m_checkingSound || m_sound->isRunning()) {
        log(QStringLiteral("Sound check: the car is using it right now"));
        return;
    }
    m_checkingSound = true;
    m_soundPeak = 0;
    log(QStringLiteral("Sound check: listening for 4 seconds; the phone should go quiet while music plays"));
    m_sound->start(48000, 2);
    QTimer::singleShot(4000, this, [this] {
        if (!m_checkingSound)
            return; // the car came in between
        m_checkingSound = false;
        const int streams = m_sound->streams();
        m_sound->stop();
        if (m_soundPeak > 0)
            log(QStringLiteral("Sound check: good, the music can go to the car (loudest %1%)")
                    .arg(qMax(1, m_soundPeak * 100 / 32768)));
        else if (streams > 0)
            log(QStringLiteral("Sound check: caught %1 stream(s), but only silence. Was music playing, and the phone's "
                               "volume up?").arg(streams));
        else
            log(QStringLiteral("Sound check: found nothing to catch. Play music on the phone, then try again"));
    });
}

void Controller::onTouch(const coachman::TouchEvent &ev)
{
    using Action = coachman::TouchEvent::Action;
    if (ev.points.empty())
        return;
    const coachman::TouchPoint &p = ev.points.front();
    switch (ev.action) {
    case Action::Press:
        m_lastTouch = QStringLiteral("%1, %2").arg(p.x).arg(p.y);
        emit lastTouchChanged();
        m_screen->touch(CarScreen::Touch::Down, int(p.x), int(p.y));
        break;
    case Action::Drag: m_screen->touch(CarScreen::Touch::Move, int(p.x), int(p.y)); break;
    case Action::Release: m_screen->touch(CarScreen::Touch::Up, int(p.x), int(p.y)); break;
    default: m_screen->touch(CarScreen::Touch::Cancel, int(p.x), int(p.y)); break; // a second finger
    }
}

void Controller::setMapPageOpen(bool open)
{
    m_mapPageOpen = open;
    updateGps();
}

void Controller::updateGps()
{
    // The car's map needs positions, unless the app does the maps.
    const bool want = m_mapPageOpen || ((m_preview || m_session) && !appForMaps());
    if (want == m_gpsOn)
        return;
    m_gpsOn = want;
    if (!m_gps) {
        m_gps = QGeoPositionInfoSource::createDefaultSource(this);
        if (!m_gps) {
            log(QStringLiteral("Map: this phone offers no positions"));
            return;
        }
        m_gps->setUpdateInterval(1000);
        connect(m_gps, &QGeoPositionInfoSource::positionUpdated, this, [this](const QGeoPositionInfo &info) {
            const QGeoCoordinate c = info.coordinate();
            if (!c.isValid())
                return;
            const auto value = [&](QGeoPositionInfo::Attribute a, double missing) {
                return info.hasAttribute(a) && info.attribute(a) == info.attribute(a) ? info.attribute(a) : missing;
            };
            m_navigator->setPosition(c.latitude(), c.longitude(), value(QGeoPositionInfo::HorizontalAccuracy, 30),
                                     value(QGeoPositionInfo::Direction, -1), value(QGeoPositionInfo::GroundSpeed, -1));
        });
        connect(m_gps, static_cast<void (QGeoPositionInfoSource::*)(QGeoPositionInfoSource::Error)>(
                           &QGeoPositionInfoSource::error),
                this, [this](QGeoPositionInfoSource::Error e) {
                    log(QStringLiteral("Map: no positions (error %1); is Location on in Sailfish's settings?").arg(int(e)));
                });
    }
    if (want)
        m_gps->startUpdates();
    else
        m_gps->stopUpdates();
}

// Asks MCE, Sailfish's power manager, not to suspend the phone with its display off.
void Controller::keepAwake(bool on)
{
    if (!on && !m_awake)
        return;
    m_awake = on;
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("com.nokia.mce"), QStringLiteral("/com/nokia/mce/request"),
        QStringLiteral("com.nokia.mce.request"),
        on ? QStringLiteral("req_cpu_keepalive_start") : QStringLiteral("req_cpu_keepalive_stop"));
    msg << QStringLiteral("harbour-coachman");
    QDBusConnection::systemBus().call(msg, QDBus::NoBlock);
}

void Controller::onSessionState(PhoneSession::State s)
{
    if (s == PhoneSession::State::Failed)
        return; // the failed callback sets the message
    if (s == PhoneSession::State::Streaming || s == PhoneSession::State::WaitingForAuth) {
        m_headUnit = QString::fromStdString(m_session->discovery().carModel);
        m_fingerprint = QString::fromStdString(m_session->headUnitFingerprint());
        if (s == PhoneSession::State::Streaming) {
            const auto &d = m_session->discovery();
            m_headUnit = QString::fromStdString(d.manufacturer + " " + d.model + " — " + d.carModel + " " + d.carYear);
        }
        emit headUnitChanged();
    }
    const bool busy = s != PhoneSession::State::Streaming && s != PhoneSession::State::Closed;
    setStatus(QString::fromLatin1(PhoneSession::stateName(s)), busy);
}

void Controller::onVideoFocus(bool focused)
{
    if (focused && !m_video->isRunning()) {
        const coachman::ChannelInfo *input = m_session ? m_session->discovery().inputChannel() : nullptr;
        const QSize touch = input ? QSize(int(input->touchWidth), int(input->touchHeight)) : QSize();
        const QSize margin(int(m_videoConfig.marginWidth), int(m_videoConfig.marginHeight));
        m_screen->setDisplay(QSize(m_videoConfig.width(), m_videoConfig.height()), margin, touch);
        log(QStringLiteral("Car screen: margins %1x%2, touch %3x%4, %5 dpi")
                .arg(margin.width()).arg(margin.height()).arg(touch.width()).arg(touch.height()).arg(m_videoConfig.dpi));
        m_media->findPreferred();
        m_media->refreshPosition();
        QString err;
        if (m_video->start(m_videoConfig.width(), m_videoConfig.height(), m_videoConfig.framesPerSecond(), &err))
            log(QStringLiteral("Encoding %1x%2").arg(m_videoConfig.width()).arg(m_videoConfig.height()));
        else
            log(QStringLiteral("Video: ") + err);
        updateApp();
        m_needKeyframe = true;
        m_lastCodecConfig.clear();
        m_framesSent = m_framesDropped = 0;
    } else if (!focused) {
        if (m_video->isRunning())
            log(QStringLiteral("Video paused: %1 frames sent, %2 dropped").arg(m_framesSent).arg(m_framesDropped));
        m_app->setShown(false);
        setAppLive(false);
        m_video->stop();
        if (m_preview)
            m_screen->setDisplay(QSize(800, 480), QSize(), QSize());
    }
    emit statusChanged();
}

void Controller::onAccessUnit(const QByteArray &data, qint64 ptsUs)
{
    if (!m_appLive)
        sendPicture(data, ptsUs);
}

// Opens the Android app when its page is first shown, and keeps it until the car is gone.
void Controller::updateApp()
{
    const bool shown = m_screen->showsApp();
    if (!shown)
        m_appFailed = false; // coming back tries again
    if (shown && !m_video->isRunning()) {
        m_screen->setAppStatus(tr("Shown on the car's screen only"));
        return;
    }
    if (shown && !m_app->isRunning() && !m_appFailed && !m_carAppComponent.isEmpty()) {
        m_app->start(m_carAppComponent, QSize(m_videoConfig.width(), m_videoConfig.height()),
                     m_screen->appRect(), qBound(1, int(m_videoConfig.framesPerSecond()), 25));
        if (m_app->isRunning())
            m_screen->setAppStatus(tr("Opening…"));
    }
    if (!m_app->isRunning())
        return;
    if (shown) {
        m_app->setPage(m_screen->appRect());
        m_app->setOverlay(m_screen->appOverlay());
    }
    m_app->setShown(shown);
    if (!shown)
        setAppLive(false);
}

void Controller::setAppLive(bool live)
{
    if (live == m_appLive)
        return;
    m_appLive = live;
    m_needKeyframe = true;
    m_video->setPaused(live);
}

void Controller::requestKeyframe()
{
    if (m_appLive)
        m_app->requestKeyframe();
    else
        m_video->requestKeyframe();
}

void Controller::sendPicture(const QByteArray &data, qint64 ptsUs)
{
    if (!m_session || m_session->state() != PhoneSession::State::Streaming)
        return;

    const coachman::SplitAccessUnit au =
        coachman::splitAccessUnit(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));

    if (m_needKeyframe && !au.keyframe)
        return; // wait for a picture the car can start decoding from

    if (!au.codecConfig.empty()) {
        const QByteArray config(reinterpret_cast<const char *>(au.codecConfig.data()), int(au.codecConfig.size()));
        if (config != m_lastCodecConfig) {
            if (!m_session->canSendVideo()) {
                m_needKeyframe = true;
                requestKeyframe();
                return;
            }
            m_session->sendCodecConfig(au.codecConfig);
            m_lastCodecConfig = config;
        }
    }

    if (au.picture.empty())
        return;
    if (!m_session->sendVideoFrame(quint64(ptsUs), au.picture)) {
        // The car has not caught up; drop this frame and restart from a keyframe.
        ++m_framesDropped;
        m_needKeyframe = true;
        requestKeyframe();
        return;
    }
    if (++m_framesSent == 1)
        log(QStringLiteral("First picture sent to the car"));
    if (au.keyframe)
        m_needKeyframe = false;
}

void Controller::onSocketData()
{
    const QByteArray data = m_socket->readAll();
    if (m_session && m_transport == Transport::Tcp)
        m_session->onBytes(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
}

void Controller::onSocketClosed()
{
    if (m_transport != Transport::Tcp)
        return;
    log(QStringLiteral("Head unit connection closed"));
    endSession();
    if (m_busy || m_status == QLatin1String("Streaming"))
        setStatus(tr("Disconnected"), false);
}

void Controller::endSession()
{
    m_voicePaused = false; // unplugged: the music stays paused
    dropVoice();
    m_voiceFocus = m_voiceAsks = false;
    m_app->stop();
    setAppLive(false);
    m_video->stop();
    if (!m_checkingSound) {
        // Unplugged while playing: pause, as Android does, before the phone's speaker has it back.
        const bool playing = m_streamer && m_streamer->active() && m_media->pause();
        if (playing)
            m_sound->stopLater(800);
        else
            m_sound->stop();
    }
    m_streamer.reset();
    m_speech.reset();
    m_audioOffered = false;
    m_session.reset();
    keepAwake(false);
    updateGps();
    m_transport = Transport::None;
    if (m_preview)
        m_screen->setDisplay(QSize(800, 480), QSize(), QSize());
    emit statusChanged();
}

void Controller::teardown()
{
    if (m_session) {
        m_session->requestShutdown();
        if (m_transport == Transport::Tcp)
            m_socket->flush();
    }
    if (m_transport == Transport::Usb) {
        m_usb->hold(); // or the car would start over at once
        m_usb->closeData();
    }
    m_socket->abort();
    m_wifiJoiner->cancel();
    m_usb->releaseNetwork();
    m_bt->close();
    m_bootstrap.reset();
    m_autoAttempting = false;
    endSession();
    setStatus(haveCertificate() ? tr("Ready") : tr("Add a phone certificate in Settings"), false);
}

void Controller::stop()
{
    m_autoPaused = true; // the user asked to stop: do not auto-reconnect until they connect again
    teardown();
}

void Controller::resumeWired()
{
    m_usb->resume();
}

bool Controller::wirelessAvailable() const
{
    return COACHMAN_WIRELESS;
}

bool Controller::autoConnect() const
{
    return m_settings.value(QStringLiteral("autoConnect"), true).toBool();
}

void Controller::setAutoConnect(bool on)
{
    if (on == autoConnect())
        return;
    m_settings.setValue(QStringLiteral("autoConnect"), on);
    if (on)
        m_autoPaused = false; // turning it on means: try again now
    emit settingsChanged();
}

QString Controller::autoConnectDevice() const
{
    return m_settings.value(QStringLiteral("preferredDeviceName")).toString();
}

bool Controller::wiredEnabled() const
{
    return m_settings.value(QStringLiteral("wiredEnabled"), false).toBool();
}

void Controller::setWiredEnabled(bool on)
{
    if (on == wiredEnabled())
        return;
    if (on && !haveCertificate()) {
        setStatus(tr("Add a phone certificate in Settings"), false);
        emit settingsChanged(); // flip the switch back in the UI
        return;
    }
    m_settings.setValue(QStringLiteral("wiredEnabled"), on);
    emit settingsChanged();
    if (!on && m_transport == Transport::Usb)
        teardown(); // just drop the USB session; don't pause wireless auto-connect
    m_usb->setEnabled(on, usbSwitchMode());
}

bool Controller::usbSwitchMode() const
{
    // Not the older "usbSwitchMode" key: that one was off by default, which real cars ignore.
    return m_settings.value(QStringLiteral("usbPhoneFirst"), true).toBool();
}

void Controller::setUsbSwitchMode(bool on)
{
    if (on == usbSwitchMode())
        return;
    m_settings.setValue(QStringLiteral("usbPhoneFirst"), on);
    emit settingsChanged();
    if (wiredEnabled())
        m_usb->setEnabled(true, on); // re-applies with the new mode
}

QString Controller::wiredState() const
{
    return m_usb->state();
}

QString Controller::wiredDetail() const
{
    return m_usb->detail();
}

void Controller::checkUsbSupport()
{
    m_usb->probe();
}

void Controller::onUsbCarConnected()
{
    if (m_session) {
        log(QStringLiteral("USB: car connected, but a session is already running"));
        m_usb->closeData();
        return;
    }
    if (!haveCertificate()) {
        log(QStringLiteral("USB: car connected, but no phone certificate is set"));
        m_usb->closeData();
        return;
    }
    m_socket->abort();
    log(QStringLiteral("Car connected over USB"));
    setStatus(tr("Car connected over USB"), true);
    startSession(Transport::Usb);
}

void Controller::onUsbData(const QByteArray &data)
{
    if (m_session && m_transport == Transport::Usb)
        m_session->onBytes(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
}

void Controller::onUsbCarDisconnected()
{
    if (m_transport != Transport::Usb)
        return;
    log(QStringLiteral("USB link to the car closed"));
    if (m_session && m_session->state() == PhoneSession::State::Streaming)
        log(QStringLiteral("The car dropped the link while showing Coachman: ")
            + QString::fromStdString(m_session->recentTraffic()));
    endSession();
    setStatus(tr("Wired: waiting for the car"), false);
}
