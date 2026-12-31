// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "UsbLink.h"

#include <QLocalSocket>
#include <QTimer>

namespace {
const char *kControlPath = "/run/coachman/usbd.ctl";
const char *kDataPath = "/run/coachman/usbd.data";
} // namespace

UsbLink::UsbLink(QObject *parent)
    : QObject(parent), m_ctl(new QLocalSocket(this)), m_data(new QLocalSocket(this)), m_retry(new QTimer(this))
{
    m_retry->setInterval(3000);
    connect(m_retry, &QTimer::timeout, this, &UsbLink::connectControl);

    connect(m_ctl, &QLocalSocket::connected, this, [this] {
        m_retry->stop();
        if (m_enabled)
            sendCommand(m_switchMode ? QStringLiteral("enable switch") : QStringLiteral("enable direct"));
        else
            sendCommand(QStringLiteral("status"));
    });
    connect(m_ctl, &QLocalSocket::readyRead, this, [this] {
        m_buffer += m_ctl->readAll();
        int nl;
        while ((nl = m_buffer.indexOf('\n')) >= 0) {
            const QString line = QString::fromUtf8(m_buffer.left(nl));
            m_buffer.remove(0, nl + 1);
            handleLine(line);
        }
    });
    connect(m_ctl, &QLocalSocket::disconnected, this, [this] {
        m_state = QStringLiteral("off");
        m_detail = QStringLiteral("USB helper stopped");
        emit stateChanged();
        if (m_enabled)
            m_retry->start();
    });
    connect(m_ctl, static_cast<void (QLocalSocket::*)(QLocalSocket::LocalSocketError)>(&QLocalSocket::error), this,
            [this](QLocalSocket::LocalSocketError) {
                if (m_state != QLatin1String("off")) {
                    m_state = QStringLiteral("off");
                    emit stateChanged();
                }
                m_detail = QStringLiteral("USB helper not running (is coachman-usbd installed?)");
                emit stateChanged();
                if (m_enabled && !m_retry->isActive())
                    m_retry->start();
            });

    connect(m_data, &QLocalSocket::connected, this, &UsbLink::carConnected);
    connect(m_data, &QLocalSocket::readyRead, this, [this] { emit dataReceived(m_data->readAll()); });
    connect(m_data, &QLocalSocket::disconnected, this, &UsbLink::carDisconnected);

    QTimer::singleShot(0, this, &UsbLink::connectControl);
}

bool UsbLink::helperRunning() const
{
    return m_ctl->state() == QLocalSocket::ConnectedState;
}

void UsbLink::connectControl()
{
    if (m_ctl->state() != QLocalSocket::UnconnectedState)
        return;
    m_ctl->connectToServer(QString::fromLatin1(kControlPath));
}

void UsbLink::sendCommand(const QString &line)
{
    if (m_ctl->state() == QLocalSocket::ConnectedState)
        m_ctl->write((line + QLatin1Char('\n')).toUtf8());
}

void UsbLink::setEnabled(bool enabled, bool switchMode)
{
    m_enabled = enabled;
    m_switchMode = switchMode;
    if (!helperRunning()) {
        connectControl(); // the command goes out once connected
        if (enabled)
            m_retry->start();
        return;
    }
    if (enabled)
        sendCommand(switchMode ? QStringLiteral("enable switch") : QStringLiteral("enable direct"));
    else
        sendCommand(QStringLiteral("disable"));
}

void UsbLink::probe()
{
    if (!helperRunning()) {
        emit logLine(QStringLiteral("USB helper not running; on the phone run: devel-su /usr/libexec/harbour-coachman/coachman-usbd --probe"));
        connectControl();
        return;
    }
    emit logLine(QStringLiteral("Checking this phone's USB support…"));
    sendCommand(QStringLiteral("probe"));
}

bool UsbLink::joinWifi(const QString &servicePath, const QString &passphrase)
{
    if (!helperRunning())
        return false;
    if (servicePath.isEmpty())
        sendCommand(QStringLiteral("wifi-on"));
    else // hex, so any passphrase survives the line protocol
        sendCommand(QStringLiteral("wifi-join ") + servicePath + QLatin1Char(' ')
                    + QString::fromLatin1(passphrase.toUtf8().toHex()));
    return true;
}

void UsbLink::fixNetwork(const QString &headUnitIp)
{
    if (helperRunning() && !headUnitIp.isEmpty())
        sendCommand(QStringLiteral("netfix ") + headUnitIp);
}

void UsbLink::releaseNetwork()
{
    if (helperRunning())
        sendCommand(QStringLiteral("netfix-end"));
}

bool UsbLink::sendOfono(const QString &command)
{
    if (!helperRunning())
        return false;
    sendCommand(QStringLiteral("ofono ") + command);
    return true;
}

void UsbLink::fetchContacts()
{
    m_contacts.clear();
    if (helperRunning())
        sendCommand(QStringLiteral("contacts"));
    else
        emit contactsLoaded(m_contacts); // no helper: an empty list, so the UI can settle
}

void UsbLink::fetchAvatar(const QString &number)
{
    if (!number.isEmpty() && helperRunning())
        sendCommand(QStringLiteral("avatar ") + number);
}

void UsbLink::handleLine(const QString &line)
{
    if (line.startsWith(QLatin1String("state "))) {
        const QString rest = line.mid(6);
        const int sp = rest.indexOf(QLatin1Char(' '));
        m_state = sp < 0 ? rest : rest.left(sp);
        m_detail = sp < 0 ? QString() : rest.mid(sp + 1);
        emit stateChanged();
        emit logLine(QStringLiteral("USB: ") + m_detail);
        if (m_state == QLatin1String("connected"))
            openData();
    } else if (line.startsWith(QLatin1String("log "))) {
        emit logLine(QStringLiteral("USB: ") + line.mid(4));
    } else if (line == QLatin1String("wifi ok")) {
        emit wifiResult(QString());
    } else if (line.startsWith(QLatin1String("wifi error "))) {
        emit wifiResult(line.mid(11));
    } else if (line.startsWith(QLatin1String("probe "))) {
        emit logLine(QStringLiteral("  ") + line.mid(6));
    } else if (line == QLatin1String("probe-end")) {
        emit logLine(QStringLiteral("USB check done (you can copy these lines from the log)"));
    } else if (line.startsWith(QLatin1String("contact "))) {
        // "contact <0|1 favourite> <0|1 primary> <number> <name...>"
        const QString rest = line.mid(8);
        const int sp1 = rest.indexOf(QLatin1Char(' '));
        const int sp2 = sp1 < 0 ? -1 : rest.indexOf(QLatin1Char(' '), sp1 + 1);
        const int sp3 = sp2 < 0 ? -1 : rest.indexOf(QLatin1Char(' '), sp2 + 1);
        if (sp1 > 0 && sp2 > sp1 && sp3 > sp2) {
            Contact c;
            c.favorite = rest.left(sp1) == QLatin1String("1");
            c.primary = rest.mid(sp1 + 1, sp2 - sp1 - 1) == QLatin1String("1");
            c.number = rest.mid(sp2 + 1, sp3 - sp2 - 1);
            c.name = rest.mid(sp3 + 1);
            m_contacts.append(c);
        }
    } else if (line == QLatin1String("contacts-end")) {
        emit contactsLoaded(m_contacts);
    } else if (line.startsWith(QLatin1String("avatar "))) {
        // "avatar <number> <path>"  —  path "-" means the contact has no photo
        const QString rest = line.mid(7);
        const int sp = rest.lastIndexOf(QLatin1Char(' '));
        if (sp > 0) {
            const QString number = rest.left(sp);
            const QString path = rest.mid(sp + 1);
            emit avatarReady(number, path == QLatin1String("-") ? QString() : path);
        }
    } else if (line.startsWith(QLatin1String("ofono "))) {
        // "ofono <action> ok" | "ofono <action> error <message>"
        const QString rest = line.mid(6);
        const int sp = rest.indexOf(QLatin1Char(' '));
        const QString action = sp < 0 ? rest : rest.left(sp);
        const QString tail = sp < 0 ? QString() : rest.mid(sp + 1);
        const bool ok = tail == QLatin1String("ok");
        emit ofonoResult(action, ok, ok ? QString() : tail.mid(tail.indexOf(QLatin1Char(' ')) + 1));
    }
}

void UsbLink::openData()
{
    if (m_data->state() != QLocalSocket::UnconnectedState)
        return;
    m_data->connectToServer(QString::fromLatin1(kDataPath));
}

void UsbLink::write(const QByteArray &data)
{
    m_data->write(data);
}

void UsbLink::closeData()
{
    m_data->disconnectFromServer();
}
