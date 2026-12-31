// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Takes the music out of the phone's PulseAudio, Android apps' included, for the car.
//
// While started there is one more output, "coachman", which writes what it is given into
// a pipe (module-pipe-sink), and every stream but calls and alerts is moved to it: the
// phone's speaker is silent, and Coachman reads the pipe.
//
// Why not record an output's monitor: Sailfish's policy module moves recordings to the
// microphone, and stops PulseAudio altogether if one is marked as not to be moved. It
// also moves music back to the speaker now and then; that is harmless, and undone here.
#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include <pulse/pulseaudio.h>

class QSocketNotifier;
class QTimer;

class CarSound : public QObject
{
    Q_OBJECT
public:
    explicit CarSound(QObject *parent = nullptr);
    ~CarSound();

    void start(int sampleRate, int channels);
    void stop();                // the phone plays its music itself again
    void stopLater(int ms);     // the same, unless started again before
    bool isRunning() const { return m_wanted; }
    int streams() const { return m_caught; } // moved so far

signals:
    void pcm(const QByteArray &samples); // 16-bit little-endian, silence included
    void logLine(const QString &line);

private slots:
    void onPipe(int generation, const QString &path);
    void onLost(int generation);
    void onCaught() { ++m_caught; }

private:
    struct Stream
    {
        QString name;
        QString home; // the output it was taken from
        QElapsedTimer since;
        int moves = 0;
        bool leave = false;
        bool call = false;   // a call's sound: while it plays, Sailfish mutes the music on purpose
        bool fromNull = false; // said once: taken from Sailfish's silent output
    };

    void open();
    void close();
    void readPipe();
    void noteDown(); // a failed try; after a few, ask systemd to start PulseAudio again
    void say(const QString &line); // from any thread

    // On PulseAudio's thread, or with its lock held.
    void onContextState();
    void reuseOrLoad(const pa_sink_info *info);
    void load();
    void follow();
    void list();
    void consider(const pa_sink_input_info &info);
    QString homeFor(const QString &wanted) const;
    bool callActive() const;
    void done(pa_operation *op);

    bool m_wanted = false;
    int m_downCount = 0;  // failed tries in a row
    int m_restarts = 0;   // times we asked systemd to start PulseAudio
    QElapsedTimer m_lastRestart;
    int m_rate = 48000;
    int m_channels = 2;
    int m_caught = 0;
    QTimer *m_later;
    QTimer *m_again;
    int m_fd = -1;
    QSocketNotifier *m_notifier = nullptr;

    pa_threaded_mainloop *m_loop = nullptr;
    pa_context *m_context = nullptr;
    int m_generation = 0; // tells this connection's messages from an earlier one's
    uint32_t m_module = PA_INVALID_INDEX;
    uint32_t m_sink = PA_INVALID_INDEX;
    bool m_unloaded = false;
    QHash<uint32_t, QString> m_sinks;
    QHash<uint32_t, Stream> m_streams;
};
