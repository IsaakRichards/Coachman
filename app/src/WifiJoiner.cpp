// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "WifiJoiner.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QTimer>

namespace {
const char *kConnman = "net.connman";
const char *kAgentPath = "/org/isaakrichards/coachman/connman_agent";
const char *kWifiTech = "/net/connman/technology/wifi";
constexpr int kStatusWrongCredentials = -3;
constexpr int kStatusNetworkUnavailable = -11;
constexpr int kLookMs = 60000; // cars start their Wi-Fi only when the phone calls

QDBusConnection bus()
{
    return QDBusConnection::systemBus();
}

// a{sv} arrives either already converted or as a QDBusArgument, depending on context.
QVariantMap toVariantMap(const QVariant &v)
{
    if (v.userType() == qMetaTypeId<QDBusArgument>()) {
        QVariantMap map;
        v.value<QDBusArgument>() >> map;
        return map;
    }
    return v.toMap();
}

QVariantMap serviceProperties(const QString &path)
{
    QDBusMessage msg = QDBusMessage::createMethodCall(kConnman, path, "net.connman.Service", "GetProperties");
    const QDBusMessage reply = bus().call(msg);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return QVariantMap();
    return toVariantMap(reply.arguments().first());
}
} // namespace

ConnmanAgentAdaptor::ConnmanAgentAdaptor(WifiJoiner *joiner) : QDBusAbstractAdaptor(joiner), m_joiner(joiner) {}

void ConnmanAgentAdaptor::Release() {}
void ConnmanAgentAdaptor::Cancel() {}

void ConnmanAgentAdaptor::ReportError(const QDBusObjectPath &, const QString &error)
{
    emit m_joiner->progress(QStringLiteral("Wi-Fi: ") + error);
}

QVariantMap ConnmanAgentAdaptor::RequestInput(const QDBusObjectPath &, const QVariantMap &fields)
{
    QVariantMap answer;
    if (fields.contains(QStringLiteral("Passphrase")))
        answer.insert(QStringLiteral("Passphrase"), m_joiner->passphrase());
    return answer;
}

WifiJoiner::WifiJoiner(QObject *parent) : QObject(parent), m_pollTimer(new QTimer(this))
{
    new ConnmanAgentAdaptor(this);
    m_pollTimer->setInterval(1000);
    connect(m_pollTimer, &QTimer::timeout, this, &WifiJoiner::poll);
}

WifiJoiner::~WifiJoiner()
{
    cancel();
}

void WifiJoiner::join(const QString &ssid, const QString &passphrase)
{
    cancel();
    m_ssid = ssid;
    m_passphrase = passphrase;
    m_looking.start();
    m_pollCount = 0;
    m_active = true;

    // Try to answer passphrase prompts ourselves. Sailfish usually has its own agent
    // registered; then the system dialog asks instead and the app shows the key.
    if (bus().registerObject(kAgentPath, this, QDBusConnection::ExportAdaptors)) {
        QDBusMessage msg = QDBusMessage::createMethodCall(kConnman, "/", "net.connman.Manager", "RegisterAgent");
        msg << QVariant::fromValue(QDBusObjectPath(kAgentPath));
        const QDBusMessage reply = bus().call(msg);
        m_agentRegistered = reply.type() == QDBusMessage::ReplyMessage;
        if (!m_agentRegistered)
            emit progress(QStringLiteral("Sailfish will ask for the Wi-Fi password; enter the key shown in Coachman"));
    }

    if (m_helper)
        m_helper(QString(), QString()); // turn Wi-Fi on; we may lack the right to
    QDBusMessage power = QDBusMessage::createMethodCall(kConnman, kWifiTech, "net.connman.Technology", "SetProperty");
    power << QStringLiteral("Powered") << QVariant::fromValue(QDBusVariant(true));
    bus().call(power);

    emit progress(QStringLiteral("Looking for the car's Wi-Fi \"%1\"").arg(ssid));
    scan();
}

void WifiJoiner::scan()
{
    QDBusMessage msg = QDBusMessage::createMethodCall(kConnman, kWifiTech, "net.connman.Technology", "Scan");
    auto *watcher = new QDBusPendingCallWatcher(bus().asyncCall(msg, 20000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, join = m_join](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (m_active && join == m_join)
            findAndConnect();
    });
}

void WifiJoiner::findAndConnect()
{
    QDBusMessage msg = QDBusMessage::createMethodCall(kConnman, "/", "net.connman.Manager", "GetServices");
    const QDBusMessage reply = bus().call(msg);
    m_servicePath.clear();
    if (reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty()) {
        // a(oa{sv})
        const QDBusArgument arg = reply.arguments().first().value<QDBusArgument>();
        arg.beginArray();
        while (!arg.atEnd()) {
            QDBusObjectPath path;
            QVariantMap props;
            arg.beginStructure();
            arg >> path >> props;
            arg.endStructure();
            if (props.value(QStringLiteral("Type")).toString() == QLatin1String("wifi")
                && props.value(QStringLiteral("Name")).toString() == m_ssid) {
                m_servicePath = path.path();
                const QString state = props.value(QStringLiteral("State")).toString();
                if (state == QLatin1String("ready") || state == QLatin1String("online")) {
                    finish();
                    return;
                }
            }
        }
        arg.endArray();
    }

    if (m_servicePath.isEmpty()) {
        if (m_looking.elapsed() < kLookMs) {
            QTimer::singleShot(1000, this, [this, join = m_join] {
                if (m_active && join == m_join)
                    scan();
            });
        } else {
            m_active = false;
            emit failed(QStringLiteral("The car's Wi-Fi \"%1\" was not found").arg(m_ssid), kStatusNetworkUnavailable);
        }
        return;
    }

    emit progress(QStringLiteral("Joining \"%1\"").arg(m_ssid));
    m_pollTimer->start();
    if (m_helper && m_helper(m_servicePath, m_passphrase))
        return; // onHelperResult() and poll() take it from here
    QDBusMessage connectMsg = QDBusMessage::createMethodCall(kConnman, m_servicePath, "net.connman.Service", "Connect");
    auto *watcher = new QDBusPendingCallWatcher(bus().asyncCall(connectMsg, 60000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        QDBusPendingReply<> r = *w;
        if (r.isError() && r.error().name() != QLatin1String("net.connman.Error.AlreadyConnected")
            && r.error().name() != QLatin1String("net.connman.Error.InProgress"))
            emit progress(QStringLiteral("Wi-Fi: ") + r.error().message());
    });
}

void WifiJoiner::onHelperResult(const QString &error)
{
    if (!m_active || error.isEmpty())
        return; // poll() sees the connection come up
    m_active = false;
    m_pollTimer->stop();
    emit failed(QStringLiteral("Could not join \"%1\": %2").arg(m_ssid, error), kStatusNetworkUnavailable);
}

void WifiJoiner::poll()
{
    if (!m_active)
        return;
    const QVariantMap props = serviceProperties(m_servicePath);
    const QString state = props.value(QStringLiteral("State")).toString();
    if (state == QLatin1String("ready") || state == QLatin1String("online")) {
        finish();
        return;
    }
    if (state == QLatin1String("failure")) {
        m_active = false;
        m_pollTimer->stop();
        emit failed(QStringLiteral("Could not join \"%1\" (wrong key?)").arg(m_ssid), kStatusWrongCredentials);
        return;
    }
    if (++m_pollCount > 90) {
        m_active = false;
        m_pollTimer->stop();
        emit failed(QStringLiteral("Timed out joining \"%1\"").arg(m_ssid), kStatusNetworkUnavailable);
    }
}

void WifiJoiner::finish()
{
    m_pollTimer->stop();
    m_active = false;
    const QVariantMap props = serviceProperties(m_servicePath);
    const QVariantMap ipv4 = toVariantMap(props.value(QStringLiteral("IPv4")));
    m_netmask = ipv4.value(QStringLiteral("Netmask")).toString();
    emit joined(ipv4.value(QStringLiteral("Address")).toString());
}

void WifiJoiner::cancel()
{
    ++m_join;
    m_active = false;
    m_pollTimer->stop();
    if (m_agentRegistered) {
        QDBusMessage msg = QDBusMessage::createMethodCall(kConnman, "/", "net.connman.Manager", "UnregisterAgent");
        msg << QVariant::fromValue(QDBusObjectPath(kAgentPath));
        bus().call(msg, QDBus::NoBlock);
        m_agentRegistered = false;
    }
    bus().unregisterObject(kAgentPath);
}
