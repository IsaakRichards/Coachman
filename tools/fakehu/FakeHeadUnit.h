// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A minimal head unit (the car side), used by the tests and by the
// coachman-fakehu tool so Coachman can be exercised without a car.
// It follows the same message flow as aasdk/OpenAuto, but does not decode video.
#pragma once

#include "coachman/Frame.h"
#include "coachman/Messages.h"
#include "coachman/Tls.h"

#include <functional>
#include <string>

namespace coachman {

class FakeHeadUnit
{
public:
    struct Options
    {
        std::string certPem; // the head unit's own certificate (TLS client)
        std::string keyPem;
        bool rejectPhoneCertificate = false;
        uint32_t maxUnacked = 2;
        int resolution = kRes480p;
    };

    struct Stats
    {
        bool versionAgreed = false;
        bool tlsEstablished = false;
        bool discoveryRequested = false;
        int channelsOpened = 0;
        bool videoStarted = false;
        int codecConfigs = 0;
        int frames = 0;
        size_t videoBytes = 0;
        int pingResponses = 0;
        bool bindingRequested = false;
        bool shutdown = false;
        std::string phoneName;
        std::string phoneFingerprint;
        std::string error;
    };

    static constexpr uint8_t kInputChannel = 1;
    static constexpr uint8_t kSensorChannel = 2;
    static constexpr uint8_t kVideoChannel = 3;

    FakeHeadUnit(Options options, std::function<void(const Bytes &)> send,
                 std::function<void(const std::string &)> log = {});

    bool start();
    void onBytes(const uint8_t *data, size_t size);

    void sendPing(int64_t timestamp);
    void sendTouch(uint32_t x, uint32_t y, TouchEvent::Action action);
    void setFocus(bool focused);
    void requestShutdown();

    const Stats &stats() const { return m_stats; }

    // Receives the H.264 Annex B stream (codec config and pictures, timestamps removed).
    void setVideoSink(std::function<void(const uint8_t *, size_t)> sink) { m_videoSink = std::move(sink); }

private:
    void handle(Message &&m);
    void send(const Message &m);
    void fail(const std::string &why);
    void log(const std::string &msg);

    Options m_opt;
    std::function<void(const Bytes &)> m_send;
    std::function<void(const std::string &)> m_log;
    std::function<void(const uint8_t *, size_t)> m_videoSink;
    TlsEngine m_tls;
    FrameReader m_reader;
    CipherFn m_encrypt;
    CipherFn m_decrypt;
    Stats m_stats;
};

} // namespace coachman
