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
//                            <-        AV SETUP_REQUEST
//   AV SETUP_RESPONSE        ->
//                            <-        START_INDICATION, VIDEO_FOCUS_REQUEST
//   VIDEO_FOCUS_INDICATION   ->
//                            <-        codec config, frames...
//   MEDIA_ACK                ->
//
// The car's channels for music and speech are opened beside this, and whatever becomes of them, the
// picture goes on. Sound is sent only while there is some: AUDIO_FOCUS_REQUEST,
// START, samples, STOP (see AudioStreamer).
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

    enum class Sound { Music, Speech };

    struct Config
    {
        std::string certPem;
        std::string keyPem;
        std::string deviceName = "Coachman";
        std::string deviceBrand = "Sailfish OS";
        std::string instanceId; // a stable random id for this phone, sent to head units >= 1.6
        std::string bluetoothAddress; // this phone's, "AA:BB:CC:DD:EE:FF"; empty if unknown
    };

    struct Callbacks
    {
        std::function<void(const Bytes &)> send;            // required: write to the transport
        std::function<void(const std::string &)> log;
        std::function<void(State)> stateChanged;
        std::function<void(const VideoConfig &)> videoConfigured; // start preparing the encoder
        std::function<void(bool focused)> videoFocus;        // stream while focused
        std::function<void(const TouchEvent &)> touch;
        std::function<void(const KeyEvent &)> key;
        std::function<void(const std::string &)> failed;
        std::function<void(Sound, const AudioConfig &)> audioReady; // the car takes sound like this
        std::function<void(int state, bool unsolicited)> audioFocus; // AudioFocus::State…
        std::function<void(Sound)> audioUnderflow;
        std::function<void(bool open)> microphone; // the answer to openMicrophone
        std::function<void(const uint8_t *samples, size_t size)> microphoneData; // while it is open
    };

    PhoneSession(Config config, Callbacks callbacks);

    bool start();
    void onBytes(const uint8_t *data, size_t size);
    // Call about once a second: pings the head unit, as the official phone does.
    void tick(int64_t nowUs);

    // H.264 Annex B. Codec config is the SPS+PPS; frames are whole access units.
    bool sendCodecConfig(const Bytes &spsPps);
    bool sendVideoFrame(uint64_t timestampUs, const Bytes &accessUnit);
    bool canSendVideo() const;

    // Sound, once audioReady was called: 16-bit little-endian samples.
    void requestAudioFocus(int type); // AudioFocus::Gain, …
    void startAudio(Sound sound);
    void stopAudio(Sound sound);
    bool audioHasRoom(Sound sound, int64_t nowUs); // the car has kept up; nowUs is any steady clock
    bool sendAudio(Sound sound, uint64_t timestampUs, const uint8_t *samples, size_t size);

    // The car's microphone. Its channel is opened the first time it is asked for.
    bool hasMicrophone() const; // offered, and not refused so far
    const AudioConfig &microphoneConfig() const { return m_mic.config; } // once open
    void openMicrophone();
    void closeMicrophone();

    void requestShutdown();

    State state() const { return m_state; }
    static const char *stateName(State s);
    const ServiceDiscovery &discovery() const { return m_discovery; }
    const VideoConfig &videoConfig() const { return m_videoConfig; }
    std::string headUnitFingerprint() const { return m_tls.peerFingerprint(); }
    std::string recentTraffic() const; // what was said last, in one line, for when the car drops the link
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
    void onVideoReady();
    void startVideo();
    void stopVideo();
    void setVideoFocus(int mode);
    void onServiceOpened(uint32_t channel);
    void askNextSensor();
    void handleSensors(const Message &m);
    void handleBluetooth(const Message &m);
    void logUnhandled(const char *where, const Message &m);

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
    bool m_videoReady = false;   // the head unit's video config is in
    bool m_videoStarted = false; // START sent, no STOP since
    int m_waitTicks = -1;        // ticks since the head unit said "wait", -1 if it did not
    int m_ackReportTicks = -1;   // ticks since the picture started, for one report of the car's acks
    uint32_t m_framesAcked = 0;  // video frames the car has acknowledged
    std::vector<uint32_t> m_seen; // channel << 16 | message id: what the car has sent, each logged once
    // The services the official phone opens besides ours: the car may wait for them.
    int m_sensorChannel = -1;
    std::vector<int> m_sensorQueue; // still to ask for, one at a time
    int m_sensorPending = 0;        // asked for, no answer yet
    int m_sensorWaitTicks = -1;
    int m_bluetoothChannel = -1;
    std::vector<uint32_t> m_otherChannels; // opened and listened to, nothing more
    // What was said last, for when the car drops the link: messages each way (not media,
    // acks or pings), and when the car last acknowledged video and sound and answered a ping.
    std::vector<std::string> m_traffic;
    int64_t m_clockUs = 0;      // the latest tick's time
    int64_t m_videoAckUs = -1, m_soundAckUs = -1, m_pingAnswerUs = -1; // -1: never
    void note(const std::string &line);
    int m_openWaitTicks = 0;               // ticks since the last channel open request
    uint16_t m_huMajor = 1, m_huMinor = 0;
    std::vector<std::string> m_recentlySent; // for "unexpected message", which names none
    uint32_t m_maxUnacked = 1;
    uint32_t m_unacked = 0;
    bool m_focused = false;

    struct Audio
    {
        Sound sound = Sound::Music;
        int channel = -1;
        AudioConfig config;
        uint32_t configIndex = 0;
        bool setUp = false; // the channel is open and SETUP is sent
        bool ready = false;
        bool started = false;
        int waitTicks = -1;
        int32_t session = 0;
        uint32_t maxUnacked = 1;
        uint32_t unacked = 0;
        bool acked = false;   // since the last look
        bool unpaced = false; // the car does not acknowledge sound
        int64_t ackUs = -1;
    };
    Audio &audio(Sound s) { return m_audio[int(s)]; }
    Audio *audioOn(int channel);
    struct Microphone
    {
        enum class Stage { Closed, Opening, SettingUp, Ready };
        int channel = -1;
        Stage stage = Stage::Closed; // of the channel
        bool refused = false;
        bool wanted = false;
        bool open = false;
        int waitTicks = 0;
        int32_t session = 0;
        AudioConfig config{16000, 16, 1};
    };
    Microphone m_mic;
    void handleMicrophone(const Message &m);
    void askMicrophone();
    void onMicrophoneRefused(const std::string &why);
    void openAudio(Audio &a);
    void handleAudio(Audio &a, const Message &m);
    void onAudioReady(Audio &a);

    Audio m_audio[2];
};

} // namespace coachman
