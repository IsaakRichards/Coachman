// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ties the pieces together for the QML UI:
//   Bluetooth bootstrap -> join car Wi-Fi -> TCP -> PhoneSession -> video.
#pragma once

#include "coachman/AudioStreamer.h"
#include "coachman/PhoneSession.h"
#include "coachman/SpeechPlayer.h"
#include "coachman/WirelessBootstrap.h"

#include <QColor>
#include <QElapsedTimer>
#include <QFile>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QThreadPool>
#include <QVariantList>

#include <memory>
#include <string>

class QTimer;
class BluetoothLink;
class CarScreen;
class CarSound;
class MediaPlayer;
class Navigator;
class PhoneSpeaker;
class QGeoPositionInfoSource;
class QNetworkAccessManager;
class QTcpSocket;
class Telephony;
class UsbLink;
class VideoSource;
class AppScreen;
class VoiceSearch;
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
    Q_PROPERTY(int certificateMode READ certificateMode WRITE setCertificateMode NOTIFY settingsChanged)
    Q_PROPERTY(bool haveCertificate READ haveCertificate NOTIFY settingsChanged)
    // The certificate and key parse, match and have not expired.
    Q_PROPERTY(bool certificateValid READ certificateValid NOTIFY settingsChanged)
    // One line for Settings: "Valid — expires …", "Expired on …", or what is wrong.
    Q_PROPERTY(QString certificateInfo READ certificateInfo NOTIFY settingsChanged)
    Q_PROPERTY(QString certUrl READ certUrl WRITE setCertUrl NOTIFY settingsChanged)
    // Version string of the downloaded Android Auto certificate, empty if none yet.
    Q_PROPERTY(QString androidAutoVersion READ androidAutoVersion NOTIFY settingsChanged)
    Q_PROPERTY(QString keyUrl READ keyUrl WRITE setKeyUrl NOTIFY settingsChanged)
    // False while wireless Android Auto is left out of the app (COACHMAN_WIRELESS).
    Q_PROPERTY(bool wirelessAvailable READ wirelessAvailable CONSTANT)
    Q_PROPERTY(bool wiredEnabled READ wiredEnabled WRITE setWiredEnabled NOTIFY settingsChanged)
    // Keep trying to connect to the remembered car over Bluetooth whenever it is in range.
    Q_PROPERTY(bool autoConnect READ autoConnect WRITE setAutoConnect NOTIFY settingsChanged)
    // The name of that remembered car, empty until the first manual wireless connection.
    Q_PROPERTY(QString autoConnectDevice READ autoConnectDevice NOTIFY settingsChanged)
    Q_PROPERTY(bool usbSwitchMode READ usbSwitchMode WRITE setUsbSwitchMode NOTIFY settingsChanged)
    // Music plays in the car instead of on the phone while connected.
    Q_PROPERTY(bool menuAtBottom READ menuAtBottom WRITE setMenuAtBottom NOTIFY settingsChanged)
    Q_PROPERTY(bool mapOnHome READ mapOnHome WRITE setMapOnHome NOTIFY settingsChanged)
    Q_PROPERTY(QString carApp READ carApp NOTIFY settingsChanged) // with a page on the car's screen; may be empty
    Q_PROPERTY(QString testHost READ testHost NOTIFY settingsChanged) // last used for a direct connection
    Q_PROPERTY(int testPort READ testPort NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList mapApps READ mapApps NOTIFY settingsChanged) // installed apps that can take the maps slot
    Q_PROPERTY(QString mapApp READ mapApp WRITE setMapApp NOTIFY settingsChanged) // chosen app's package; "" = Coachman's own map
    Q_PROPERTY(bool clockOnHome READ clockOnHome WRITE setClockOnHome NOTIFY settingsChanged)
    Q_PROPERTY(int appZoom READ appZoom WRITE setAppZoom NOTIFY settingsChanged) // car-app UI size, percent
    // The accent colour of the car screen, bound to the phone's ambience from QML.
    Q_PROPERTY(QColor carAccent READ carAccent WRITE setCarAccent NOTIFY settingsChanged)
    Q_PROPERTY(bool carSound READ carSound WRITE setCarSound NOTIFY settingsChanged)
    Q_PROPERTY(bool carMicrophone READ carMicrophone WRITE setCarMicrophone NOTIFY settingsChanged)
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
    int certificateMode() const;
    void setCertificateMode(int mode);
    void setCertificatePath(const QString &path);
    void setKeyPath(const QString &path);
    bool haveCertificate() const;
    bool certificateValid() const;
    QString certificateInfo() const;
    QString certUrl() const;
    QString keyUrl() const;
    QString androidAutoVersion() const;
    void setCertUrl(const QString &url);
    void setKeyUrl(const QString &url);
    bool wirelessAvailable() const;
    bool wiredEnabled() const;
    void setWiredEnabled(bool on);
    bool autoConnect() const;
    void setAutoConnect(bool on);
    QString autoConnectDevice() const;
    bool usbSwitchMode() const;
    void setUsbSwitchMode(bool on);
    bool menuAtBottom() const;
    void setMenuAtBottom(bool on);
    bool mapOnHome() const;
    QString carApp() const { return m_carApp; }
    QString testHost() const;
    int testPort() const;
    bool appForMaps() const;                 // an installed app is chosen for the maps slot
    QVariantList mapApps() const;            // installed candidates: [{name, package}]
    QString mapApp() const;                  // chosen candidate's package, or ""
    void setMapApp(const QString &package);
    bool clockOnHome() const;
    void setClockOnHome(bool on);
    int appZoom() const;
    void setAppZoom(int percent);
    void setMapOnHome(bool on);
    QColor carAccent() const;
    void setCarAccent(const QColor &c);
    bool carSound() const;
    void setCarSound(bool on);
    bool carMicrophone() const;
    void setCarMicrophone(bool on);
    QString wiredState() const;
    QString wiredDetail() const;

    Navigator *navigator() const { return m_navigator; }
    CarScreen *screen() const { return m_screen; }
    // The car screen is shown on the phone, to try it without a car.
    Q_INVOKABLE void setPreview(bool on);
    // The phone's map page is open: use the GPS, which otherwise runs only in the car.
    Q_INVOKABLE void setMapPageOpen(bool open);

    Q_INVOKABLE QVariantList pairedDevices() const;
    Q_INVOKABLE void connectWireless(const QString &devicePath);
    Q_INVOKABLE void connectDirect(const QString &host, int port);
    Q_INVOKABLE void continueAfterManualWifi(); // the user joined the car's Wi-Fi by hand
    Q_INVOKABLE void stop();
    Q_INVOKABLE void resumeWired(); // after stop(), without unplugging
    // Copies the log to a dated file in Documents; returns its name, or "" on failure.
    Q_INVOKABLE QString saveLog();
    Q_INVOKABLE bool generateTestCertificate();
    // Downloads a certificate (and key, or a combined PEM if keyUrl is empty) the user points at.
    Q_INVOKABLE void downloadCertificate(const QString &certUrl, const QString &keyUrl);
    // Uses a certificate+key file already on the phone (one combined PEM, or call setCertificatePath/KeyPath).
    Q_INVOKABLE bool useCombinedPemFile(const QString &path);
    Q_INVOKABLE void checkUsbSupport();
    // Without a car: whether the phone's music can be taken from it. The answer is in the log.
    Q_INVOKABLE void checkSound();
    // Checks the Android Auto certificate repository and downloads a newer one if available.
    Q_INVOKABLE void checkForCertificateUpdate();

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
    void openLogFile();
    QString instanceId();
    void onTick();
    void setStatus(const QString &status, bool busy);
    void startTcp(const QString &host, quint16 port);
    enum class Transport { None, Tcp, Usb };
    void startSession(Transport transport);
    // Loads the configured files and checks them; fills info with a one-line summary.
    bool checkCertificate(QString *info) const;
    bool loadCertificateMaterial(std::string &certPem, std::string &keyPem, std::string &error) const;
    bool ensurePerDeviceCertificate();
    // Makes sure the Android Auto certificate is present (downloading it if not),
    // then checks the repository for a newer version.
    void ensureAndroidAutoCertificate();
    void downloadAndroidAutoCertificate(const QString &version);
    bool storeAndroidAutoCertificate(const QByteArray &certPem, const QByteArray &keyPem,
                                     const QString &version, QString *info);
    bool writeCertFiles(const QByteArray &cert, const QByteArray &key); // key empty => cert is combined PEM
    void writeToHeadUnit(const coachman::Bytes &bytes);
    void closeHeadUnitLink();
    void teardown(); // the cleanup shared by stop() and the internal re-connects
    void tryAutoConnect(); // called from onTick to reach the remembered car
    void endSession();
    void onSessionState(coachman::PhoneSession::State s);
    void onVideoFocus(bool focused);
    void startSound();
    void startSpeech(const coachman::AudioConfig &config);
    void speak(const QString &text);
    void chime(); // a short discreet tone to the car speech channel (speed-camera warning)
    void startVoice();
    void dropVoice(); // the screen it was for is gone
    void soundAfterVoice(); // the driver is done speaking
    void onSamples(const QByteArray &samples);
    void onTouch(const coachman::TouchEvent &ev);
    void keepAwake(bool on);
    void updateGps();

    QSettings m_settings;
    QFile m_logFile;
    QTimer *m_tick;
    BluetoothLink *m_bt;
    WifiJoiner *m_wifiJoiner;
    QTcpSocket *m_socket;
    VideoSource *m_video;
    AppScreen *m_app;         // an Android app on the car's screen
    QString m_carApp;         // its name
    QString m_carAppComponent; // its package/activity to launch; empty = no app chosen
    bool m_appLive = false;   // its pictures go to the car, instead of ours
    bool m_appFailed = false; // it closed; not opened again until its page is
    void updateApp();
    void resolveCarApp();     // set m_carApp/m_carAppComponent from the stored choice, if installed
    void setAppLive(bool live);
    void requestKeyframe(); // from whichever makes the pictures
    void sendPicture(const QByteArray &data, qint64 ptsUs);
    UsbLink *m_usb;
    QNetworkAccessManager *m_net = nullptr;
    CarScreen *m_screen;
    MediaPlayer *m_media; // uses m_net, so it comes after it
    Navigator *m_navigator; // so does this
    QGeoPositionInfoSource *m_gps = nullptr;
    bool m_mapPageOpen = false;
    bool m_gpsOn = false;
    Transport m_transport = Transport::None;

    std::unique_ptr<coachman::WirelessBootstrap> m_bootstrap;
    std::unique_ptr<coachman::PhoneSession> m_session;
    CarSound *m_sound;
    std::unique_ptr<coachman::AudioStreamer> m_streamer;
    std::unique_ptr<coachman::SpeechPlayer> m_speech;
    QTimer *m_speechTimer;
    QThreadPool m_voicePool; // one thread: the voice is not made for more
    PhoneSpeaker *m_speaker;
    VoiceSearch *m_voice;
    Telephony *m_telephony = nullptr;
    bool m_voiceListens = false; // so nothing else may sound
    bool m_voicePaused = false;  // the music, which goes on after it
    bool m_voiceFocus = false;   // the car's sound was taken for it
    bool m_voiceAsks = false;    // for that, and the car has not answered
    bool m_preview = false;
    coachman::AudioConfig m_audioConfig;
    bool m_audioOffered = false; // by the car, in this session
    QElapsedTimer m_clock;
    bool m_checkingSound = false;
    int m_soundPeak = 0;
    coachman::WifiDetails m_wifi;
    QString m_callPhotoNumber; // number whose contact photo was last requested, to ask once
    coachman::VideoConfig m_videoConfig;

    QString m_status;
    bool m_busy = false;
    QString m_headUnit;
    QString m_fingerprint;
    QString m_lastTouch;
    QByteArray m_lastCodecConfig;
    bool m_needKeyframe = true;
    int m_framesSent = 0;
    int m_framesDropped = 0;
    int m_ticks = 0;
    bool m_awake = false;
    QString m_preferredDevice;      // BlueZ path of the car to auto-connect to, from settings
    bool m_autoAttempting = false;  // an auto-connect ConnectProfile is in flight
    bool m_autoPaused = false;      // the user pressed Stop: no auto-connect until they reconnect
    int m_lastAutoTry = 0;          // tick of the last attempt, to space them out
};
