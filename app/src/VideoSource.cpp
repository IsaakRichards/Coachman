// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VideoSource.h"

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <QStringList>

namespace {

struct EncoderChoice
{
    const char *factory;  // element that must exist
    const char *fragment; // pipeline fragment between videoconvert and h264parse
};

// droidvenc is gst-droid's hardware encoder on Sailfish phones.
const EncoderChoice kEncoders[] = {
    {"droidvenc", "droidvenc"},
    {"x264enc", "x264enc tune=zerolatency speed-preset=ultrafast bitrate=3000 key-int-max={fps} "
                "! video/x-h264,profile=constrained-baseline"},
    {"openh264enc", "openh264enc complexity=low gop-size={fps}"},
};

GstFlowReturn onNewSample(GstAppSink *sink, gpointer user)
{
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    GstMapInfo map;
    if (buffer && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        const qint64 pts = GST_BUFFER_PTS_IS_VALID(buffer) ? qint64(GST_BUFFER_PTS(buffer) / 1000) : 0;
        static_cast<VideoSource *>(user)->deliver(
            QByteArray(reinterpret_cast<const char *>(map.data), int(map.size)), pts);
        gst_buffer_unmap(buffer, &map);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

} // namespace

VideoSource::VideoSource(QObject *parent) : QObject(parent) {}

VideoSource::~VideoSource()
{
    stop();
}

void VideoSource::deliver(const QByteArray &data, qint64 ptsUs)
{
    emit accessUnit(data, ptsUs);
}

bool VideoSource::start(int width, int height, int fps, QString *error)
{
    stop();
    QStringList tried;
    for (const EncoderChoice &enc : kEncoders) {
        GstElementFactory *factory = gst_element_factory_find(enc.factory);
        if (!factory)
            continue;
        gst_object_unref(factory);

        const QString desc = QStringLiteral(
            "videotestsrc is-live=true pattern=ball "
            "! video/x-raw,width={w},height={h},framerate={fps}/1 "
            "! videoconvert ! ") + QString::fromLatin1(enc.fragment) + QStringLiteral(
            " ! h264parse config-interval=-1 "
            "! video/x-h264,stream-format=byte-stream,alignment=au "
            "! appsink name=sink sync=false max-buffers=2 drop=true");
        QString pipelineText = desc;
        pipelineText.replace(QStringLiteral("{w}"), QString::number(width))
            .replace(QStringLiteral("{h}"), QString::number(height))
            .replace(QStringLiteral("{fps}"), QString::number(fps));

        GError *err = nullptr;
        GstElement *pipeline = gst_parse_launch(pipelineText.toUtf8().constData(), &err);
        if (!pipeline || err) {
            tried << QStringLiteral("%1 (%2)").arg(enc.factory, err ? QString::fromUtf8(err->message) : QString());
            if (err)
                g_error_free(err);
            if (pipeline)
                gst_object_unref(pipeline);
            continue;
        }

        GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
        GstAppSinkCallbacks callbacks = {};
        callbacks.new_sample = onNewSample;
        gst_app_sink_set_callbacks(GST_APP_SINK(sink), &callbacks, this, nullptr);

        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            tried << QStringLiteral("%1 (would not start)").arg(enc.factory);
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(sink);
            gst_object_unref(pipeline);
            continue;
        }
        m_pipeline = pipeline;
        m_sink = sink;
        m_encoder = QString::fromLatin1(enc.factory);
        return true;
    }
    if (error)
        *error = tried.isEmpty() ? QStringLiteral("no H.264 encoder found (install gstreamer1.0-droid or x264)")
                                 : QStringLiteral("no encoder worked: ") + tried.join(QStringLiteral(", "));
    return false;
}

void VideoSource::stop()
{
    if (!m_pipeline)
        return;
    gst_element_set_state(m_pipeline, GST_STATE_NULL);
    gst_object_unref(m_sink);
    gst_object_unref(m_pipeline);
    m_sink = nullptr;
    m_pipeline = nullptr;
    m_encoder.clear();
}

void VideoSource::requestKeyframe()
{
    if (!m_sink)
        return;
    GstEvent *ev = gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0);
    gst_element_send_event(m_sink, ev);
}
