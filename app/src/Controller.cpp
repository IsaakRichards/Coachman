// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Controller.h"

#include "BluetoothLink.h"
#include "UsbLink.h"
#include "VideoSource.h"
#include "WifiJoiner.h"

#include "coachman/H264.h"
#include "coachman/Tls.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QStandardPaths>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpSocket>
#include <QTime>
#include <QTimer>

using coachman::Bytes;
using coachman::PhoneSession;

namespace {
QString dataDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
} // namespace

Controller::Controller(QObject *parent)
    : QObject(parent),
      m_settings(QStringLiteral("org.isaakrichards"), QStringLiteral("harbour-coachman")),
      m_bt(new BluetoothLink(this)),
      m_wifiJoiner(new WifiJoiner(this)),
      m_socket(new QTcpSocket(this)),
      m_video(new VideoSource(this)),
      m_usb(new UsbLink(this)),
      m_net(new QNetworkAccessManager(this))
{
    connect(m_bt, &BluetoothLink::connected, this, &Controller::onBluetoothConnected);
    connect(m_bt, &BluetoothLink::dataReceived, this, &Controller::onBluetoothData);
    connect(m_bt, &BluetoothLink::error, this, [this](const QString &e) {
        log(e);
        if (!m_session)
            setStatus(QStringLiteral("Bluetooth connection failed"), false);
    });

    connect(m_wifiJoiner, &WifiJoiner::progress, this, &Controller::log);
    connect(m_wifiJoiner, &WifiJoiner::joined, this, &Controller::onWifiJoined);
    connect(m_wifiJoiner, &WifiJoiner::failed, this, &Controller::onWifiFailed);

    connect(m_socket, &QTcpSocket::connected, this, &Controller::onSocketConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &Controller::onSocketData);
    connect(m_socket, &QTcpSocket::disconnected, this, &Controller::onSocketClosed);
    connect(m_socket, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error),
            this, [this](QAbstractSocket::SocketError) {
                log(QStringLiteral("Connection: ") + m_socket->errorString());
                if (m_transport != Transport::Tcp && m_session)
                    return;
                if (!m_session || m_session->state() != PhoneSession::State::Closed)
                    setStatus(QStringLiteral("Connection lost"), false);
                endSession();
            });

    connect(m_video, &VideoSource::accessUnit, this, &Controller::onAccessUnit, Qt::QueuedConnection);

    connect(m_usb, &UsbLink::stateChanged, this, &Controller::wiredStateChanged);
    connect(m_usb, &UsbLink::logLine, this, &Controller::log);
    connect(m_usb, &UsbLink::carConnected, this, &Controller::onUsbCarConnected);
    connect(m_usb, &UsbLink::dataReceived, this, &Controller::onUsbData);
    connect(m_usb, &UsbLink::carDisconnected, this, &Controller::onUsbCarDisconnected);
    if (wiredEnabled())
        m_usb->setEnabled(true, usbSwitchMode());

    QTimer::singleShot(0, this, [this] {
        QString err;
        if (m_bt->registerProfile(&err))
            log(QStringLiteral("Ready for wireless Android Auto"));
        else
            log(QStringLiteral("Bluetooth profile not registered: ") + err);
    });

    setStatus(haveCertificate() ? QStringLiteral("Ready") : QStringLiteral("Add a phone certificate in Settings"), false);
}

Controller::~Controller()
{
    m_video->stop();
}

void Controller::log(const QString &line)
{
    emit logLine(QTime::currentTime().toString(QStringLiteral("HH:mm:ss ")) + line);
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

void Controller::setCertificatePath(const QString &path)
{
    m_settings.setValue(QStringLiteral("certificatePath"), path);
    emit settingsChanged();
}

void Controller::setKeyPath(const QString &path)
{
    m_settings.setValue(QStringLiteral("keyPath"), path);
    emit settingsChanged();
}

bool Controller::haveCertificate() const
{
    return QFileInfo(certificatePath()).isReadable() && QFileInfo(keyPath()).isReadable();
}

bool Controller::checkCertificate(QString *info) const
{
    if (!haveCertificate()) {
        if (info)
            *info = QStringLiteral("Files not found");
        return false;
    }
    std::string certPem, keyPem, err;
    if (!coachman::loadCertificateFiles(QFile::encodeName(certificatePath()).toStdString(),
                                        QFile::encodeName(keyPath()).toStdString(), certPem, keyPem, err)) {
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
        setStatus(QStringLiteral("Ready"), false);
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
            setStatus(QStringLiteral("Ready"), false);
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
                    setStatus(QStringLiteral("Ready"), false);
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
                    setStatus(QStringLiteral("Ready"), false);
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
    if (!haveCertificate()) {
        setStatus(QStringLiteral("Add a phone certificate in Settings"), false);
        return;
    }
    stop();
    setStatus(QStringLiteral("Calling the car over Bluetooth"), true);
    m_bt->connectTo(devicePath);
}

void Controller::onBluetoothConnected(const QString &name)
{
    log(QStringLiteral("Bluetooth link to %1").arg(name));
    if (!haveCertificate()) {
        log(QStringLiteral("Ignoring the car: no phone certificate set"));
        m_bt->close();
        return;
    }
    setStatus(QStringLiteral("Talking to %1").arg(name), true);

    coachman::WirelessBootstrap::Callbacks cb;
    cb.send = [this](const Bytes &b) {
        m_bt->write(QByteArray(reinterpret_cast<const char *>(b.data()), int(b.size())));
    };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    cb.ready = [this](const coachman::WifiDetails &d) {
        m_wifi = d;
        emit wifiChanged();
        setStatus(QStringLiteral("Joining the car's Wi-Fi"), true);
        m_wifiJoiner->join(QString::fromStdString(d.ssid), QString::fromStdString(d.key));
    };
    cb.failed = [this](const std::string &s) { log(QString::fromStdString(s)); };
    m_bootstrap.reset(new coachman::WirelessBootstrap(cb));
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
    startTcp(QString::fromStdString(m_wifi.headUnitIp), m_wifi.headUnitPort);
}

void Controller::onWifiFailed(const QString &reason, int status)
{
    log(reason);
    setStatus(QStringLiteral("Join \"%1\" by hand, then tap Continue").arg(wifiSsid()), false);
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
    startTcp(QString::fromStdString(m_wifi.headUnitIp), m_wifi.headUnitPort);
}

void Controller::connectDirect(const QString &host, int port)
{
    if (!haveCertificate()) {
        setStatus(QStringLiteral("Add a phone certificate in Settings"), false);
        return;
    }
    stop();
    startTcp(host, quint16(port));
}

void Controller::startTcp(const QString &host, quint16 port)
{
    setStatus(QStringLiteral("Connecting to %1:%2").arg(host).arg(port), true);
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
    cfg.certPem = readFile(certificatePath()).toStdString();
    cfg.keyPem = readFile(keyPath()).toStdString();
    cfg.deviceName = "Coachman";

    PhoneSession::Callbacks cb;
    cb.send = [this](const Bytes &b) { writeToHeadUnit(b); };
    cb.log = [this](const std::string &s) { log(QString::fromStdString(s)); };
    cb.stateChanged = [this](PhoneSession::State s) { onSessionState(s); };
    cb.videoConfigured = [this](const coachman::VideoConfig &vc) { m_videoConfig = vc; };
    cb.videoFocus = [this](bool f) { onVideoFocus(f); };
    cb.touch = [this](const coachman::TouchEvent &ev) {
        if (ev.points.empty())
            return;
        m_lastTouch = QStringLiteral("%1, %2").arg(ev.points.front().x).arg(ev.points.front().y);
        emit lastTouchChanged();
    };
    cb.failed = [this](const std::string &why) {
        setStatus(QString::fromStdString(why), false);
        // close after the current callback has returned
        QTimer::singleShot(0, this, [this] { closeHeadUnitLink(); });
    };

    m_lastCodecConfig.clear();
    m_needKeyframe = true;
    m_session.reset(new PhoneSession(cfg, cb));
    m_session->start();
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
        QString err;
        if (m_video->start(m_videoConfig.width(), m_videoConfig.height(), m_videoConfig.framesPerSecond(), &err))
            log(QStringLiteral("Encoding %1x%2 with %3").arg(m_videoConfig.width()).arg(m_videoConfig.height())
                    .arg(m_video->encoderName()));
        else
            log(QStringLiteral("Video: ") + err);
        m_needKeyframe = true;
        m_lastCodecConfig.clear();
    } else if (!focused) {
        m_video->stop();
    }
    emit statusChanged();
}

void Controller::onAccessUnit(const QByteArray &data, qint64 ptsUs)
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
            if (!m_session->canSendVideo())
                return;
            m_session->sendCodecConfig(au.codecConfig);
            m_lastCodecConfig = config;
        }
    }

    if (au.picture.empty())
        return;
    if (!m_session->sendVideoFrame(quint64(ptsUs), au.picture)) {
        // The car has not caught up; drop this frame and restart from a keyframe.
        m_needKeyframe = true;
        m_video->requestKeyframe();
        return;
    }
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
        setStatus(QStringLiteral("Disconnected"), false);
}

void Controller::endSession()
{
    m_video->stop();
    m_session.reset();
    m_transport = Transport::None;
    emit statusChanged();
}

void Controller::stop()
{
    if (m_session) {
        m_session->requestShutdown();
        if (m_transport == Transport::Tcp)
            m_socket->flush();
    }
    if (m_transport == Transport::Usb)
        m_usb->closeData(); // the car is then asked to start over; turn Wired off to stop for good
    m_socket->abort();
    m_wifiJoiner->cancel();
    m_bt->close();
    m_bootstrap.reset();
    endSession();
    setStatus(haveCertificate() ? QStringLiteral("Ready") : QStringLiteral("Add a phone certificate in Settings"), false);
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
        setStatus(QStringLiteral("Add a phone certificate in Settings"), false);
        emit settingsChanged(); // flip the switch back in the UI
        return;
    }
    m_settings.setValue(QStringLiteral("wiredEnabled"), on);
    emit settingsChanged();
    if (!on && m_transport == Transport::Usb)
        stop();
    m_usb->setEnabled(on, usbSwitchMode());
}

bool Controller::usbSwitchMode() const
{
    return m_settings.value(QStringLiteral("usbSwitchMode"), false).toBool();
}

void Controller::setUsbSwitchMode(bool on)
{
    if (on == usbSwitchMode())
        return; // the settings page sets this when it opens
    m_settings.setValue(QStringLiteral("usbSwitchMode"), on);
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
    setStatus(QStringLiteral("Car connected over USB"), true);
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
    endSession();
    setStatus(QStringLiteral("Wired: waiting for the car"), false);
}
