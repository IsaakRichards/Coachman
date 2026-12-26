// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Telephony.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QMap>
#include <QPair>
#include <QTimer>
#include <QVector>

namespace {
const QString kService = QStringLiteral("org.ofono");
const QString kManager = QStringLiteral("org.ofono.Manager");
const QString kVoiceMgr = QStringLiteral("org.ofono.VoiceCallManager");
const QString kVoiceCall = QStringLiteral("org.ofono.VoiceCall");
const QString kCallVolume = QStringLiteral("org.ofono.CallVolume");

// a(oa{sv}) — a list of (object path, properties) — as oFono returns for GetModems/GetCalls.
QVector<QPair<QString, QVariantMap>> readObjectList(const QDBusMessage &reply)
{
    QVector<QPair<QString, QVariantMap>> out;
    if (reply.arguments().isEmpty())
        return out;
    const QDBusArgument arg = reply.arguments().first().value<QDBusArgument>();
    arg.beginArray();
    while (!arg.atEnd()) {
        arg.beginStructure();
        QDBusObjectPath path;
        QVariantMap props;
        arg >> path >> props;
        arg.endStructure();
        out.append({path.path(), props});
    }
    arg.endArray();
    return out;
}
} // namespace

Telephony::Telephony(QObject *parent)
    : QObject(parent), m_bus(QDBusConnection::systemBus()), m_tick(new QTimer(this))
{
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, &Telephony::onTick);
    findModem();
}

void Telephony::findModem()
{
    QDBusMessage m = QDBusMessage::createMethodCall(kService, QStringLiteral("/"), kManager,
                                                    QStringLiteral("GetModems"));
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusMessage reply = w->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            emit logLine(QStringLiteral("Phone: oFono not reachable: ") + reply.errorMessage());
            return;
        }
        const auto modems = readObjectList(reply);
        if (modems.isEmpty()) {
            emit logLine(QStringLiteral("Phone: no modem"));
            return;
        }
        useModem(modems.first().first); // one modem is the normal case
    });
}

void Telephony::useModem(const QString &modem)
{
    m_modem = modem;
    emit logLine(QStringLiteral("Phone: using modem ") + modem);
    m_bus.connect(kService, modem, kVoiceMgr, QStringLiteral("CallAdded"), this,
                  SLOT(onCallAdded(QDBusObjectPath, QVariantMap)));
    m_bus.connect(kService, modem, kVoiceMgr, QStringLiteral("CallRemoved"), this,
                  SLOT(onCallRemoved(QDBusObjectPath)));
    refreshCalls();
}

void Telephony::refreshCalls()
{
    QDBusMessage m = QDBusMessage::createMethodCall(kService, m_modem, kVoiceMgr, QStringLiteral("GetCalls"));
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusMessage reply = w->reply();
        if (reply.type() == QDBusMessage::ErrorMessage)
            return;
        const auto calls = readObjectList(reply);
        if (!calls.isEmpty() && m_call.isEmpty())
            adopt(calls.first().first, calls.first().second);
    });
}

void Telephony::onCallAdded(const QDBusObjectPath &path, const QVariantMap &props)
{
    if (m_call.isEmpty()) // one call at a time is all this screen handles
        adopt(path.path(), props);
}

void Telephony::onCallRemoved(const QDBusObjectPath &path)
{
    if (path.path() == m_call)
        clearCall();
}

void Telephony::adopt(const QString &callPath, const QVariantMap &props)
{
    m_call = callPath;
    m_bus.connect(kService, callPath, kVoiceCall, QStringLiteral("PropertyChanged"), this,
                  SLOT(onCallPropertyChanged(QString, QDBusVariant)));
    applyProps(props);
}

void Telephony::clearCall()
{
    if (!m_call.isEmpty())
        m_bus.disconnect(kService, m_call, kVoiceCall, QStringLiteral("PropertyChanged"), this,
                         SLOT(onCallPropertyChanged(QString, QDBusVariant)));
    m_call.clear();
    m_name.clear();
    m_number.clear();
    m_lookedUp.clear();
    setState(State::None); // stops the timer and emits changed
}

namespace {
// All the digits of a number, dropping spaces, punctuation and any leading +.
QString digitsOnly(const QString &number)
{
    QString d;
    for (QChar c : number)
        if (c.isDigit())
            d.append(c);
    return d;
}

// The last up to nine digits of a number, for matching regardless of spacing or country code.
QString digitsTail(const QString &number)
{
    return digitsOnly(number).right(9);
}

// A name lower-cased with diacritics folded away (á→a, č→c, Ø→o …), keeping letters, digits
// and single spaces, so "Čížek" and "cizek" match. Non-Latin scripts fold to themselves, so
// substring matching still works for them.
QString fold(const QString &s)
{
    const QString n = s.normalized(QString::NormalizationForm_KD).toLower();
    QString out;
    for (QChar c : n) {
        const QChar::Category cat = c.category();
        if (cat == QChar::Mark_NonSpacing || cat == QChar::Mark_SpacingCombining || cat == QChar::Mark_Enclosing)
            continue; // a combining accent left over from the decomposition
        if (c.isSpace())
            out.append(QLatin1Char(' '));
        else if (c.isLetterOrNumber())
            out.append(c);
    }
    return out;
}
} // namespace

void Telephony::setContacts(const QVector<ContactRec> &contacts)
{
    m_phonebook = contacts;
    int favs = 0;
    for (const ContactRec &c : contacts)
        if (c.favorite)
            ++favs;
    emit logLine(QStringLiteral("Phone: %1 contacts cached (%2 favourite)").arg(contacts.size()).arg(favs));
    // A call may already be on screen with only a number: fill its name now.
    if (!m_number.isEmpty() && m_name.isEmpty()) {
        const QString n = contactName(m_number);
        if (!n.isEmpty()) {
            m_name = n;
            emit changed();
        }
    }
}

QVector<Telephony::Entry> Telephony::favorites() const
{
    QVector<Entry> out;
    // One entry per favourite contact: its primary number, not every number it has.
    for (const ContactRec &c : m_phonebook)
        if (c.favorite && c.primary && !c.number.isEmpty())
            out.append({c.name.isEmpty() ? c.number : c.name, c.number});
    return out;
}

QVector<Telephony::Entry> Telephony::search(const QString &query) const
{
    const QString raw = query.trimmed();
    QVector<Entry> out;
    if (raw.isEmpty())
        return out;
    // Letters mean a search by name (full keyboard); otherwise the digits match a number.
    bool hasLetter = false;
    for (QChar c : raw)
        if (c.isLetter()) {
            hasLetter = true;
            break;
        }
    const QString wantName = hasLetter ? fold(raw) : QString();
    const QString wantDigits = hasLetter ? QString() : digitsOnly(raw);
    if (wantName.isEmpty() && wantDigits.isEmpty())
        return out;
    for (const ContactRec &c : m_phonebook) {
        if (c.number.isEmpty())
            continue;
        bool nameMatch = false, hit = false;
        if (!wantName.isEmpty()) {
            nameMatch = !c.name.isEmpty() && fold(c.name).contains(wantName);
            hit = nameMatch;
        } else {
            hit = digitsOnly(c.number).contains(wantDigits);
        }
        if (!hit)
            continue;
        // A name match lists a contact once, on its primary number; a number match lists the
        // number that actually matched, even when it is not the primary one.
        if (nameMatch && !c.primary)
            continue;
        out.append({c.name.isEmpty() ? c.number : c.name, c.number});
        if (out.size() >= 50) // the screen shows only a few; typing more narrows it
            break;
    }
    return out;
}

void Telephony::dial(const QString &number)
{
    if (m_modem.isEmpty() || number.isEmpty())
        return;
    emit logLine(QStringLiteral("Phone: dialing ") + number);
    QDBusMessage m = QDBusMessage::createMethodCall(kService, m_modem, kVoiceMgr, QStringLiteral("Dial"));
    m << number << QString(); // number, default caller-id
    m_bus.asyncCall(m);
}

QString Telephony::contactName(const QString &number) const
{
    const QString want = digitsTail(number);
    if (want.isEmpty())
        return QString();
    for (const ContactRec &c : m_phonebook)
        if (digitsTail(c.number) == want)
            return c.name;
    return QString();
}

void Telephony::applyProps(const QVariantMap &props)
{
    if (props.contains(QStringLiteral("LineIdentification")))
        m_number = props.value(QStringLiteral("LineIdentification")).toString();
    if (props.contains(QStringLiteral("Name")))
        m_name = props.value(QStringLiteral("Name")).toString();
    // The network rarely sends a name; fill it from the phone's contacts, once per number.
    if (m_name.isEmpty() && !m_number.isEmpty() && m_number != m_lookedUp) {
        m_lookedUp = m_number;
        const QString found = contactName(m_number);
        if (!found.isEmpty())
            m_name = found;
    }
    const QString s = props.value(QStringLiteral("State")).toString();
    State next = m_state;
    if (s == QLatin1String("incoming") || s == QLatin1String("waiting"))
        next = State::Incoming;
    else if (s == QLatin1String("dialing") || s == QLatin1String("alerting"))
        next = State::Dialing;
    else if (s == QLatin1String("active") || s == QLatin1String("held"))
        next = State::Active;
    else if (s == QLatin1String("disconnected"))
        next = State::None;
    if (!s.isEmpty())
        setState(next);
    else
        emit changed(); // name/number only
}

void Telephony::onCallPropertyChanged(const QString &name, const QDBusVariant &value)
{
    if (name == QLatin1String("State"))
        applyProps({{QStringLiteral("State"), value.variant()}});
    else if (name == QLatin1String("LineIdentification")) {
        m_number = value.variant().toString();
        emit changed();
    } else if (name == QLatin1String("Name")) {
        m_name = value.variant().toString();
        emit changed();
    }
}

void Telephony::setState(State s)
{
    if (s == m_state) {
        emit changed(); // name/number may still have changed
        return;
    }
    m_state = s;
    if (s == State::Active) {
        m_seconds = 0;
        m_tick->start();
    } else {
        m_tick->stop();
        if (s == State::None) {
            m_seconds = 0;
            m_muted = false;
        }
    }
    emit changed();
}

void Telephony::onTick()
{
    ++m_seconds;
    emit ticked();
}

void Telephony::answer()
{
    if (m_call.isEmpty())
        return;
    m_bus.asyncCall(QDBusMessage::createMethodCall(kService, m_call, kVoiceCall, QStringLiteral("Answer")));
}

void Telephony::hangup()
{
    if (m_call.isEmpty())
        return;
    m_bus.asyncCall(QDBusMessage::createMethodCall(kService, m_call, kVoiceCall, QStringLiteral("Hangup")));
}

void Telephony::toggleMute()
{
    if (m_modem.isEmpty())
        return;
    const bool next = !m_muted;
    QDBusMessage m = QDBusMessage::createMethodCall(kService, m_modem, kCallVolume, QStringLiteral("SetProperty"));
    m << QStringLiteral("Muted") << QVariant::fromValue(QDBusVariant(next));
    m_bus.asyncCall(m);
    m_muted = next; // optimistic; a PropertyChanged would confirm it
    emit changed();
}
