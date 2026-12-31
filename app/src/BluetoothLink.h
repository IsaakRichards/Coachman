// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// RFCOMM link for the wireless bootstrap, through BlueZ's Profile API.
// Registering a profile for the Android Auto wireless UUID lets us both
// connect to the car (Device1.ConnectProfile) and accept the car connecting
// to us; either way BlueZ hands us the socket in NewConnection.
#pragma once

#include <QByteArray>
#include <QDBusAbstractAdaptor>
#include <QDBusObjectPath>
#include <QDBusUnixFileDescriptor>
#include <QObject>
#include <QVariantList>
#include <QVariantMap>

class QSocketNotifier;

class BluetoothLink : public QObject
{
    Q_OBJECT
public:
    explicit BluetoothLink(QObject *parent = nullptr);
    ~BluetoothLink();

    bool registerProfile(QString *error);
    QVariantList pairedDevices() const; // [{path, name, address}]
    QString adapterAddress() const;     // this phone's own, "AA:BB:CC:DD:EE:FF"; empty without an adapter
    void connectTo(const QString &devicePath);
    void write(const QByteArray &data);
    void close();
    bool isOpen() const { return m_fd >= 0; }

    // Called by the D-Bus adaptor.
    void handleNewConnection(const QDBusObjectPath &device, const QDBusUnixFileDescriptor &fd);
    void handleRequestDisconnection(const QDBusObjectPath &device);
    void handleRelease();

signals:
    void connected(const QString &deviceName);
    void dataReceived(const QByteArray &data);
    void disconnected();
    void error(const QString &message);

private slots:
    void onReadable();

private:
    QString deviceName(const QString &path) const;

    int m_fd = -1;
    QSocketNotifier *m_notifier = nullptr;
    QString m_devicePath;
    bool m_registered = false;
};

class BluezProfileAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.bluez.Profile1")
public:
    explicit BluezProfileAdaptor(BluetoothLink *link);

public slots:
    Q_NOREPLY void Release();
    void NewConnection(const QDBusObjectPath &device, const QDBusUnixFileDescriptor &fd, const QVariantMap &properties);
    void RequestDisconnection(const QDBusObjectPath &device);

private:
    BluetoothLink *m_link;
};
