// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The phone side of an Android Auto session, independent of the transport.
// Feed it the bytes read from the head unit; it hands back bytes to write.
//
//   head unit                          phone (Coachman)
//   VERSION_REQUEST          ->
//                            <-        VERSION_RESPONSE
//   SSL_HANDSHAKE (TLS client) <->     SSL_HANDSHAKE (TLS server)
//   AUTH_COMPLETE            ->
//                            <-        SERVICE_DISCOVERY_REQUEST
//   SERVICE_DISCOVERY_RESPONSE ->
//                            <-        CHANNEL_OPEN_REQUEST (video, input)
//   CHANNEL_OPEN_RESPONSE    ->
//                            <-        AV SETUP_REQUEST, VIDEO_FOCUS_REQUEST
//   AV SETUP_RESPONSE, VIDEO_FOCUS_INDICATION ->
//                            <-        START_INDICATION, codec config, frames...
//   MEDIA_ACK                ->
#pragma once

#include "coachman/Frame.h"
#include "coachman/Messages.h"
#include "coachman/Tls.h"

#include <functional>
#include <string>
#include <vector>

namespace coachman {

class PhoneSession
{
public:
    enum class State {
        Idle,
        WaitingForVersion,
        Handshaking,
        WaitingForAuth,
        Discovering,
        OpeningChannels,
        SettingUpVideo,
        WaitingForFocus,
        Streaming,
        Closed,
        Failed,
    };

    struct Config
    {
        std::string certPem;
        std::string keyPem;
        std::string deviceName = "Coachman";
        std::string deviceBrand = "Sailfish OS";
    };

    struct Callbacks
    {
        std::function<void(const Bytes &)> send;            // required: write to the transport
        std::function<void(const std::string &)> log;
        std::function<void(State)> stateChanged;
        std::function<void(const VideoConfig &)> videoConfigured; // start preparing the encoder
        std::function<void(bool focused)> videoFocus;        // stream while focused
        std::function<void(const TouchEvent &)> touch;
        std::function<void(const std::string &)> failed;
    };

    PhoneSession(Config config, Callbacks callbacks);

    bool start();
    void onBytes(const uint8_t *data, size_t size);

    // H.264 Annex B. Codec config is the SPS+PPS; frames are whole access units.
    bool sendCodecConfig(const Bytes &spsPps);
    bool sendVideoFrame(uint64_t timestampUs, const Bytes &accessUnit);
    bool canSendVideo() const;
    void requestShutdown();

    State state() const { return m_state; }
    static const char *stateName(State s);
    const ServiceDiscovery &discovery() const { return m_discovery; }
    const VideoConfig &videoConfig() const { return m_videoConfig; }
    std::string headUnitFingerprint() const { return m_tls.peerFingerprint(); }
    std::string headUnitSubject() const { return m_tls.peerSubject(); }
    uint32_t unackedFrames() const { return m_unacked; }

private:
    void handle(Message &&m);
    void handleControl(const Message &m);
    void handleChannelControl(const Message &m);
    void handleVideo(const Message &m);
    void handleInput(const Message &m);

    void send(const Message &m);
    void sendControl(uint16_t id, const Bytes &body, bool encrypted);
    void fail(const std::string &why);
    void log(const std::string &msg);
    void setState(State s);

    void openNextChannel();
    void onChannelsOpen();
    void startVideo();

    Config m_config;
    Callbacks m_cb;
    State m_state = State::Idle;
    TlsEngine m_tls;
    FrameReader m_reader;
    CipherFn m_encrypt;
    CipherFn m_decrypt;

    ServiceDiscovery m_discovery;
    std::vector<uint32_t> m_channelsToOpen;
    size_t m_openIndex = 0;
    int m_videoChannel = -1;
    int m_inputChannel = -1;
    VideoConfig m_videoConfig;
    uint32_t m_configIndex = 0;
    int32_t m_videoSession = 0;
    uint32_t m_maxUnacked = 1;
    uint32_t m_unacked = 0;
    bool m_focused = false;
};

} // namespace coachman
