// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VideoSource.h"

#include <QTimer>

namespace {
constexpr int kBitrate = 3000000;
// Repeating an unchanged picture costs little, sharpens it, and keeps the car's decoder fed.
constexpr int kRepeatMs = 200;
} // namespace

void EncoderWorker::encode(const QImage &image, qint64 ptsUs)
{
    coachman::rgb32ToI420(image.constBits(), image.bytesPerLine(), picture);
    const uint8_t *planes[3];
    int strides[3];
    for (int i = 0; i < 3; ++i) {
        planes[i] = picture.plane(i);
        strides[i] = picture.stride(i);
    }
    coachman::Bytes out;
    encoder.encode(planes, strides, ptsUs, out);
    emit encoded(run, QByteArray(reinterpret_cast<const char *>(out.data()), int(out.size())), ptsUs);
}

VideoSource::VideoSource(QObject *parent) : QObject(parent), m_timer(new QTimer(this))
{
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &VideoSource::onTimer);
    m_worker.moveToThread(&m_thread);
    connect(&m_worker, &EncoderWorker::encoded, this, &VideoSource::onEncoded, Qt::QueuedConnection);
}

VideoSource::~VideoSource()
{
    stop();
}

bool VideoSource::start(int width, int height, int fps, QString *error)
{
    stop();
    std::string why;
    if (!m_worker.encoder.open(width, height, fps, kBitrate, why)) {
        if (error)
            *error = QString::fromStdString(why);
        return false;
    }
    m_worker.picture.resize(width, height);
    m_worker.run = ++m_run;
    m_image = QImage(width, height, QImage::Format_RGB32);
    m_dirty = true;
    m_busy = false;
    m_running = true;
    m_paused = false;
    m_clock.start();
    m_lastMs = 0;
    m_thread.start();
    m_timer->start(1000 / qBound(1, fps, 30)); // 30 is plenty for a screen of buttons
    return true;
}

void VideoSource::stop()
{
    if (!m_running)
        return;
    m_running = false;
    m_timer->stop();
    m_thread.quit();
    m_thread.wait();
    m_worker.encoder.close();
}

void VideoSource::setPaused(bool on)
{
    if (on == m_paused)
        return;
    m_paused = on;
    if (!on) {
        m_dirty = true;
        requestKeyframe(); // the car last saw another encoder's pictures
    }
}

void VideoSource::onTimer()
{
    const qint64 now = m_clock.elapsed();
    if (m_paused || m_busy || (!m_dirty && now - m_lastMs < kRepeatMs) || (m_ready && !m_ready()))
        return;
    if (m_dirty && m_paint)
        m_paint(&m_image);
    m_dirty = false;
    m_busy = true;
    m_lastMs = now;
    QMetaObject::invokeMethod(&m_worker, "encode", Qt::QueuedConnection, Q_ARG(QImage, m_image),
                              Q_ARG(qint64, now * 1000));
}

void VideoSource::onEncoded(int run, const QByteArray &data, qint64 ptsUs)
{
    if (!m_running || run != m_run)
        return;
    m_busy = false;
    if (!data.isEmpty() && !m_paused)
        emit accessUnit(data, ptsUs);
}
