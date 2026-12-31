// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/PhoneSession.h"

#include "coachman/Ids.h"
#include "coachman/Protobuf.h"

#include <algorithm>
#include <cctype>

namespace coachman {

namespace {
constexpr int kStatusOk = 0;
constexpr int kAvSetupWait = 1;
constexpr int kFocusProjected = 1;
constexpr int kFocusNative = 2;
constexpr int kFocusProjectedNoInput = 4;
constexpr int kAckReportTicks = 5; // one report of the car's video acks, this long after the picture starts
constexpr int kShutdownQuit = 1;
constexpr uint32_t kAudioSlack = 4;           // cars acknowledge sound in bursts
constexpr int64_t kAudioAckWaitUs = 2000000;  // then the car is taken not to acknowledge it

std::string hex16(uint16_t v)
{
    const uint8_t b[] = {uint8_t(v >> 8), uint8_t(v)};
    std::string h = hexDump(b, 2);
    h.erase(2, 1);
    return "0x" + h;
}

const char *controlName(uint16_t id)
{
    switch (id) {
    case ControlMsg::VersionResponse: return "version response";
    case ControlMsg::ServiceDiscoveryRequest: return "service discovery request";
    case ControlMsg::ChannelOpenRequest: return "channel open request";
    case ControlMsg::ChannelCloseNotification: return "channel closed";
    case ControlMsg::VoiceSessionRequest: return "voice button";
    case ControlMsg::ServiceDiscoveryUpdate: return "service update";
    default: return "";
    }
}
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
    m_videoReady = m_videoStarted = false;
    m_videoSession = 0;
    m_waitTicks = -1;
    m_ackReportTicks = -1;
    m_framesAcked = 0;
    m_seen.clear();
    m_sensorChannel = m_bluetoothChannel = -1;
    m_sensorQueue.clear();
    m_sensorPending = 0;
    m_sensorWaitTicks = -1;
    m_otherChannels.clear();
    m_traffic.clear();
    m_videoAckUs = m_soundAckUs = m_pingAnswerUs = -1;
    m_recentlySent.clear();
    for (Audio &a : m_audio)
        a = Audio();
    audio(Sound::Speech).sound = Sound::Speech;
    m_mic = Microphone();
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
    const bool media = !m.control && m.id() <= AvMsg::Media
                       && (int(m.channel) == m_videoChannel || audioOn(m.channel));
    const bool ping = m.channel == kControlChannel
                      && (m.id() == ControlMsg::PingRequest || m.id() == ControlMsg::PingResponse);
    if (!media && !ping) {
        const std::string name = m.channel == kControlChannel || m.control ? controlName(m.id()) : "";
        note("phone " + hex16(m.id()) + (name.empty() ? "" : " " + name) + " ch" + std::to_string(m.channel));
        m_recentlySent.push_back(hex16(m.id()) + (name.empty() ? "" : " " + name) + " on channel "
                                 + std::to_string(m.channel));
        if (m_recentlySent.size() > 4)
            m_recentlySent.erase(m_recentlySent.begin());
    }
    if (m_cb.send)
        m_cb.send(out);
}

void PhoneSession::logUnhandled(const char *where, const Message &m)
{
    const std::string name = m.channel == kControlChannel || m.control ? controlName(m.id()) : "";
    log(std::string("ignored ") + where + " message " + hex16(m.id()) + (name.empty() ? "" : " (" + name + ")")
        + " on channel " + std::to_string(m.channel) + " while \"" + stateName(m_state) + "\", body ["
        + hexDump(m.body(), m.bodySize(), 32) + "]");
}

void PhoneSession::tick(int64_t nowUs)
{
    if (m_state < State::OpeningChannels || m_state > State::Streaming)
        return;
    PbWriter ping;
    ping.int64(1, nowUs);
    sendControl(ControlMsg::PingRequest, ping.data(), true);
    // A head unit that says "wait" and then nothing more would otherwise never get video.
    if (m_waitTicks >= 0 && ++m_waitTicks >= 2 && !m_videoReady)
        onVideoReady();
    m_clockUs = nowUs;
    // A car that never answers opening one of the extra services must not hold up the rest.
    if (m_state == State::OpeningChannels && m_openIndex < m_channelsToOpen.size() && ++m_openWaitTicks >= 3) {
        const uint32_t ch = m_channelsToOpen[m_openIndex];
        const bool extra = int(ch) == m_sensorChannel || int(ch) == m_bluetoothChannel
                           || std::find(m_otherChannels.begin(), m_otherChannels.end(), ch) != m_otherChannels.end();
        if (extra) {
            log("the car did not answer opening channel " + std::to_string(ch) + "; going on without it");
            if (int(ch) == m_sensorChannel)
                m_sensorChannel = -1;
            if (int(ch) == m_bluetoothChannel)
                m_bluetoothChannel = -1;
            ++m_openIndex;
            openNextChannel();
        }
    }
    if (m_sensorWaitTicks >= 0 && ++m_sensorWaitTicks >= 2) {
        log("sensors: no answer about sensor " + std::to_string(m_sensorPending) + "; asking for the next");
        askNextSensor();
    }
    if (m_ackReportTicks >= 0 && ++m_ackReportTicks >= kAckReportTicks) {
        m_ackReportTicks = -1;
        log("video: the car has acknowledged " + std::to_string(m_framesAcked) + " frames so far");
    }
    for (Audio &a : m_audio)
        if (a.waitTicks >= 0 && ++a.waitTicks >= 2 && !a.ready)
            onAudioReady(a);
    if (m_mic.stage == Microphone::Stage::SettingUp && ++m_mic.waitTicks >= 2) {
        m_mic.stage = Microphone::Stage::Ready; // some cars do not answer the setup
        askMicrophone();
    }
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
    // Each kind of message the car sends, once: shows what a car we do not know expects.
    const uint32_t kind = uint32_t(m.channel) << 16 | m.id();
    if (std::find(m_seen.begin(), m_seen.end(), kind) == m_seen.end()) {
        m_seen.push_back(kind);
        const std::string name = m.channel == kControlChannel || m.control ? controlName(m.id()) : "";
        log("car sent " + hex16(m.id()) + (name.empty() ? "" : " (" + name + ")") + " on channel "
            + std::to_string(m.channel) + " (first time)");
    }
    if (!m.control && m.id() == AvMsg::MediaAck && int(m.channel) == m_videoChannel)
        m_videoAckUs = m_clockUs;
    else if (!m.control && m.id() == AvMsg::MediaAck && audioOn(m.channel))
        m_soundAckUs = m_clockUs;
    else if (m.channel == kControlChannel && m.id() == ControlMsg::PingResponse)
        m_pingAnswerUs = m_clockUs;
    else if (m_sensorChannel >= 0 && int(m.channel) == m_sensorChannel && m.id() == SensorMsg::Batch)
        ; // the car's sensors report all the time; they would crowd out everything else
    else if (m.channel != kControlChannel || m.id() != ControlMsg::PingRequest)
        note("car " + hex16(m.id()) + " ch" + std::to_string(m.channel));
    if (m.channel == kControlChannel)
        handleControl(m);
    else if (m.control)
        handleChannelControl(m);
    else if (int(m.channel) == m_videoChannel)
        handleVideo(m);
    else if (int(m.channel) == m_inputChannel)
        handleInput(m);
    else if (Audio *a = audioOn(m.channel))
        handleAudio(*a, m);
    else if (int(m.channel) == m_mic.channel)
        handleMicrophone(m);
    else if (m_sensorChannel >= 0 && int(m.channel) == m_sensorChannel)
        handleSensors(m);
    else if (m_bluetoothChannel >= 0 && int(m.channel) == m_bluetoothChannel)
        handleBluetooth(m);
    else if (std::find(m_otherChannels.begin(), m_otherChannels.end(), m.channel) != m_otherChannels.end())
        return; // opened as the official phone does; the first of each kind is logged above
    else
        logUnhandled("service", m);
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
        m_huMajor = major;
        m_huMinor = minor;
        // The official phone's answers: 1.7 to anything up to 1.7, 6.2 to anything newer.
        const bool old = major < 1 || (major == 1 && minor <= 7);
        log("head unit speaks protocol " + std::to_string(major) + "." + std::to_string(minor) + "; answering "
            + (old ? "1.7" : "6.2"));
        Bytes body;
        putU16(body, old ? 1 : 6);
        putU16(body, old ? 7 : 2);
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
        if (!m_config.instanceId.empty() && (m_huMajor > 1 || (m_huMajor == 1 && m_huMinor >= 6))) {
            PbWriter info;
            info.string(1, m_config.instanceId);
            req.message(6, info);
        }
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
        // Everything the car offers, in its words. The official phone opens all of it, and a
        // car may wait for some of it before it shows the phone (sensors, Bluetooth).
        for (const ChannelInfo &c : m_discovery.channels) {
            log("car offers channel " + std::to_string(c.id) + ": " + c.describe());
            if (c.id == 0 || int(c.id) == m_videoChannel || int(c.id) == m_inputChannel)
                continue;
            if (c.kind == ChannelInfo::Kind::AvOutput || c.kind == ChannelInfo::Kind::AvInput)
                continue; // sound and the microphone are opened when they are set up
            if (c.serviceField == 11 || c.serviceField == 12 || c.serviceField == 13) {
                // The official phone leaves the media browser, notifications and unknown vendor
                // extensions closed; a car may wait on one that is opened and never spoken to.
                log("leaving channel " + std::to_string(c.id) + " (" + c.describe() + ") closed, as the official phone does");
                continue;
            }
            if (c.kind == ChannelInfo::Kind::Sensor && m_sensorChannel < 0)
                m_sensorChannel = int(c.id);
            else if (c.kind == ChannelInfo::Kind::Bluetooth && m_bluetoothChannel < 0)
                m_bluetoothChannel = int(c.id);
            else
                m_otherChannels.push_back(c.id);
            m_channelsToOpen.push_back(c.id);
        }
        for (const ChannelInfo &c : m_discovery.channels) {
            if (c.kind != ChannelInfo::Kind::AvOutput || c.isVideo())
                continue;
            std::string formats;
            for (const AudioConfig &a : c.audioConfigs)
                formats += " " + std::to_string(a.sampleRate) + "/" + std::to_string(a.bits) + "/" + std::to_string(a.channels);
            log("sound channel " + std::to_string(c.id) + ": type " + std::to_string(c.audioType) + ", codec "
                + std::to_string(c.streamType) + "," + formats);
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
        if (m_cb.audioFocus)
            m_cb.audioFocus(int(readVarintField(m.body(), m.bodySize(), 1, 0)),
                            readVarintField(m.body(), m.bodySize(), 2, 0) != 0);
        break;
    case ControlMsg::NavigationFocusResponse:
    case ControlMsg::CallAvailability:
        break; // notices that need no answer
    case ControlMsg::UnexpectedMessage: {
        std::string last;
        for (const auto &s : m_recentlySent)
            last += (last.empty() ? "" : ", ") + s;
        log(std::string("the car did not expect something we sent, while \"") + stateName(m_state)
            + "\"; last sent: " + last);
        break;
    }
    case ControlMsg::FramingError:
        fail("the car could not read our data (framing error)");
        break;
    default:
        logUnhandled("control", m);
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
    m_openWaitTicks = 0;
    PbWriter req;
    req.int64(1, 0).int64(2, int64_t(id)); // priority, channel_id
    send(Message(uint8_t(id), ControlMsg::ChannelOpenRequest, true, true, req.data()));
}

void PhoneSession::handleChannelControl(const Message &m)
{
    if (m.id() != ControlMsg::ChannelOpenResponse) {
        logUnhandled("channel-control", m);
        return;
    }
    Audio *a = audioOn(m.channel);
    if (a && !a->setUp) {
        if (readVarintField(m.body(), m.bodySize(), 1, 0) != kStatusOk) {
            log("the car refused sound channel " + std::to_string(m.channel) + "; going on without it");
            a->channel = -1;
            return;
        }
        a->setUp = true;
        PbWriter setup;
        setup.uint(1, AvMsg::kCodecPcm);
        send(Message(m.channel, AvMsg::SetupRequest, false, true, setup.data()));
        return;
    }
    if (int(m.channel) == m_mic.channel && m_mic.stage == Microphone::Stage::Opening) {
        if (readVarintField(m.body(), m.bodySize(), 1, 0) != kStatusOk) {
            onMicrophoneRefused("its channel");
            return;
        }
        m_mic.stage = Microphone::Stage::SettingUp;
        m_mic.waitTicks = 0;
        PbWriter setup;
        setup.uint(1, AvMsg::kCodecPcm);
        send(Message(m.channel, AvMsg::SetupRequest, false, true, setup.data()));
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
        if (int(m.channel) == m_sensorChannel)
            m_sensorChannel = -1;
        if (int(m.channel) == m_bluetoothChannel)
            m_bluetoothChannel = -1;
    } else {
        onServiceOpened(m.channel);
    }
    ++m_openIndex;
    openNextChannel();
}

void PhoneSession::note(const std::string &line)
{
    m_traffic.push_back(std::to_string(m_clockUs / 1000000 % 1000) + "s " + line);
    if (m_traffic.size() > 24)
        m_traffic.erase(m_traffic.begin());
}

std::string PhoneSession::recentTraffic() const
{
    auto ago = [this](int64_t us) {
        return us >= 0 ? std::to_string((m_clockUs - us) / 1000000) + " s before" : std::string("never");
    };
    std::string s = "last video ack " + ago(m_videoAckUs) + ", last sound ack " + ago(m_soundAckUs)
                    + ", last ping answer " + ago(m_pingAnswerUs) + "; last messages:";
    for (const std::string &t : m_traffic)
        s += " | " + t;
    return s;
}

void PhoneSession::onServiceOpened(uint32_t channel)
{
    const ChannelInfo *info = nullptr;
    for (const ChannelInfo &c : m_discovery.channels)
        if (c.id == channel)
            info = &c;
    if (!info)
        return;
    if (int(channel) == m_sensorChannel) {
        // Driving status and night mode first, as the official phone does, then the rest the
        // car offers. One at a time: some cars handle one request at a time.
        static const int wanted[] = {SensorMsg::kDrivingStatus, SensorMsg::kNightMode, 1, 3, 8, 7, 2, 6};
        m_sensorQueue.clear();
        for (int t : wanted)
            if (std::find(info->sensorTypes.begin(), info->sensorTypes.end(), t) != info->sensorTypes.end())
                m_sensorQueue.push_back(t);
        for (int t : info->sensorTypes)
            if (std::find(m_sensorQueue.begin(), m_sensorQueue.end(), t) == m_sensorQueue.end())
                m_sensorQueue.push_back(t);
        askNextSensor();
    } else if (int(channel) == m_bluetoothChannel) {
        if (info->carBluetoothAddress == "SKIP_THIS_BLUETOOTH") {
            log("Bluetooth: the car says to skip it");
            return;
        }
        std::string phone = m_config.bluetoothAddress;
        std::transform(phone.begin(), phone.end(), phone.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        if (phone.size() != 17) {
            log("Bluetooth: this phone's own address is unknown, so the car is not told which phone this is");
            return;
        }
        const std::vector<int> &offered = info->pairingMethods;
        auto offers = [&](int m) { return std::find(offered.begin(), offered.end(), m) != offered.end(); };
        const int method = offers(BluetoothMsg::kNumericComparison) ? BluetoothMsg::kNumericComparison
                           : offers(BluetoothMsg::kPin)             ? BluetoothMsg::kPin
                           : !offered.empty()                       ? offered.front()
                                                                    : BluetoothMsg::kNumericComparison;
        log("Bluetooth: telling the car (" + info->carBluetoothAddress + ") that this phone is " + phone
            + ", pairing method " + std::to_string(method));
        PbWriter req;
        req.string(1, phone).int64(2, method);
        send(Message(uint8_t(channel), BluetoothMsg::PairingRequest, false, true, req.data()));
    }
}

void PhoneSession::askNextSensor()
{
    m_sensorPending = 0;
    m_sensorWaitTicks = -1;
    if (m_sensorChannel < 0 || m_sensorQueue.empty())
        return;
    m_sensorPending = m_sensorQueue.front();
    m_sensorQueue.erase(m_sensorQueue.begin());
    m_sensorWaitTicks = 0;
    // Sensors that report many times a second: no faster than every 500 ms.
    const bool fast = m_sensorPending == 14 || m_sensorPending == 19 || m_sensorPending == 20 || m_sensorPending == 21;
    PbWriter req;
    req.int64(1, m_sensorPending).int64(2, fast ? 500 : 0);
    send(Message(uint8_t(m_sensorChannel), SensorMsg::Request, false, true, req.data()));
}

void PhoneSession::handleSensors(const Message &m)
{
    switch (m.id()) {
    case SensorMsg::Response:
    case SensorMsg::Error: {
        const int64_t status = readVarintField(m.body(), m.bodySize(), 1, 0);
        log("sensors: the car " + std::string(m.id() == SensorMsg::Error ? "reported an error" : "answered")
            + " about sensor " + std::to_string(m_sensorPending) + ", status " + std::to_string(status));
        if (m_sensorPending)
            askNextSensor();
        break;
    }
    case SensorMsg::Batch:
        break; // not used yet; the first one is logged above
    default:
        logUnhandled("sensor", m);
        break;
    }
}

void PhoneSession::handleBluetooth(const Message &m)
{
    switch (m.id()) {
    case BluetoothMsg::PairingResponse: {
        const int64_t status = readVarintField(m.body(), m.bodySize(), 1, 0);
        const bool already = readVarintField(m.body(), m.bodySize(), 2, 0) != 0;
        log("Bluetooth: the car answered" + std::string(status == kStatusOk ? "" : " with status " + std::to_string(status))
            + (already ? ": already paired with this phone" : ": not paired with this phone yet"));
        break;
    }
    case BluetoothMsg::AuthData: {
        std::string code;
        PbReader r(m.body(), m.bodySize());
        PbField f;
        while (r.next(f))
            if (f.number == 1 && f.type == WireType::LengthDelimited)
                code = f.asString();
        log("Bluetooth: the car shows the code " + code + " to pair; accept it on the phone if it asks");
        break;
    }
    default:
        logUnhandled("bluetooth", m);
        break;
    }
}

void PhoneSession::onChannelsOpen()
{
    if (m_inputChannel >= 0) {
        // Bind every key the car offers, as the official phone does.
        PbWriter keys;
        if (const ChannelInfo *input = m_discovery.inputChannel())
            for (uint32_t k : input->keycodes)
                keys.int64(1, int32_t(k));
        send(Message(uint8_t(m_inputChannel), InputMsg::BindingRequest, false, true, keys.data()));
    }
    setState(State::SettingUpVideo);
    PbWriter setup;
    setup.uint(1, AvMsg::kCodecH264);
    send(Message(uint8_t(m_videoChannel), AvMsg::SetupRequest, false, true, setup.data()));
    for (Audio &a : m_audio)
        openAudio(a);
}

PhoneSession::Audio *PhoneSession::audioOn(int channel)
{
    for (Audio &a : m_audio)
        if (a.channel >= 0 && a.channel == channel)
            return &a;
    return nullptr;
}

bool PhoneSession::hasMicrophone() const
{
    return m_state > State::OpeningChannels && m_state <= State::Streaming && !m_mic.refused
           && m_discovery.microphoneChannel();
}

void PhoneSession::openMicrophone()
{
    if (!hasMicrophone()) {
        if (m_cb.microphone)
            m_cb.microphone(false);
        return;
    }
    if (m_mic.wanted)
        return;
    m_mic.wanted = true;
    if (m_mic.stage == Microphone::Stage::Ready) {
        askMicrophone();
    } else if (m_mic.stage == Microphone::Stage::Closed) {
        const ChannelInfo *mic = m_discovery.microphoneChannel();
        m_mic.channel = int(mic->id);
        if (!mic->audioConfigs.empty())
            m_mic.config = mic->audioConfigs.front();
        m_mic.stage = Microphone::Stage::Opening;
        PbWriter req;
        req.int64(1, 0).int64(2, int64_t(mic->id));
        send(Message(uint8_t(mic->id), ControlMsg::ChannelOpenRequest, true, true, req.data()));
    }
}

void PhoneSession::askMicrophone()
{
    if (!m_mic.wanted)
        return;
    PbWriter req;
    req.boolean(1, true).boolean(2, false).boolean(3, false).uint(4, 2);
    send(Message(uint8_t(m_mic.channel), AvMsg::InputOpenRequest, false, true, req.data()));
    PbWriter begins;
    begins.uint(1, 1);
    sendControl(ControlMsg::VoiceSessionRequest, begins.data(), true);
}

void PhoneSession::closeMicrophone()
{
    if (!m_mic.wanted)
        return;
    m_mic.wanted = m_mic.open = false;
    if (m_mic.stage != Microphone::Stage::Ready || m_state > State::Streaming)
        return;
    PbWriter req;
    req.boolean(1, false);
    send(Message(uint8_t(m_mic.channel), AvMsg::InputOpenRequest, false, true, req.data()));
    PbWriter ends;
    ends.uint(1, 2);
    sendControl(ControlMsg::VoiceSessionRequest, ends.data(), true);
}

void PhoneSession::onMicrophoneRefused(const std::string &why)
{
    log("the car refused its microphone (" + why + ")");
    const bool wanted = m_mic.wanted;
    m_mic.refused = true;
    m_mic.wanted = m_mic.open = false;
    if (wanted && m_cb.microphone)
        m_cb.microphone(false);
}

void PhoneSession::handleMicrophone(const Message &m)
{
    switch (m.id()) {
    case AvMsg::SetupResponse:
        if (m_mic.stage != Microphone::Stage::SettingUp)
            return;
        m_mic.stage = Microphone::Stage::Ready;
        askMicrophone();
        break;
    case AvMsg::InputOpenResponse: {
        if (!m_mic.wanted)
            return; // the answer to closing it, or a late one
        const int64_t status = readVarintField(m.body(), m.bodySize(), 1, 0);
        if (status != kStatusOk) {
            onMicrophoneRefused("status " + std::to_string(status));
            return;
        }
        m_mic.session = int32_t(readVarintField(m.body(), m.bodySize(), 2, 0));
        if (!m_mic.open) {
            m_mic.open = true;
            log("microphone: " + std::to_string(m_mic.config.sampleRate) + " Hz, "
                + std::to_string(m_mic.config.channels) + " channel(s)");
            if (m_cb.microphone)
                m_cb.microphone(true);
        }
        break;
    }
    case AvMsg::MediaWithTimestamp: {
        PbWriter ack;
        ack.int64(1, m_mic.session).uint(2, 1);
        send(Message(m.channel, AvMsg::MediaAck, false, true, ack.data()));
        if (m_mic.open && m.bodySize() > 8 && m_cb.microphoneData)
            m_cb.microphoneData(m.body() + 8, m.bodySize() - 8);
        break;
    }
    case AvMsg::Media: // the format, which we know
        break;
    default:
        logUnhandled("microphone", m);
        break;
    }
}

void PhoneSession::openAudio(Audio &a)
{
    const int type = a.sound == Sound::Music ? kAudioMedia : kAudioSpeech;
    const ChannelInfo *audio = m_cb.audioReady ? m_discovery.audioChannel(type) : nullptr;
    if (!audio) {
        if (m_cb.audioReady)
            log(std::string("the car offers no sound channel for ") + (a.sound == Sound::Music ? "music" : "speech"));
        return;
    }
    a.channel = int(audio->id);
    PbWriter req;
    req.int64(1, 0).int64(2, int64_t(audio->id));
    send(Message(uint8_t(audio->id), ControlMsg::ChannelOpenRequest, true, true, req.data()));
}

void PhoneSession::handleAudio(Audio &a, const Message &m)
{
    switch (m.id()) {
    case AvMsg::SetupResponse: {
        if (a.ready)
            return;
        int64_t status = 0;
        int64_t preferred = -1;
        PbReader r(m.body(), m.bodySize());
        PbField f;
        while (r.next(f)) {
            if (f.number == 1)
                status = f.asInt();
            else if (f.number == 2)
                a.maxUnacked = uint32_t(f.varint);
            else if (f.number == 3 && preferred < 0 && f.type == WireType::Varint)
                preferred = f.asInt();
        }
        if (a.maxUnacked == 0)
            a.maxUnacked = 1;

        std::vector<AudioConfig> configs;
        for (const ChannelInfo &c : m_discovery.channels)
            if (int(c.id) == a.channel)
                configs = c.audioConfigs;
        const bool music = a.sound == Sound::Music;
        if (configs.empty())
            configs.push_back(music ? AudioConfig() : AudioConfig{16000, 16, 1});
        a.configIndex = 0;
        if (preferred >= 0 && size_t(preferred) < configs.size()) {
            a.configIndex = uint32_t(preferred);
        } else {
            for (size_t i = 0; i < configs.size(); ++i)
                if (configs[i].sampleRate == (music ? 48000 : 16000) && configs[i].channels == (music ? 2 : 1)) {
                    a.configIndex = uint32_t(i);
                    break;
                }
        }
        a.config = configs[a.configIndex];
        if (status == kAvSetupWait) {
            if (a.waitTicks < 0)
                a.waitTicks = 0;
            return;
        }
        onAudioReady(a);
        break;
    }
    case AvMsg::MediaAck: {
        uint32_t acked = 0; // one receive time each, or else a count
        PbReader r(m.body(), m.bodySize());
        PbField f;
        int64_t count = 1;
        while (r.next(f)) {
            if (f.number == 2)
                count = f.asInt();
            else if (f.number == 3 && f.type == WireType::Varint)
                ++acked;
        }
        if (acked == 0)
            acked = count < 1 ? 1 : uint32_t(std::min<int64_t>(count, 4096));
        a.unacked = acked >= a.unacked ? 0 : a.unacked - acked;
        a.acked = true;
        break;
    }
    case AvMsg::AudioUnderflow:
        if (m_cb.audioUnderflow)
            m_cb.audioUnderflow(a.sound);
        break;
    default:
        logUnhandled("sound", m);
        break;
    }
}

void PhoneSession::onAudioReady(Audio &a)
{
    if (a.config.bits != 16 || a.config.channels < 1 || a.config.channels > 2
        || a.config.sampleRate < 8000 || a.config.sampleRate > 192000) {
        log("the car wants sound in a format Coachman does not make; sound stays on the phone");
        a.waitTicks = -1;
        return;
    }
    a.ready = true;
    log(std::string(a.sound == Sound::Music ? "music: " : "speech: ") + std::to_string(a.config.sampleRate) + " Hz, " + std::to_string(a.config.channels)
        + " channels, up to " + std::to_string(a.maxUnacked) + " messages in flight");
    if (m_cb.audioReady)
        m_cb.audioReady(a.sound, a.config);
}

void PhoneSession::requestAudioFocus(int type)
{
    if ((!m_audio[0].ready && !m_audio[1].ready) || m_state == State::Closed || m_state == State::Failed)
        return;
    PbWriter req;
    req.uint(1, uint64_t(type));
    sendControl(ControlMsg::AudioFocusRequest, req.data(), true);
}

void PhoneSession::startAudio(Sound sound)
{
    Audio &a = audio(sound);
    if (!a.ready || a.started || m_state == State::Closed || m_state == State::Failed)
        return;
    PbWriter start;
    start.int64(1, a.session).uint(2, a.configIndex);
    send(Message(uint8_t(a.channel), AvMsg::StartIndication, false, true, start.data()));
    a.started = true;
    a.unacked = 0;
    a.acked = a.unpaced = false;
    a.ackUs = -1;
}

void PhoneSession::stopAudio(Sound sound)
{
    Audio &a = audio(sound);
    if (!a.started)
        return;
    a.started = false;
    ++a.session;
    if (m_state != State::Closed && m_state != State::Failed)
        send(Message(uint8_t(a.channel), AvMsg::StopIndication, false, true));
}

bool PhoneSession::audioHasRoom(Sound sound, int64_t nowUs)
{
    Audio &a = audio(sound);
    if (!a.started)
        return false;
    if (a.acked || a.ackUs < 0) {
        if (a.acked && a.unpaced) {
            a.unpaced = false; // it does after all
            a.unacked = 0;
        }
        a.ackUs = nowUs;
        a.acked = false;
    }
    if (a.unpaced || a.unacked < a.maxUnacked + kAudioSlack)
        return true;
    if (nowUs - a.ackUs < kAudioAckWaitUs)
        return false;
    log("the car does not acknowledge sound; sending it as it comes");
    a.unpaced = true;
    return true;
}

bool PhoneSession::sendAudio(Sound sound, uint64_t timestampUs, const uint8_t *samples, size_t size)
{
    Audio &a = audio(sound);
    if (!a.started || m_state == State::Closed || m_state == State::Failed)
        return false;
    Bytes body;
    body.reserve(size + 8);
    putU64(body, timestampUs);
    body.insert(body.end(), samples, samples + size);
    send(Message(uint8_t(a.channel), AvMsg::MediaWithTimestamp, false, true, body));
    ++a.unacked;
    return m_state != State::Failed;
}

void PhoneSession::handleVideo(const Message &m)
{
    switch (m.id()) {
    case AvMsg::SetupResponse: {
        if (m_videoReady)
            return; // one more would restart a running stream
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
        if (m_maxUnacked == 0)
            m_maxUnacked = 1;
        if (status == kAvSetupWait) {
            log("the car asked us to wait before sending video");
            if (m_waitTicks < 0)
                m_waitTicks = 0;
            return;
        }
        onVideoReady();
        break;
    }
    case AvMsg::VideoFocusIndication:
        setVideoFocus(int(readVarintField(m.body(), m.bodySize(), 1, 0)));
        break;
    case AvMsg::VideoFocusRequest: {
        // The car asks us to change focus: comply and confirm.
        const int mode = int(readVarintField(m.body(), m.bodySize(), 2, 0));
        const bool projected = mode == kFocusProjected || mode == kFocusProjectedNoInput;
        PbWriter ok;
        ok.int64(1, projected ? mode : kFocusNative).boolean(2, false);
        send(Message(uint8_t(m_videoChannel), AvMsg::VideoFocusIndication, false, true, ok.data()));
        setVideoFocus(mode);
        break;
    }
    case AvMsg::MediaAck: {
        int64_t acked = readVarintField(m.body(), m.bodySize(), 2, 1);
        if (acked < 1)
            acked = 1;
        m_unacked = acked >= int64_t(m_unacked) ? 0 : m_unacked - uint32_t(acked);
        if (m_framesAcked == 0)
            log("video: the car acknowledged its first frame");
        m_framesAcked += uint32_t(acked);
        break;
    }
    default:
        logUnhandled("video", m);
        break;
    }
}

void PhoneSession::onVideoReady()
{
    m_videoReady = true;
    if (const ChannelInfo *video = m_discovery.videoChannel()) {
        if (m_configIndex >= video->videoConfigs.size())
            m_configIndex = 0;
        if (m_configIndex < video->videoConfigs.size())
            m_videoConfig = video->videoConfigs[m_configIndex];
    }
    log("video: " + std::to_string(m_videoConfig.width()) + "x" + std::to_string(m_videoConfig.height()) + " @"
        + std::to_string(m_videoConfig.framesPerSecond()) + "fps, up to " + std::to_string(m_maxUnacked)
        + " frames in flight");
    if (m_cb.videoConfigured)
        m_cb.videoConfigured(m_videoConfig);

    // Official order: START, then ask to be shown.
    startVideo();
    setState(m_focused ? State::Streaming : State::WaitingForFocus);
    PbWriter focus;
    focus.uint(2, kFocusProjected).uint(3, 0);
    send(Message(uint8_t(m_videoChannel), AvMsg::VideoFocusRequest, false, true, focus.data()));
    if (m_focused && m_cb.videoFocus)
        m_cb.videoFocus(true); // it came before the config, too early to start encoding
}

void PhoneSession::setVideoFocus(int mode)
{
    const bool focused = mode == kFocusProjected || mode == kFocusProjectedNoInput;
    const bool changed = focused != m_focused;
    m_focused = focused;
    if (!m_videoReady)
        return;
    if (focused) {
        if (!m_videoStarted)
            startVideo();
        setState(State::Streaming);
        if (changed && m_framesAcked == 0 && m_ackReportTicks < 0)
            m_ackReportTicks = 0;
    } else if (mode == kFocusNative) {
        stopVideo(); // the car may drop its decoder; a new START brings it back
    }
    if (changed) {
        log(focused ? "car screen shows Coachman" : "car screen switched away");
        if (m_cb.videoFocus)
            m_cb.videoFocus(focused);
    }
}

void PhoneSession::startVideo()
{
    PbWriter start;
    start.int64(1, m_videoSession).uint(2, m_configIndex);
    send(Message(uint8_t(m_videoChannel), AvMsg::StartIndication, false, true, start.data()));
    m_videoStarted = true;
    m_unacked = 0;
}

void PhoneSession::stopVideo()
{
    if (!m_videoStarted)
        return;
    send(Message(uint8_t(m_videoChannel), AvMsg::StopIndication, false, true));
    m_videoStarted = false;
    ++m_videoSession;
}

void PhoneSession::handleInput(const Message &m)
{
    switch (m.id()) {
    case InputMsg::InputEvent: {
        TouchEvent ev;
        bool hasTouch = false;
        if (parseInputEvent(m.body(), m.bodySize(), ev, hasTouch) && hasTouch && m_cb.touch)
            m_cb.touch(ev);
        if (m_cb.key)
            for (const KeyEvent &k : parseKeyEvents(m.body(), m.bodySize()))
                m_cb.key(k);
        break;
    }
    case InputMsg::BindingResponse:
        break;
    default:
        logUnhandled("input", m);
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
    // Not counted as in flight: cars need only acknowledge frames, not the codec config.
    send(Message(uint8_t(m_videoChannel), AvMsg::Media, false, true, spsPps));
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
