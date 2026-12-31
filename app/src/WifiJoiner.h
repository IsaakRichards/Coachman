// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Joins the car's Wi-Fi through ConnMan (Sailfish's network manager), which lets only
// privileged programs do so: the root helper coachman-usbd makes the call for us.
// If Sailfish's own agent already owns passphrase prompts, the system shows
// its usual password dialog instead; the app displays the key to type.
#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QObject>
#include <QVariantMap>

#include <functional>
#include <utility>

class QTimer;

class WifiJoiner : public QObject
{
    Q_OBJECT
public:
    explicit WifiJoiner(QObject *parent = nullptr);
    ~WifiJoiner();

    void join(const QString &ssid, const QString &passphrase);
    void cancel();
    QString passphrase() const { return m_passphrase; }
    // The joined service and its DHCP-assigned netmask, so the helper can reconfigure the
    // car's Wi-Fi to a gateway-less route (keeps the internet on mobile data).
    QString servicePath() const { return m_servicePath; }
    QString netmask() const { return m_netmask; }

    // Joins servicePath with the passphrase as a privileged caller, or with an empty path
    // turns Wi-Fi on. Returns false if the helper is not running.
    void setHelper(std::function<bool(const QString &servicePath, const QString &passphrase)> helper)
    {
        m_helper = std::move(helper);
    }

public slots:
    void onHelperResult(const QString &error); // empty = the connection is up

signals:
    void progress(const QString &message);
    void joined(const QString &ipv4);
    // status uses the wireless-bootstrap codes: -3 wrong credentials, -11 network unavailable
    void failed(const QString &reason, int status);

private:
    void scan();
    void findAndConnect();
    void poll();
    void finish();
    std::function<bool(const QString &, const QString &)> m_helper;
    QString m_ssid;
    QString m_passphrase;
    QString m_servicePath;
    QString m_netmask;
    QTimer *m_pollTimer;
    int m_join = 0; // counts join() and cancel(), to tell late answers apart
    QElapsedTimer m_looking;
    int m_pollCount = 0;
    bool m_agentRegistered = false;
    bool m_active = false;
};

class ConnmanAgentAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "net.connman.Agent")
public:
    explicit ConnmanAgentAdaptor(WifiJoiner *joiner);

public slots:
    Q_NOREPLY void Release();
    Q_NOREPLY void Cancel();
    void ReportError(const QDBusObjectPath &service, const QString &error);
    QVariantMap RequestInput(const QDBusObjectPath &service, const QVariantMap &fields);

private:
    WifiJoiner *m_joiner;
};
