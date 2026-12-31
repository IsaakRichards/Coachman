// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "AppScreen.h"

#include <QBuffer>
#include <QLocalSocket>
#include <QtEndian>

namespace {
constexpr quint32 kLargestRecord = 4 * 1024 * 1024;
enum Record { Config = 1, Picture = 2, KeyPicture = 3, Text = 4, Typing = 5 };
} // namespace

AppScreen::AppScreen(const QString &path, QObject *parent)
    : QObject(parent), m_path(path), m_socket(new QLocalSocket(this))
{
    connect(m_socket, &QLocalSocket::connected, this, [this] {
        m_socket->write(m_start);
        if (!m_overlay.isNull()) {
            const QImage overlay = m_overlay;
            m_overlay = QImage();
            setOverlay(overlay);
        }
        send(m_shown ? "show\n" : "hide\n");
    });
    connect(m_socket, &QLocalSocket::readyRead, this, &AppScreen::onData);
    connect(m_socket, &QLocalSocket::disconnected, this, [this] {
        onData(); // it may have said why
        lost(QStringLiteral("it ended"));
    });
    connect(m_socket, static_cast<void (QLocalSocket::*)(QLocalSocket::LocalSocketError)>(&QLocalSocket::error), this,
            [this](QLocalSocket::LocalSocketError) { lost(m_socket->errorString()); });
}

void AppScreen::start(const QString &component, const QSize &video, const QRect &page, int fps)
{
    stop();
    m_start = QStringLiteral("start %1 %2 %3 %4 %5 %6 %7 %8 %9\n")
                  .arg(video.width()).arg(video.height()).arg(page.x()).arg(page.y()).arg(page.width())
                  .arg(page.height()).arg(pageDpi(page.size())).arg(fps).arg(component).toLatin1();
    m_page = page;
    m_running = true;
    emit logLine(QStringLiteral("Android app: opening %1 at %2x%3").arg(component).arg(page.width()).arg(page.height()));
    m_socket->connectToServer(m_path);
}

void AppScreen::stop()
{
    m_running = false;
    m_shown = false;
    m_socket->abort();
    m_buffer.clear();
    m_config.clear();
    m_overlay = QImage();
}

void AppScreen::lost(const QString &why)
{
    if (!m_running)
        return;
    stop();
    emit logLine(QStringLiteral("Android app: closed, ") + why);
    emit stopped();
}

void AppScreen::send(const QByteArray &data)
{
    if (m_running && m_socket->state() == QLocalSocket::ConnectedState)
        m_socket->write(data);
}

void AppScreen::setDensity(qreal d)
{
    d = d > 0.1 ? d : 1.0;
    if (qFuzzyCompare(d, m_density))
        return;
    m_density = d;
    // The page rect is unchanged, only its DPI, so re-send it explicitly (setPage would
    // see the same rect and skip). The running app then re-lays-out at the new size.
    if (m_running && !m_page.isNull())
        send(QStringLiteral("page %1 %2 %3 %4 %5\n")
                 .arg(m_page.x()).arg(m_page.y()).arg(m_page.width()).arg(m_page.height())
                 .arg(pageDpi(m_page.size())).toLatin1());
}

void AppScreen::setPage(const QRect &page)
{
    if (page == m_page)
        return;
    m_page = page;
    send(QStringLiteral("page %1 %2 %3 %4 %5\n").arg(page.x()).arg(page.y()).arg(page.width()).arg(page.height())
             .arg(pageDpi(page.size())).toLatin1());
}

void AppScreen::setShown(bool on)
{
    if (on == m_shown)
        return;
    m_shown = on;
    send(on ? "show\n" : "hide\n"); // showing starts with a key picture
}

void AppScreen::setOverlay(const QImage &overlay)
{
    if (overlay == m_overlay)
        return;
    m_overlay = overlay;
    if (m_socket->state() != QLocalSocket::ConnectedState)
        return;
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    overlay.save(&buffer, "PNG", 80); // quick rather than small
    send("overlay " + QByteArray::number(png.size()) + "\n" + png);
}

void AppScreen::touch(const char *phase, const QPointF &p)
{
    send(QByteArray(phase) + ' ' + QByteArray::number(qRound(p.x())) + ' ' + QByteArray::number(qRound(p.y())) + '\n');
}

void AppScreen::onData()
{
    if (!m_running)
        return;
    m_buffer += m_socket->readAll();
    int at = 0;
    while (m_buffer.size() - at >= 5) {
        const auto *p = reinterpret_cast<const uchar *>(m_buffer.constData()) + at;
        const quint32 size = qFromBigEndian<quint32>(p + 1);
        if (size > kLargestRecord) {
            lost(QStringLiteral("it sent nonsense"));
            return;
        }
        if (quint32(m_buffer.size() - at - 5) < size)
            break;
        const int type = p[0];
        const QByteArray data = m_buffer.mid(at + 5, int(size));
        at += 5 + int(size);
        if (type == Text)
            emit logLine(QStringLiteral("Android app: ") + QString::fromUtf8(data).trimmed());
        else if (type == Typing)
            emit typing(data == "1");
        else if (type == Config)
            m_config = data;
        else if ((type == Picture || type == KeyPicture) && m_shown)
            emit accessUnit(type == KeyPicture ? m_config + data : data, type == KeyPicture);
        if (!m_running)
            return; // stopped by who listens
    }
    m_buffer.remove(0, at);
}
