// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ties the pieces together for the QML UI:
//   Bluetooth bootstrap -> join car Wi-Fi -> TCP -> PhoneSession -> video.
#pragma once

#include "coachman/PhoneSession.h"
#include "coachman/WirelessBootstrap.h"

#include <QObject>
#include <QSettings>
#include <QString>
#include <QVariantList>

#include <memory>

class BluetoothLink;
class QNetworkAccessManager;
class QTcpSocket;
class UsbLink;
class VideoSource;
class WifiJoiner;

class Controller : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(bool streaming READ streaming NOTIFY statusChanged)
    Q_PROPERTY(QString headUnit READ headUnit NOTIFY headUnitChanged)
    Q_PROPERTY(QString headUnitFingerprint READ headUnitFingerprint NOTIFY headUnitChanged)
    Q_PROPERTY(QString wifiSsid READ wifiSsid NOTIFY wifiChanged)
    Q_PROPERTY(QString wifiKey READ wifiKey NOTIFY wifiChanged)
    Q_PROPERTY(QString lastTouch READ lastTouch NOTIFY lastTouchChanged)
    Q_PROPERTY(QString certificatePath READ certificatePath WRITE setCertificatePath NOTIFY settingsChanged)
    Q_PROPERTY(QString keyPath READ keyPath WRITE setKeyPath NOTIFY settingsChanged)
    Q_PROPERTY(bool haveCertificate READ haveCertificate NOTIFY settingsChanged)
    // The certificate and key parse, match and have not expired.
    Q_PROPERTY(bool certificateValid READ certificateValid NOTIFY settingsChanged)
    // One line for Settings: "Valid — expires …", "Expired on …", or what is wrong.
    Q_PROPERTY(QString certificateInfo READ certificateInfo NOTIFY settingsChanged)
    Q_PROPERTY(QString certUrl READ certUrl WRITE setCertUrl NOTIFY settingsChanged)
    Q_PROPERTY(QString keyUrl READ keyUrl WRITE setKeyUrl NOTIFY settingsChanged)
    Q_PROPERTY(bool wiredEnabled READ wiredEnabled WRITE setWiredEnabled NOTIFY settingsChanged)
    Q_PROPERTY(bool usbSwitchMode READ usbSwitchMode WRITE setUsbSwitchMode NOTIFY settingsChanged)
    Q_PROPERTY(QString wiredState READ wiredState NOTIFY wiredStateChanged)
    Q_PROPERTY(QString wiredDetail READ wiredDetail NOTIFY wiredStateChanged)

public:
    explicit Controller(QObject *parent = nullptr);
    ~Controller();

    QString status() const { return m_status; }
    bool busy() const { return m_busy; }
    bool streaming() const;
    QString headUnit() const { return m_headUnit; }
    QString headUnitFingerprint() const { return m_fingerprint; }
    QString wifiSsid() const { return QString::fromStdString(m_wifi.ssid); }
    QString wifiKey() const { return QString::fromStdString(m_wifi.key); }
    QString lastTouch() const { return m_lastTouch; }
    QString certificatePath() const;
    QString keyPath() const;
    void setCertificatePath(const QString &path);
    void setKeyPath(const QString &path);
    bool haveCertificate() const;
    bool certificateValid() const;
    QString certificateInfo() const;
    QString certUrl() const;
    QString keyUrl() const;
    void setCertUrl(const QString &url);
    void setKeyUrl(const QString &url);
    bool wiredEnabled() const;
    void setWiredEnabled(bool on);
    bool usbSwitchMode() const;
    void setUsbSwitchMode(bool on);
    QString wiredState() const;
    QString wiredDetail() const;

    Q_INVOKABLE QVariantList pairedDevices() const;
    Q_INVOKABLE void connectWireless(const QString &devicePath);
    Q_INVOKABLE void connectDirect(const QString &host, int port);
    Q_INVOKABLE void continueAfterManualWifi(); // the user joined the car's Wi-Fi by hand
    Q_INVOKABLE void stop();
    Q_INVOKABLE bool generateTestCertificate();
    // Downloads a certificate (and key, or a combined PEM if keyUrl is empty) the user points at.
    Q_INVOKABLE void downloadCertificate(const QString &certUrl, const QString &keyUrl);
    // Uses a certificate+key file already on the phone (one combined PEM, or call setCertificatePath/KeyPath).
    Q_INVOKABLE bool useCombinedPemFile(const QString &path);
    Q_INVOKABLE void checkUsbSupport();

signals:
    void statusChanged();
    void headUnitChanged();
    void wifiChanged();
    void lastTouchChanged();
    void settingsChanged();
    void wiredStateChanged();
    void logLine(const QString &line);

private slots:
    void onBluetoothConnected(const QString &name);
    void onBluetoothData(const QByteArray &data);
    void onWifiJoined(const QString &ipv4);
    void onWifiFailed(const QString &reason, int status);
    void onSocketConnected();
    void onSocketData();
    void onSocketClosed();
    void onAccessUnit(const QByteArray &data, qint64 ptsUs);
    void onUsbCarConnected();
    void onUsbData(const QByteArray &data);
    void onUsbCarDisconnected();

private:
    void log(const QString &line);
    void setStatus(const QString &status, bool busy);
    void startTcp(const QString &host, quint16 port);
    enum class Transport { None, Tcp, Usb };
    void startSession(Transport transport);
    // Loads the configured files and checks them; fills info with a one-line summary.
    bool checkCertificate(QString *info) const;
    bool writeCertFiles(const QByteArray &cert, const QByteArray &key); // key empty => cert is combined PEM
    void writeToHeadUnit(const coachman::Bytes &bytes);
    void closeHeadUnitLink();
    void endSession();
    void onSessionState(coachman::PhoneSession::State s);
    void onVideoFocus(bool focused);

    QSettings m_settings;
    BluetoothLink *m_bt;
    WifiJoiner *m_wifiJoiner;
    QTcpSocket *m_socket;
    VideoSource *m_video;
    UsbLink *m_usb;
    QNetworkAccessManager *m_net = nullptr;
    Transport m_transport = Transport::None;

    std::unique_ptr<coachman::WirelessBootstrap> m_bootstrap;
    std::unique_ptr<coachman::PhoneSession> m_session;
    coachman::WifiDetails m_wifi;
    coachman::VideoConfig m_videoConfig;

    QString m_status;
    bool m_busy = false;
    QString m_headUnit;
    QString m_fingerprint;
    QString m_lastTouch;
    QByteArray m_lastCodecConfig;
    bool m_needKeyframe = true;
};
