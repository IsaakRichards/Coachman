// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Joins the car's Wi-Fi through ConnMan (Sailfish's network manager).
// If Sailfish's own agent already owns passphrase prompts, the system shows
// its usual password dialog instead; the app displays the key to type.
#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusObjectPath>
#include <QObject>
#include <QVariantMap>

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
    QString m_ssid;
    QString m_passphrase;
    QString m_servicePath;
    QTimer *m_pollTimer;
    int m_scanAttempts = 0;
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
