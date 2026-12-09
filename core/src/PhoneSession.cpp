// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/PhoneSession.h"

#include "coachman/Ids.h"
#include "coachman/Protobuf.h"

namespace coachman {

namespace {
constexpr int kStatusOk = 0;
constexpr int kAvSetupOk = 2;
constexpr int kFocusFocused = 1;
constexpr int kShutdownQuit = 1;
} // namespace

PhoneSession::PhoneSession(Config config, Callbacks callbacks)
    : m_config(std::move(config)), m_cb(std::move(callbacks))
{
    m_encrypt = [this](const Bytes &in, Bytes &out) { return m_tls.encrypt(in, out); };
    m_decrypt = [this](const Bytes &in, Bytes &out) { return m_tls.decrypt(in, out); };
}

const char *PhoneSession::stateName(State s)
{
    switch (s) {
    case State::Idle: return "Idle";
    case State::WaitingForVersion: return "Waiting for head unit";
    case State::Handshaking: return "Securing connection";
    case State::WaitingForAuth: return "Waiting for approval";
    case State::Discovering: return "Discovering services";
    case State::OpeningChannels: return "Opening channels";
    case State::SettingUpVideo: return "Setting up video";
    case State::WaitingForFocus: return "Waiting for screen";
    case State::Streaming: return "Streaming";
    case State::Closed: return "Closed";
    case State::Failed: return "Failed";
    }
    return "?";
}

void PhoneSession::log(const std::string &msg)
{
    if (m_cb.log)
        m_cb.log(msg);
}

void PhoneSession::setState(State s)
{
    if (m_state == s)
        return;
    m_state = s;
    log(std::string("state: ") + stateName(s));
    if (m_cb.stateChanged)
        m_cb.stateChanged(s);
}

void PhoneSession::fail(const std::string &why)
{
    if (m_state == State::Failed)
        return;
    log("error: " + why);
    setState(State::Failed);
    if (m_cb.failed)
        m_cb.failed(why);
}

bool PhoneSession::start()
{
    std::string err;
    if (!m_tls.init(TlsEngine::Role::Server, m_config.certPem, m_config.keyPem, err)) {
        fail("TLS setup: " + err);
        return false;
    }
    m_reader.reset();
    m_unacked = 0;
    m_focused = false;
    setState(State::WaitingForVersion);
    return true;
}

void PhoneSession::send(const Message &m)
{
    Bytes out;
    std::string err;
    if (!encodeFrames(m, m_encrypt, out, err)) {
        fail(err);
        return;
    }
    if (m_cb.send)
        m_cb.send(out);
}

void PhoneSession::sendControl(uint16_t id, const Bytes &body, bool encrypted)
{
    send(Message(kControlChannel, id, false, encrypted, body));
}

void PhoneSession::onBytes(const uint8_t *data, size_t size)
{
    if (m_state == State::Failed || m_state == State::Closed || m_state == State::Idle)
        return;
    std::string err;
    // m_decrypt is checked per frame, so a read that holds the last handshake message and
    // the first encrypted frames together still works.
    if (!m_reader.feed(data, size, m_decrypt, [this](Message &&m) { handle(std::move(m)); }, err))
        fail(err);
}

void PhoneSession::handle(Message &&m)
{
    if (m_state == State::Failed || m_state == State::Closed)
        return;
    if (m.payload.size() < 2) {
        log("ignoring empty message on channel " + std::to_string(m.channel));
        return;
    }
    if (m.channel == kControlChannel)
        handleControl(m);
    else if (m.control)
        handleChannelControl(m);
    else if (int(m.channel) == m_videoChannel)
        handleVideo(m);
    else if (int(m.channel) == m_inputChannel)
        handleInput(m);
    else
        log("unhandled message 0x" + hexDump(m.payload.data(), 2) + " on channel " + std::to_string(m.channel));
}

void PhoneSession::handleControl(const Message &m)
{
    switch (m.id()) {
    case ControlMsg::VersionRequest: {
        if (m.bodySize() < 4) {
            fail("malformed version request");
            return;
        }
        const uint16_t major = getU16(m.body());
        const uint16_t minor = getU16(m.body() + 2);
        log("head unit speaks protocol " + std::to_string(major) + "." + std::to_string(minor));
        Bytes body;
        putU16(body, major);
        putU16(body, minor);
        putU16(body, 0); // MATCH
        sendControl(ControlMsg::VersionResponse, body, false);
        setState(State::Handshaking);
        break;
    }
    case ControlMsg::SslHandshake: {
        Bytes in(m.body(), m.body() + m.bodySize()), out;
        std::string err;
        if (!m_tls.handshake(in, out, err)) {
            fail(err);
            return;
        }
        if (!out.empty())
            sendControl(ControlMsg::SslHandshake, out, false);
        if (m_tls.established()) {
            const std::string subject = m_tls.peerSubject();
            log("TLS ready; head unit certificate: " + (subject.empty() ? std::string("(none)") : subject));
            setState(State::WaitingForAuth);
        }
        break;
    }
    case ControlMsg::AuthComplete: {
        const int64_t status = readVarintField(m.body(), m.bodySize(), 1, 0);
        if (status != kStatusOk) {
            fail("the head unit rejected the phone certificate (status " + std::to_string(status) + ")");
            return;
        }
        setState(State::Discovering);
        PbWriter req;
        req.string(4, m_config.deviceName).string(5, m_config.deviceBrand);
        sendControl(ControlMsg::ServiceDiscoveryRequest, req.data(), true);
        break;
    }
    case ControlMsg::ServiceDiscoveryResponse: {
        if (!parseServiceDiscovery(m.body(), m.bodySize(), m_discovery)) {
            fail("could not read the head unit's service list");
            return;
        }
        log("head unit: " + m_discovery.manufacturer + " " + m_discovery.model + " (" + m_discovery.carModel
            + " " + m_discovery.carYear + "), " + std::to_string(m_discovery.channels.size()) + " channels");

        const ChannelInfo *video = m_discovery.videoChannel();
        if (!video) {
            fail("the head unit offered no video channel");
            return;
        }
        m_videoChannel = int(video->id);
        if (!video->videoConfigs.empty())
            m_videoConfig = video->videoConfigs.front();
        m_channelsToOpen = {video->id};
        if (const ChannelInfo *input = m_discovery.inputChannel()) {
            m_inputChannel = int(input->id);
            m_channelsToOpen.push_back(input->id);
        }
        m_openIndex = 0;
        setState(State::OpeningChannels);
        openNextChannel();
        break;
    }
    case ControlMsg::PingRequest: {
        const int64_t ts = readVarintField(m.body(), m.bodySize(), 1, 0);
        PbWriter resp;
        resp.int64(1, ts);
        sendControl(ControlMsg::PingResponse, resp.data(), m.encrypted);
        break;
    }
    case ControlMsg::PingResponse:
        break;
    case ControlMsg::ShutdownRequest:
        log("head unit asked to shut down (reason " + std::to_string(readVarintField(m.body(), m.bodySize(), 1, 0)) + ")");
        sendControl(ControlMsg::ShutdownResponse, Bytes(), m_tls.established());
        setState(State::Closed);
        break;
    case ControlMsg::ShutdownResponse:
        setState(State::Closed);
        break;
    case ControlMsg::AudioFocusResponse:
    case ControlMsg::NavigationFocusResponse:
        break;
    default:
        log("unhandled control message 0x" + hexDump(m.payload.data(), 2));
        break;
    }
}

void PhoneSession::openNextChannel()
{
    if (m_openIndex >= m_channelsToOpen.size()) {
        onChannelsOpen();
        return;
    }
    const uint32_t id = m_channelsToOpen[m_openIndex];
    PbWriter req;
    req.int64(1, 0).int64(2, int64_t(id)); // priority, channel_id
    send(Message(uint8_t(id), ControlMsg::ChannelOpenRequest, true, true, req.data()));
}

void PhoneSession::handleChannelControl(const Message &m)
{
    if (m.id() != ControlMsg::ChannelOpenResponse) {
        log("unhandled channel-control message 0x" + hexDump(m.payload.data(), 2) + " on channel "
            + std::to_string(m.channel));
        return;
    }
    if (m_state != State::OpeningChannels || m_openIndex >= m_channelsToOpen.size()
        || m.channel != m_channelsToOpen[m_openIndex]) {
        log("unexpected channel open response on channel " + std::to_string(m.channel));
        return;
    }
    const int64_t status = readVarintField(m.body(), m.bodySize(), 1, 0);
    if (status != kStatusOk) {
        if (int(m.channel) == m_videoChannel) {
            fail("the head unit refused to open the video channel");
            return;
        }
        log("head unit refused channel " + std::to_string(m.channel) + "; continuing without it");
        if (int(m.channel) == m_inputChannel)
            m_inputChannel = -1;
    }
    ++m_openIndex;
    openNextChannel();
}

void PhoneSession::onChannelsOpen()
{
    if (m_inputChannel >= 0) {
        // Ask for no hardware keys yet; touch events arrive regardless.
        send(Message(uint8_t(m_inputChannel), InputMsg::BindingRequest, false, true, Bytes()));
    }
    setState(State::SettingUpVideo);
    PbWriter setup;
    setup.uint(1, m_configIndex);
    send(Message(uint8_t(m_videoChannel), AvMsg::SetupRequest, false, true, setup.data()));
}

void PhoneSession::handleVideo(const Message &m)
{
    switch (m.id()) {
    case AvMsg::SetupResponse: {
        int64_t status = 0;
        PbReader r(m.body(), m.bodySize());
        PbField f;
        bool haveConfig = false;
        while (r.next(f)) {
            if (f.number == 1)
                status = f.asInt();
            else if (f.number == 2)
                m_maxUnacked = uint32_t(f.varint);
            else if (f.number == 3 && !haveConfig && f.type == WireType::Varint) {
                m_configIndex = uint32_t(f.varint);
                haveConfig = true;
            }
        }
        if (status != kAvSetupOk) {
            fail("the head unit rejected the video setup (status " + std::to_string(status) + ")");
            return;
        }
        if (m_maxUnacked == 0)
            m_maxUnacked = 1;
        if (const ChannelInfo *video = m_discovery.videoChannel())
            if (m_configIndex < video->videoConfigs.size())
                m_videoConfig = video->videoConfigs[m_configIndex];
        log("video: " + std::to_string(m_videoConfig.width()) + "x" + std::to_string(m_videoConfig.height()) + " @"
            + std::to_string(m_videoConfig.framesPerSecond()) + "fps, up to " + std::to_string(m_maxUnacked)
            + " frames in flight");
        if (m_cb.videoConfigured)
            m_cb.videoConfigured(m_videoConfig);

        setState(State::WaitingForFocus);
        PbWriter focus;
        focus.int64(1, 0).uint(2, kFocusFocused).uint(3, 0);
        send(Message(uint8_t(m_videoChannel), AvMsg::VideoFocusRequest, false, true, focus.data()));
        break;
    }
    case AvMsg::VideoFocusIndication: {
        const bool focused = readVarintField(m.body(), m.bodySize(), 1, 0) == kFocusFocused;
        if (m_state == State::WaitingForFocus && focused)
            startVideo();
        if (focused != m_focused) {
            m_focused = focused;
            log(focused ? "car screen shows Coachman" : "car screen switched away");
            if (m_cb.videoFocus)
                m_cb.videoFocus(focused);
        }
        break;
    }
    case AvMsg::MediaAck: {
        int64_t acked = readVarintField(m.body(), m.bodySize(), 2, 1);
        if (acked < 1)
            acked = 1;
        m_unacked = acked >= int64_t(m_unacked) ? 0 : m_unacked - uint32_t(acked);
        break;
    }
    default:
        log("unhandled video message 0x" + hexDump(m.payload.data(), 2));
        break;
    }
}

void PhoneSession::startVideo()
{
    PbWriter start;
    start.int64(1, m_videoSession).uint(2, m_configIndex);
    send(Message(uint8_t(m_videoChannel), AvMsg::StartIndication, false, true, start.data()));
    m_unacked = 0;
    setState(State::Streaming);
}

void PhoneSession::handleInput(const Message &m)
{
    switch (m.id()) {
    case InputMsg::InputEvent: {
        TouchEvent ev;
        bool hasTouch = false;
        if (parseInputEvent(m.body(), m.bodySize(), ev, hasTouch) && hasTouch && m_cb.touch)
            m_cb.touch(ev);
        break;
    }
    case InputMsg::BindingResponse:
        break;
    default:
        log("unhandled input message 0x" + hexDump(m.payload.data(), 2));
        break;
    }
}

bool PhoneSession::canSendVideo() const
{
    return m_state == State::Streaming && m_focused && m_unacked < m_maxUnacked;
}

bool PhoneSession::sendCodecConfig(const Bytes &spsPps)
{
    if (m_state != State::Streaming)
        return false;
    send(Message(uint8_t(m_videoChannel), AvMsg::Media, false, true, spsPps));
    ++m_unacked;
    return m_state == State::Streaming;
}

bool PhoneSession::sendVideoFrame(uint64_t timestampUs, const Bytes &accessUnit)
{
    if (!canSendVideo())
        return false;
    Bytes body;
    body.reserve(accessUnit.size() + 8);
    putU64(body, timestampUs);
    body.insert(body.end(), accessUnit.begin(), accessUnit.end());
    send(Message(uint8_t(m_videoChannel), AvMsg::MediaWithTimestamp, false, true, body));
    ++m_unacked;
    return m_state == State::Streaming;
}

void PhoneSession::requestShutdown()
{
    if (!m_tls.established() || m_state == State::Closed || m_state == State::Failed)
        return;
    PbWriter req;
    req.uint(1, kShutdownQuit);
    sendControl(ControlMsg::ShutdownRequest, req.data(), true);
}

} // namespace coachman
