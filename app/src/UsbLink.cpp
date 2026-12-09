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
    } else if (line.startsWith(QLatin1String("probe "))) {
        emit logLine(QStringLiteral("  ") + line.mid(6));
    } else if (line == QLatin1String("probe-end")) {
        emit logLine(QStringLiteral("USB check done (you can copy these lines from the log)"));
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
