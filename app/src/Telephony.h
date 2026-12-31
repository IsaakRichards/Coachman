// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Phone calls through oFono (org.ofono), the telephony stack under Sailfish. Coachman only
// drives the call (answer, hang up, mute) and reports its state for the car screen; the
// call's audio goes through the car's Bluetooth hands-free, as it does with real Android
// Auto, so we do not touch it here.
#pragma once

#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <utility>

class QTimer;

class Telephony : public QObject
{
    Q_OBJECT
public:
    enum class State { None, Incoming, Dialing, Active };

    struct Entry // a contact to call
    {
        QString name;
        QString number;
    };

    struct ContactRec // one phone number from the phonebook
    {
        QString name;
        QString number;
        bool favorite = false;
        bool primary = false; // the contact's main number, shown in the favourites list
    };

    explicit Telephony(QObject *parent = nullptr);

    // The phonebook, read for us by the root helper (the app cannot reach the database).
    void setContacts(const QVector<ContactRec> &contacts);
    // Favourite contacts that have a phone number.
    QVector<Entry> favorites() const;
    // Every contact (one primary number each), favourites first then alphabetical.
    QVector<Entry> allContacts() const;
    // Contacts matching a dial-pad query: by the digits of their number, or by their name
    // through the phone keypad's letters (T9). query holds the keys typed on the pad.
    QVector<Entry> search(const QString &query) const;

    // oFono refuses voice-call *actions* (Dial/Answer/Hangup/mute) from an unprivileged app
    // (AccessDenied), though it lets us read state and signals. So route the actions through
    // the root helper when it is there; the callback sends one line ("dial <modem> <number>",
    // "answer <callpath>", "hangup <callpath>", "hangupall <modem>", "mute <modem> <bool>")
    // and returns true if it took it. Without a helper we fall back to a direct D-Bus call.
    void setCallHelper(std::function<bool(const QString &)> helper) { m_callHelper = std::move(helper); }

    State state() const { return m_state; }
    QString name() const { return m_name; }     // caller/callee name, empty if the network gave none
    QString number() const { return m_number; } // the line identification
    bool muted() const { return m_muted; }
    int seconds() const { return m_seconds; }   // how long an active call has run

public slots:
    void answer();
    void hangup();
    void toggleMute();
    void dial(const QString &number);
    // The root helper's reply to a routed action ("dial"/"answer"/… , ok, error text).
    void onCallActionResult(const QString &action, bool ok, const QString &error);

signals:
    void changed(); // state, name, number or mute changed
    void ticked();  // the active-call timer advanced a second
    void logLine(const QString &line);

private slots:
    void onCallAdded(const QDBusObjectPath &path, const QVariantMap &props);
    void onCallRemoved(const QDBusObjectPath &path);
    void onCallPropertyChanged(const QString &name, const QDBusVariant &value);
    void onTick();

private:
    void findModem();
    void refreshCalls();
    void placeDial(); // dial m_pendingNumber on the current candidate modem
    void adopt(const QString &callPath, const QVariantMap &props);
    void clearCall();
    void applyProps(const QVariantMap &props);
    void setState(State s);
    void fillName(); // set m_name from the phonebook when empty, so the caller-id always shows
    QString contactName(const QString &number) const; // name from the cached phonebook, or empty
    static QString modemOf(const QString &callPath) { return callPath.left(callPath.lastIndexOf(QLatin1Char('/'))); }

    QDBusConnection m_bus; // the system bus, where oFono lives
    QStringList m_modems;  // every voice-capable modem (dual-SIM has more than one)
    QString m_modem;       // the modem in use for the current/next call (VoiceCallManager/CallVolume)
    QString m_pendingNumber; // the number being dialled, for retrying on the other modem
    int m_dialIndex = 0;     // which m_modems entry the current dial is trying
    QString m_call;        // the current call's object path, empty if none
    State m_state = State::None;
    QString m_name, m_number;
    bool m_muted = false;
    int m_seconds = 0;
    QTimer *m_tick = nullptr;
    QVector<ContactRec> m_phonebook; // cached, from the helper
    std::function<bool(const QString &)> m_callHelper; // routes call actions via the root helper
};
