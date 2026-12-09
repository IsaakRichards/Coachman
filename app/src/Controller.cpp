// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Controller.h"

#include "BluetoothLink.h"
#include "VideoSource.h"
#include "WifiJoiner.h"

#include "coachman/H264.h"
#include "coachman/Tls.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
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

Bytes toBytes(const QByteArray &a)
{
    return Bytes(reinterpret_cast<const uint8_t *>(a.constData()),
                 reinterpret_cast<const uint8_t *>(a.constData()) + a.size());
}
} // namespace

Controller::Controller(QObject *parent)
    : QObject(parent),
      m_settings(QStringLiteral("org.isaakrichards"), QStringLiteral("harbour-coachman")),
      m_bt(new BluetoothLink(this)),
      m_wifiJoiner(new WifiJoiner(this)),
      m_socket(new QTcpSocket(this)),
      m_video(new VideoSource(this))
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
                if (!m_session || m_session->state() != PhoneSession::State::Closed)
                    setStatus(QStringLiteral("Connection lost"), false);
                endSession();
            });

    connect(m_video, &VideoSource::accessUnit, this, &Controller::onAccessUnit, Qt::QueuedConnection);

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
    startSession();
}

void Controller::startSession()
{
    PhoneSession::Config cfg;
    cfg.certPem = readFile(certificatePath()).toStdString();
    cfg.keyPem = readFile(keyPath()).toStdString();
    cfg.deviceName = "Coachman";

    PhoneSession::Callbacks cb;
    cb.send = [this](const Bytes &b) {
        m_socket->write(reinterpret_cast<const char *>(b.data()), qint64(b.size()));
    };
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
        QTimer::singleShot(0, m_socket, [this] { m_socket->disconnectFromHost(); });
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
    if (m_session)
        m_session->onBytes(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
}

void Controller::onSocketClosed()
{
    log(QStringLiteral("Head unit connection closed"));
    endSession();
    if (m_busy || m_status == QLatin1String("Streaming"))
        setStatus(QStringLiteral("Disconnected"), false);
}

void Controller::endSession()
{
    m_video->stop();
    m_session.reset();
    emit statusChanged();
}

void Controller::stop()
{
    if (m_session) {
        m_session->requestShutdown();
        m_socket->flush();
    }
    m_socket->abort();
    m_wifiJoiner->cancel();
    m_bt->close();
    m_bootstrap.reset();
    endSession();
    setStatus(haveCertificate() ? QStringLiteral("Ready") : QStringLiteral("Add a phone certificate in Settings"), false);
}
