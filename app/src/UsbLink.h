// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Talks to coachman-usbd, the root helper that turns the USB port into an
// Android accessory for the car (see tools/usbd/main.cpp).
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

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
    void probe();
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
};
