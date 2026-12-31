// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VoiceStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace {
// The catalog and the models are hosted by the project, so new voices can be added
// without a new app build. Each voice's own download URL comes from the catalog.
const char kCatalogUrl[] = "https://github.com/72ka/Coachman/releases/download/voices/voices.json";

QString megabytes(qint64 bytes)
{
    return bytes > 0 ? QStringLiteral("%1 MB").arg(double(bytes) / (1024 * 1024), 0, 'f', 0) : QString();
}

// GitHub release links answer 302 to a signed URL; Sailfish's Qt does not follow that
// by itself, so ask it to.
QNetworkRequest following(const QUrl &url)
{
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    return req;
}
} // namespace

VoiceStore::VoiceStore(QObject *parent)
    : QObject(parent), m_net(new QNetworkAccessManager(this))
{
}

QString VoiceStore::dir() const
{
    const QString d = QDir::homePath() + QStringLiteral("/.local/share/harbour-coachman/voices");
    QDir().mkpath(d);
    return d;
}

QString VoiceStore::pathFor(const QString &lang) const
{
    return dir() + QLatin1Char('/') + lang + QStringLiteral(".onnx");
}

bool VoiceStore::installed(const QString &lang) const
{
    return QFile::exists(pathFor(lang));
}

QVariantList VoiceStore::voices() const
{
    // Only the voice for the phone's language is worth downloading — that is the one the
    // directions will actually use (Controller: QLocale().name()). Still list any voice
    // already downloaded, so it can be seen and removed if the language was changed.
    const QString current = QLocale().name().left(2);
    QVariantList out;
    for (const Voice &v : m_catalog) {
        if (v.lang != current && !installed(v.lang))
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("lang"), v.lang);
        m.insert(QStringLiteral("name"), v.name);
        m.insert(QStringLiteral("size"), megabytes(v.size));
        m.insert(QStringLiteral("installed"), installed(v.lang));
        const bool here = m_downloading && v.lang == m_downloadingLang;
        m.insert(QStringLiteral("downloading"), here);
        m.insert(QStringLiteral("progress"), here ? m_progress : 0.0);
        m.insert(QStringLiteral("receivedMb"), here ? double(m_received) / (1024 * 1024) : 0.0);
        m.insert(QStringLiteral("totalMb"), here ? double(m_total) / (1024 * 1024) : 0.0);
        out.append(m);
    }
    return out;
}

void VoiceStore::refresh()
{
    m_status = tr("Looking for voices…");
    emit changed();
    QNetworkReply *reply = m_net->get(following(QUrl(QString::fromLatin1(kCatalogUrl))));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            m_status = tr("Could not reach the voice list");
            emit changed();
            return;
        }
        m_catalog.clear();
        for (const QJsonValue &v : QJsonDocument::fromJson(reply->readAll()).object().value(QStringLiteral("voices")).toArray()) {
            const QJsonObject o = v.toObject();
            Voice voice;
            voice.lang = o.value(QStringLiteral("lang")).toString();
            voice.name = o.value(QStringLiteral("name")).toString();
            voice.file = o.value(QStringLiteral("file")).toString();
            voice.url = o.value(QStringLiteral("url")).toString();
            voice.size = qint64(o.value(QStringLiteral("size")).toDouble());
            if (!voice.lang.isEmpty() && !voice.url.isEmpty())
                m_catalog.append(voice);
        }
        m_status = m_catalog.isEmpty() ? tr("No voices available") : QString();
        emit changed();
    });
}

void VoiceStore::download(const QString &lang)
{
    if (m_downloading)
        return; // one at a time
    const Voice *voice = nullptr;
    for (const Voice &v : m_catalog)
        if (v.lang == lang)
            voice = &v;
    if (!voice)
        return;

    m_file = new QFile(pathFor(lang) + QStringLiteral(".part"), this);
    if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_status = tr("Cannot write to storage");
        delete m_file;
        m_file = nullptr;
        emit changed();
        return;
    }
    m_downloadingLang = lang;
    m_progress = 0;
    m_received = 0;
    m_total = voice->size;
    m_status = QString();
    const QString name = voice->name;
    m_downloading = m_net->get(following(QUrl(voice->url)));
    connect(m_downloading, &QNetworkReply::readyRead, this, [this] {
        if (m_file)
            m_file->write(m_downloading->readAll());
    });
    connect(m_downloading, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 total) {
        m_received = got;
        if (total > 0)
            m_total = total;
        m_progress = m_total > 0 ? double(got) / double(m_total) : 0;
        emit changed();
    });
    connect(m_downloading, &QNetworkReply::finished, this, [this, lang, name] {
        QNetworkReply *reply = m_downloading;
        m_downloading = nullptr;
        reply->deleteLater();
        if (m_file) {
            m_file->write(reply->readAll());
            m_file->close();
        }
        const QString part = pathFor(lang) + QStringLiteral(".part");
        if (reply->error() == QNetworkReply::NoError) {
            QFile::remove(pathFor(lang));
            QFile::rename(part, pathFor(lang));
            m_status = tr("%1 ready").arg(name);
            emit logLine(QStringLiteral("Voices: downloaded %1").arg(name));
        } else {
            QFile::remove(part);
            m_status = reply->error() == QNetworkReply::OperationCanceledError ? QString()
                                                                              : tr("Download failed: ") + reply->errorString();
        }
        delete m_file;
        m_file = nullptr;
        emit changed();
    });
    emit changed();
}

void VoiceStore::cancel()
{
    if (m_downloading)
        m_downloading->abort(); // the finished handler cleans up
}

void VoiceStore::remove(const QString &lang)
{
    if (m_downloading && m_downloadingLang == lang)
        return;
    QFile::remove(pathFor(lang));
    emit changed();
}

void VoiceStore::removeAll()
{
    if (m_downloading)
        return;
    for (const QFileInfo &f : QDir(dir()).entryInfoList(QStringList() << QStringLiteral("*.onnx")
                                                                      << QStringLiteral("*.part"),
                                                        QDir::Files))
        QFile::remove(f.absoluteFilePath());
    m_status = tr("Removed the downloaded voices");
    emit changed();
}

QString VoiceStore::location() const
{
    return dir();
}
