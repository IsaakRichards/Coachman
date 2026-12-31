// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Talks to coachman-usbd, the root helper that turns the USB port into an
// Android accessory for the car (see tools/usbd/main.cpp).
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>

class QLocalSocket;
class QTimer;

class UsbLink : public QObject
{
    Q_OBJECT
public:
    explicit UsbLink(QObject *parent = nullptr);

    // Turns wired mode on or off in the helper. switchMode: show up as the phone
    // first and switch when the car asks, instead of as an accessory right away.
    void setEnabled(bool enabled, bool switchMode);
    // After this session, leave the car alone until it is unplugged or resume().
    void hold() { sendCommand(QStringLiteral("hold")); }
    void resume() { sendCommand(QStringLiteral("resume")); }
    void probe();
    // Asks the root helper to join a ConnMan Wi-Fi service, or with an empty path
    // to turn Wi-Fi on. False if the helper is not there. See wifiResult().
    bool joinWifi(const QString &servicePath, const QString &passphrase);
    // Asks the root helper to keep the internet on mobile data while the phone is on the
    // car's Wi-Fi (which has none), and to undo it. See the helper's MobileNet.h.
    void fixNetwork(const QString &headUnitIp);
    void releaseNetwork();
    // Route a voice-call action to the root helper (oFono denies them to the app). The
    // command is "dial <modem> <number>", "answer <callpath>", "hangup <callpath>",
    // "hangupall <modem>" or "mute <modem> <true|false>". False if the helper is not there.
    bool sendOfono(const QString &command);
    // Ask the root helper to stream the user's contacts (it can read the privileged database
    // the app cannot). The result arrives in contactsLoaded().
    void fetchContacts();
    // Ask the root helper to copy one contact's photo somewhere the app can read it (the
    // image belongs to the privileged contacts user). The result arrives in avatarReady().
    void fetchAvatar(const QString &number);
    struct Contact
    {
        bool favorite = false;
        bool primary = false; // the one number per contact to show in the favourites list
        QString number;
        QString name;
    };
    bool helperRunning() const;
    QString state() const { return m_state; }
    QString detail() const { return m_detail; }

    void write(const QByteArray &data);
    void closeData();

signals:
    void stateChanged();
    void carConnected();   // the data link is open: start an Android Auto session
    void dataReceived(const QByteArray &data);
    void carDisconnected();
    void logLine(const QString &line);
    void wifiResult(const QString &error); // empty = joined
    void contactsLoaded(const QVector<Contact> &contacts);
    void avatarReady(const QString &number, const QString &path); // path empty = no photo
    void ofonoResult(const QString &action, bool ok, const QString &error);

private:
    void connectControl();
    void sendCommand(const QString &line);
    void handleLine(const QString &line);
    void openData();

    QLocalSocket *m_ctl;
    QLocalSocket *m_data;
    QTimer *m_retry;
    QByteArray m_buffer;
    QString m_state = QStringLiteral("off");
    QString m_detail;
    bool m_enabled = false;
    bool m_switchMode = false;
    QVector<Contact> m_contacts; // accumulated between "contact …" lines and "contacts-end"
};
