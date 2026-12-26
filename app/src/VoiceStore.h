// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Downloads the neural voices in the app instead of shipping them with it. A small
// catalog (voices.json) lists the voices per language; each is a processed Piper .onnx
// model. A downloaded model lands at ~/.local/share/harbour-coachman/voices/<lang>.onnx,
// which is exactly where the voice engine (Voice.cpp) looks for it.
#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;
class QFile;

class VoiceStore : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList voices READ voices NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
public:
    explicit VoiceStore(QObject *parent = nullptr);

    // One entry per catalogued voice: lang, name, sizeText, installed, downloading, progress (0..1).
    QVariantList voices() const;
    QString status() const { return m_status; }
    bool busy() const { return m_downloading != nullptr; }

    Q_INVOKABLE void refresh();                  // fetch the catalog
    Q_INVOKABLE void download(const QString &lang);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void remove(const QString &lang);
    Q_INVOKABLE void removeAll();                // delete every downloaded voice
    Q_INVOKABLE QString location() const;        // where the voices are kept, for the UI to show

signals:
    void changed();
    void logLine(const QString &line);

private:
    struct Voice
    {
        QString lang, name, file, url;
        qint64 size = 0;
    };
    QString dir() const;              // the voices directory, created if need be
    QString pathFor(const QString &lang) const;
    bool installed(const QString &lang) const;

    QNetworkAccessManager *m_net;
    QVector<Voice> m_catalog;
    QString m_status;
    QString m_downloadingLang;
    double m_progress = 0;
    qint64 m_received = 0, m_total = 0; // bytes, for showing progress even without a total
    QNetworkReply *m_downloading = nullptr;
    QFile *m_file = nullptr;
};
