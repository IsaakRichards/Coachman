// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "BluetoothLink.h"

#include "coachman/Ids.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QSocketNotifier>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

namespace {
const char *kBluez = "org.bluez";
const char *kProfilePath = "/org/isaakrichards/coachman/profile";

QDBusConnection bus()
{
    return QDBusConnection::systemBus();
}

// BlueZ's objects: path -> interface -> properties (GetManagedObjects, a{oa{sa{sv}}}).
using BluezObjects = QMap<QString, QMap<QString, QVariantMap>>;

BluezObjects managedObjects()
{
    BluezObjects objects;
    QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, "/", "org.freedesktop.DBus.ObjectManager",
                                                      "GetManagedObjects");
    const QDBusMessage reply = bus().call(msg);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return objects;
    const QDBusArgument arg = reply.arguments().first().value<QDBusArgument>();
    arg.beginMap();
    while (!arg.atEnd()) {
        QDBusObjectPath path;
        arg.beginMapEntry();
        arg >> path;
        QMap<QString, QVariantMap> &ifaces = objects[path.path()];
        arg.beginMap();
        while (!arg.atEnd()) {
            QString iface;
            QVariantMap props;
            arg.beginMapEntry();
            arg >> iface >> props;
            arg.endMapEntry();
            ifaces.insert(iface, props);
        }
        arg.endMap();
        arg.endMapEntry();
    }
    arg.endMap();
    return objects;
}

} // namespace

BluezProfileAdaptor::BluezProfileAdaptor(BluetoothLink *link) : QDBusAbstractAdaptor(link), m_link(link) {}

void BluezProfileAdaptor::Release()
{
    m_link->handleRelease();
}

void BluezProfileAdaptor::NewConnection(const QDBusObjectPath &device, const QDBusUnixFileDescriptor &fd,
                                        const QVariantMap &)
{
    m_link->handleNewConnection(device, fd);
}

void BluezProfileAdaptor::RequestDisconnection(const QDBusObjectPath &device)
{
    m_link->handleRequestDisconnection(device);
}

BluetoothLink::BluetoothLink(QObject *parent) : QObject(parent)
{
    new BluezProfileAdaptor(this);
}

BluetoothLink::~BluetoothLink()
{
    close();
    if (m_registered) {
        QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, "/org/bluez", "org.bluez.ProfileManager1",
                                                          "UnregisterProfile");
        msg << QVariant::fromValue(QDBusObjectPath(kProfilePath));
        bus().call(msg, QDBus::NoBlock);
    }
}

bool BluetoothLink::registerProfile(QString *error)
{
    if (m_registered)
        return true;
    if (!bus().registerObject(kProfilePath, this, QDBusConnection::ExportAdaptors)) {
        if (error)
            *error = QStringLiteral("could not export the Bluetooth profile object");
        return false;
    }

    QVariantMap options;
    options.insert(QStringLiteral("Name"), QStringLiteral("Android Auto Wireless (Coachman)"));
    options.insert(QStringLiteral("RequireAuthentication"), true);
    options.insert(QStringLiteral("RequireAuthorization"), false);
    options.insert(QStringLiteral("AutoConnect"), false);

    QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, "/org/bluez", "org.bluez.ProfileManager1",
                                                      "RegisterProfile");
    msg << QVariant::fromValue(QDBusObjectPath(kProfilePath)) << QString::fromLatin1(coachman::kWirelessUuid)
        << options;
    const QDBusMessage reply = bus().call(msg);
    if (reply.type() == QDBusMessage::ErrorMessage) {
        if (error)
            *error = reply.errorName() + QStringLiteral(": ") + reply.errorMessage();
        return false;
    }
    m_registered = true;
    return true;
}

QVariantList BluetoothLink::pairedDevices() const
{
    QVariantList out;
    QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, "/", "org.freedesktop.DBus.ObjectManager",
                                                      "GetManagedObjects");
    const QDBusMessage reply = bus().call(msg);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return out;

    // a{oa{sa{sv}}}
    const QDBusArgument arg = reply.arguments().first().value<QDBusArgument>();
    arg.beginMap();
    while (!arg.atEnd()) {
        QDBusObjectPath path;
        arg.beginMapEntry();
        arg >> path;
        arg.beginMap();
        while (!arg.atEnd()) {
            QString iface;
            QVariantMap props;
            arg.beginMapEntry();
            arg >> iface >> props;
            arg.endMapEntry();
            if (iface == QLatin1String("org.bluez.Device1") && props.value(QStringLiteral("Paired")).toBool()) {
                QVariantMap dev;
                dev.insert(QStringLiteral("path"), path.path());
                dev.insert(QStringLiteral("name"), props.value(QStringLiteral("Alias"),
                                                               props.value(QStringLiteral("Name"))).toString());
                dev.insert(QStringLiteral("address"), props.value(QStringLiteral("Address")).toString());
                dev.insert(QStringLiteral("connected"), props.value(QStringLiteral("Connected")).toBool());
                out.append(dev);
            }
        }
        arg.endMap();
        arg.endMapEntry();
    }
    arg.endMap();
    return out;
}

QString BluetoothLink::adapterAddress() const
{
    const BluezObjects objects = managedObjects();
    for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) // the first adapter, hci0 on a phone
        if (it->contains(QStringLiteral("org.bluez.Adapter1")))
            return it->value(QStringLiteral("org.bluez.Adapter1")).value(QStringLiteral("Address")).toString();
    return QString();
}

QString BluetoothLink::deviceName(const QString &path) const
{
    QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, path, "org.freedesktop.DBus.Properties", "Get");
    msg << QStringLiteral("org.bluez.Device1") << QStringLiteral("Alias");
    const QDBusReply<QVariant> reply = bus().call(msg);
    return reply.isValid() ? reply.value().toString() : path;
}

void BluetoothLink::connectTo(const QString &devicePath)
{
    QDBusMessage msg = QDBusMessage::createMethodCall(kBluez, devicePath, "org.bluez.Device1", "ConnectProfile");
    msg << QString::fromLatin1(coachman::kWirelessUuid);
    auto *watcher = new QDBusPendingCallWatcher(bus().asyncCall(msg, 30000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        QDBusPendingReply<> reply = *w;
        if (reply.isError() && m_fd < 0)
            emit error(QStringLiteral("Bluetooth: ") + reply.error().message());
        w->deleteLater();
    });
}

void BluetoothLink::handleNewConnection(const QDBusObjectPath &device, const QDBusUnixFileDescriptor &fd)
{
    if (m_fd >= 0)
        close();
    m_fd = ::dup(fd.fileDescriptor());
    if (m_fd < 0) {
        emit error(QStringLiteral("Bluetooth: could not take the RFCOMM socket"));
        return;
    }
    ::fcntl(m_fd, F_SETFL, ::fcntl(m_fd, F_GETFL) | O_NONBLOCK);
    m_devicePath = device.path();
    m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &BluetoothLink::onReadable);
    emit connected(deviceName(m_devicePath));
}

void BluetoothLink::handleRequestDisconnection(const QDBusObjectPath &)
{
    close();
}

void BluetoothLink::handleRelease()
{
    m_registered = false;
    close();
}

void BluetoothLink::onReadable()
{
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(m_fd, buf, sizeof buf);
        if (n > 0) {
            emit dataReceived(QByteArray(buf, int(n)));
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            return;
        close(); // EOF or error
        return;
    }
}

void BluetoothLink::write(const QByteArray &data)
{
    if (m_fd < 0)
        return;
    const char *p = data.constData();
    int left = data.size();
    while (left > 0) {
        const ssize_t n = ::write(m_fd, p, size_t(left));
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue; // bootstrap messages are tiny; a short spin is fine
            emit error(QStringLiteral("Bluetooth write failed"));
            close();
            return;
        }
        p += n;
        left -= int(n);
    }
}

void BluetoothLink::close()
{
    if (m_fd < 0)
        return;
    delete m_notifier;
    m_notifier = nullptr;
    ::close(m_fd);
    m_fd = -1;
    emit disconnected();
}
