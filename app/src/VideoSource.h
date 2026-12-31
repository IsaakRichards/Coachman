// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Produces the H.264 stream for the car's screen: has the picture painted when
// it changed, and encodes it on a thread of its own. One picture is in the works
// at a time, and none while the car is behind, so what it shows stays current.
#pragma once

#include "H264Encoder.h"
#include "I420.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QThread>

#include <functional>

class QTimer;

class EncoderWorker : public QObject
{
    Q_OBJECT
public:
    coachman::H264Encoder encoder;
    coachman::I420Picture picture;
    int run = 0; // tells this stream's pictures from an earlier one's

public slots:
    void encode(const QImage &image, qint64 ptsUs);

signals:
    void encoded(int run, const QByteArray &data, qint64 ptsUs);
};

class VideoSource : public QObject
{
    Q_OBJECT
public:
    explicit VideoSource(QObject *parent = nullptr);
    ~VideoSource();

    // paint: draws into a Format_RGB32 image. ready: whether the car can take a picture now.
    void setPainter(std::function<void(QImage *)> paint) { m_paint = std::move(paint); }
    void setReady(std::function<bool()> ready) { m_ready = std::move(ready); }

    bool start(int width, int height, int fps, QString *error);
    void stop();
    bool isRunning() const { return m_running; }
    // While something else makes the pictures. The clock runs on, for both.
    void setPaused(bool on);
    qint64 nowUs() const { return m_clock.nsecsElapsed() / 1000; }
    void requestKeyframe() { m_worker.encoder.requestKeyframe(); }

public slots:
    void update() { m_dirty = true; } // the picture changed

signals:
    void accessUnit(const QByteArray &data, qint64 ptsUs);

private slots:
    void onEncoded(int run, const QByteArray &data, qint64 ptsUs);

private:
    void onTimer();

    std::function<void(QImage *)> m_paint;
    std::function<bool()> m_ready;
    QThread m_thread;
    EncoderWorker m_worker;
    QTimer *m_timer;
    QElapsedTimer m_clock;
    QImage m_image;
    qint64 m_lastMs = 0;
    int m_run = 0;
    bool m_running = false;
    bool m_paused = false;
    bool m_dirty = false;
    bool m_busy = false;
};
