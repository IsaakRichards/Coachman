// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "FakeHeadUnit.h"

#include "coachman/Ids.h"
#include "coachman/Protobuf.h"

namespace coachman {

FakeHeadUnit::FakeHeadUnit(Options options, std::function<void(const Bytes &)> send,
                           std::function<void(const std::string &)> log)
    : m_opt(std::move(options)), m_send(std::move(send)), m_log(std::move(log))
{
    m_encrypt = [this](const Bytes &in, Bytes &out) { return m_tls.encrypt(in, out); };
    m_decrypt = [this](const Bytes &in, Bytes &out) { return m_tls.decrypt(in, out); };
}

void FakeHeadUnit::log(const std::string &msg)
{
    if (m_log)
        m_log(msg);
}

void FakeHeadUnit::fail(const std::string &why)
{
    if (m_stats.error.empty())
        m_stats.error = why;
    log("error: " + why);
}

void FakeHeadUnit::send(const Message &m)
{
    Bytes out;
    std::string err;
    if (!encodeFrames(m, m_encrypt, out, err)) {
        fail(err);
        return;
    }
    m_send(out);
}

bool FakeHeadUnit::start()
{
    std::string err;
    if (!m_tls.init(TlsEngine::Role::Client, m_opt.certPem, m_opt.keyPem, err)) {
        fail(err);
        return false;
    }
    Bytes version;
    putU16(version, 1);
    putU16(version, 1);
    send(Message(kControlChannel, ControlMsg::VersionRequest, false, false, version));
    return true;
}

void FakeHeadUnit::onBytes(const uint8_t *data, size_t size)
{
    std::string err;
    if (!m_reader.feed(data, size, m_decrypt, [this](Message &&m) { handle(std::move(m)); }, err))
        fail(err);
}

void FakeHeadUnit::handle(Message &&m)
{
    const uint16_t id = m.id();

    if (m.channel == kControlChannel) {
        switch (id) {
        case ControlMsg::VersionResponse: {
            if (m.bodySize() < 6 || getU16(m.body() + 4) != 0) {
                fail("phone reported a version mismatch");
                return;
            }
            m_stats.versionAgreed = true;
            Bytes out;
            std::string err;
            if (!m_tls.handshake(Bytes(), out, err)) {
                fail(err);
                return;
            }
            send(Message(kControlChannel, ControlMsg::SslHandshake, false, false, out));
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
                send(Message(kControlChannel, ControlMsg::SslHandshake, false, false, out));
            if (m_tls.established() && !m_stats.tlsEstablished) {
                m_stats.tlsEstablished = true;
                m_stats.phoneFingerprint = m_tls.peerFingerprint();
                log("TLS ready; phone certificate " + m_stats.phoneFingerprint);
                PbWriter auth;
                auth.int64(1, m_opt.rejectPhoneCertificate ? 1 : 0);
                send(Message(kControlChannel, ControlMsg::AuthComplete, false, false, auth.data()));
            }
            break;
        }
        case ControlMsg::ServiceDiscoveryRequest: {
            m_stats.discoveryRequested = true;
            PbReader r(m.body(), m.bodySize());
            PbField f;
            while (r.next(f))
                if (f.number == 4)
                    m_stats.phoneName = f.asString();
            log("phone \"" + m_stats.phoneName + "\" asked for services");

            ServiceDiscovery sd;
            ChannelInfo input;
            input.id = kInputChannel;
            input.kind = ChannelInfo::Kind::Input;
            input.touchWidth = 800;
            input.touchHeight = 480;
            ChannelInfo sensor;
            sensor.id = kSensorChannel;
            sensor.kind = ChannelInfo::Kind::Sensor;
            ChannelInfo video;
            video.id = kVideoChannel;
            video.kind = ChannelInfo::Kind::AvOutput;
            video.streamType = kStreamVideo;
            VideoConfig vc;
            vc.resolution = m_opt.resolution;
            vc.fps = kFps30;
            vc.dpi = 140;
            video.videoConfigs.push_back(vc);
            if (m_opt.waitsForPhoneBluetooth)
                sensor.sensorTypes = {1, 7, 8, 10, 13}; // location, parking brake, gear, night, driving status
            sd.channels = {input, sensor, video};
            if (m_opt.waitsForPhoneBluetooth) {
                ChannelInfo bt;
                bt.id = kBluetoothChannel;
                bt.kind = ChannelInfo::Kind::Bluetooth;
                bt.carBluetoothAddress = kCarBluetooth;
                bt.pairingMethods = {-1, 2};
                ChannelInfo phoneStatus;
                phoneStatus.id = kPhoneStatusChannel;
                phoneStatus.serviceField = 10;
                sd.channels.push_back(bt);
                sd.channels.push_back(phoneStatus);
                ChannelInfo browser, vendor; // offered, as the Honda does; the phone leaves them closed
                browser.id = kPhoneStatusChannel + 1;
                browser.serviceField = 11;
                vendor.id = kPhoneStatusChannel + 2;
                vendor.serviceField = 12;
                vendor.kind = ChannelInfo::Kind::Vendor;
                sd.channels.push_back(browser);
                sd.channels.push_back(vendor);
            }
            if (m_opt.offersAudio) {
                ChannelInfo speech; // cars have more than one; the phone must find the right one
                speech.id = kSpeechChannel;
                speech.kind = ChannelInfo::Kind::AvOutput;
                speech.streamType = kStreamAudio;
                speech.audioType = kAudioSpeech;
                speech.audioConfigs = {{16000, 16, 1}};
                ChannelInfo audio = speech;
                audio.id = kAudioChannel;
                audio.audioType = kAudioMedia;
                audio.audioConfigs = {{48000, 16, 2}};
                sd.channels.push_back(speech);
                sd.channels.push_back(audio);
            }
            if (m_opt.offersMicrophone) {
                ChannelInfo mic;
                mic.id = kMicrophoneChannel;
                mic.kind = ChannelInfo::Kind::AvInput;
                mic.streamType = kStreamAudio;
                mic.audioConfigs = {{16000, 16, 1}};
                sd.channels.push_back(mic);
            }
            sd.headUnitName = "Coachman Test Head Unit";
            sd.carModel = "Test Car";
            sd.carYear = "2026";
            sd.manufacturer = "Coachman";
            sd.model = "fakehu";
            sd.swVersion = "1.0";
            send(Message(kControlChannel, ControlMsg::ServiceDiscoveryResponse, false, true, encodeServiceDiscovery(sd)));
            break;
        }
        case ControlMsg::AudioFocusRequest: {
            const int type = int(readVarintField(m.body(), m.bodySize(), 1, 0));
            m_stats.focusRequests.push_back(type);
            if (m_opt.answersFocus)
                setAudioFocus(type == AudioFocus::Release ? AudioFocus::StateLoss : AudioFocus::StateGain, false);
            break;
        }
        case ControlMsg::VoiceSessionRequest:
            m_stats.voiceSessions.push_back(int(readVarintField(m.body(), m.bodySize(), 1, 0)));
            break;
        case ControlMsg::PingRequest:
            ++m_stats.phonePings;
            send(Message(kControlChannel, ControlMsg::PingResponse, false, true, Bytes(m.body(), m.body() + m.bodySize())));
            break;
        case ControlMsg::PingResponse:
            ++m_stats.pingResponses;
            break;
        case ControlMsg::ShutdownRequest:
            m_stats.shutdown = true;
            send(Message(kControlChannel, ControlMsg::ShutdownResponse, false, true));
            break;
        case ControlMsg::ShutdownResponse:
            m_stats.shutdown = true;
            break;
        default:
            log("fakehu: unhandled control message " + std::to_string(id));
            break;
        }
        return;
    }

    if (m.control && id == ControlMsg::ChannelOpenRequest) {
        if (m.channel == kPhoneStatusChannel && !m_opt.answersPhoneStatusOpen)
            return;
        const bool refused = (m.channel == kAudioChannel || m.channel == kSpeechChannel) && m_opt.refusesAudio;
        if (!refused)
            ++m_stats.channelsOpened;
        PbWriter resp;
        resp.int64(1, refused ? -1 : 0);
        send(Message(m.channel, ControlMsg::ChannelOpenResponse, true, true, resp.data()));
        return;
    }

    if (m.channel == kVideoChannel) {
        switch (id) {
        case AvMsg::SetupRequest: {
            if (readVarintField(m.body(), m.bodySize(), 1, 0) != AvMsg::kCodecH264) {
                fail("phone set up video with a codec that is not H.264");
                return;
            }
            PbWriter resp;
            resp.int64(1, m_opt.saysWait ? 1 : 2).uint(2, m_opt.maxUnacked).uint(3, 0);
            send(Message(kVideoChannel, AvMsg::SetupResponse, false, true, resp.data()));
            m_videoSetUp = true;
            if (!m_opt.saysWait && m_opt.grantsVideoFocus && (!m_opt.waitsForPhoneBluetooth || !m_stats.phoneBluetooth.empty()))
                setFocus(true);
            break;
        }
        case AvMsg::VideoFocusRequest:
            break; // granted already after setup, like OpenAuto does (or never, see grantsVideoFocus)
        case AvMsg::StartIndication:
            m_stats.videoStarted = true;
            break;
        case AvMsg::StopIndication:
            m_stats.videoStarted = false;
            break;
        case AvMsg::Media:
        case AvMsg::MediaWithTimestamp: {
            if (id == AvMsg::Media)
                ++m_stats.codecConfigs;
            else
                ++m_stats.frames;
            m_stats.videoBytes += m.bodySize();
            const size_t skip = id == AvMsg::MediaWithTimestamp ? 8 : 0;
            if (m_videoSink && m.bodySize() > skip)
                m_videoSink(m.body() + skip, m.bodySize() - skip);
            PbWriter ack;
            ack.int64(1, 0).uint(2, 1);
            send(Message(kVideoChannel, AvMsg::MediaAck, false, true, ack.data()));
            break;
        }
        default:
            log("fakehu: unhandled video message " + std::to_string(id));
            break;
        }
        return;
    }

    if (m.channel == kAudioChannel || m.channel == kSpeechChannel) {
        const bool speech = m.channel == kSpeechChannel;
        bool &started = speech ? m_stats.speechStarted : m_stats.audioStarted;
        switch (id) {
        case AvMsg::SetupRequest: {
            if (readVarintField(m.body(), m.bodySize(), 1, 0) != AvMsg::kCodecPcm)
                fail("phone set up sound with a codec that is not PCM");
            PbWriter resp;
            resp.int64(1, 2).uint(2, m_opt.maxUnacked).uint(3, 0);
            send(Message(m.channel, AvMsg::SetupResponse, false, true, resp.data()));
            break;
        }
        case AvMsg::StartIndication:
            if (started)
                fail("phone started sound twice");
            started = true;
            ++(speech ? m_stats.speechStarts : m_stats.audioStarts);
            log(speech ? "speech starts" : "music starts");
            break;
        case AvMsg::StopIndication:
            started = false;
            log(speech ? "speech stops" : "music stops");
            break;
        case AvMsg::MediaWithTimestamp:
            if (!started)
                fail("phone sent sound without starting it");
            if (!speech)
                ++m_stats.audioMessages;
            if (m.bodySize() > 8) {
                (speech ? m_stats.speechBytes : m_stats.audioBytes) += m.bodySize() - 8;
                const auto &sink = speech ? m_speechSink : m_audioSink;
                if (sink)
                    sink(m.body() + 8, m.bodySize() - 8);
            }
            if (m_opt.acksAudio) {
                PbWriter ack;
                ack.int64(1, 0).uint(2, 1);
                send(Message(m.channel, AvMsg::MediaAck, false, true, ack.data()));
            }
            break;
        default:
            log("fakehu: unhandled sound message " + std::to_string(id));
            break;
        }
        return;
    }

    if (m.channel == kMicrophoneChannel) {
        switch (id) {
        case AvMsg::SetupRequest: {
            if (readVarintField(m.body(), m.bodySize(), 1, 0) != AvMsg::kCodecPcm)
                fail("phone set up the microphone with a codec that is not PCM");
            PbWriter resp;
            resp.int64(1, 2).uint(2, 1);
            if (m_opt.answersMicrophoneSetup)
                send(Message(m.channel, AvMsg::SetupResponse, false, true, resp.data()));
            break;
        }
        case AvMsg::InputOpenRequest: {
            const bool open = readVarintField(m.body(), m.bodySize(), 1, 0) != 0;
            m_stats.microphoneOpen = open && !m_opt.refusesMicrophone;
            m_stats.microphoneOpens += open;
            PbWriter resp;
            resp.int64(1, open && m_opt.refusesMicrophone ? -1 : 0).int64(2, 7);
            send(Message(m.channel, AvMsg::InputOpenResponse, false, true, resp.data()));
            break;
        }
        case AvMsg::MediaAck:
            if (readVarintField(m.body(), m.bodySize(), 1, 0) != 7)
                fail("phone acknowledged another microphone session");
            ++m_stats.microphoneAcks;
            break;
        default:
            log("fakehu: unhandled microphone message " + std::to_string(id));
            break;
        }
        return;
    }

    if (m.channel == kSensorChannel && id == SensorMsg::Request) {
        const int type = int(readVarintField(m.body(), m.bodySize(), 1, 0));
        m_stats.sensorRequests.push_back(type);
        if (!m_opt.answersSensors)
            return;
        PbWriter resp;
        resp.int64(1, 0);
        send(Message(kSensorChannel, SensorMsg::Response, false, true, resp.data()));
        if (type == SensorMsg::kDrivingStatus) {
            PbWriter status, batch;
            status.uint(1, 0); // unrestricted
            batch.message(13, status);
            send(Message(kSensorChannel, SensorMsg::Batch, false, true, batch.data()));
        }
        return;
    }

    if (m.channel == kBluetoothChannel && id == BluetoothMsg::PairingRequest) {
        PbReader r(m.body(), m.bodySize());
        PbField f;
        while (r.next(f)) {
            if (f.number == 1)
                m_stats.phoneBluetooth = f.asString();
            else if (f.number == 2)
                m_stats.pairingMethod = int(int64_t(f.varint));
        }
        log("phone says it is " + m_stats.phoneBluetooth);
        PbWriter resp;
        resp.int64(1, 0).boolean(2, true);
        send(Message(kBluetoothChannel, BluetoothMsg::PairingResponse, false, true, resp.data()));
        // Now the car knows which phone this is, it shows it (the Honda's behaviour).
        if (m_opt.waitsForPhoneBluetooth && m_videoSetUp && m_opt.grantsVideoFocus && !m_opt.saysWait)
            setFocus(true);
        return;
    }

    if (m.channel == kPhoneStatusChannel)
        return;

    if (m.channel == kInputChannel && id == InputMsg::BindingRequest) {
        m_stats.bindingRequested = true;
        PbWriter resp;
        resp.int64(1, 0);
        send(Message(kInputChannel, InputMsg::BindingResponse, false, true, resp.data()));
        return;
    }

    log("fakehu: unhandled message " + std::to_string(id) + " on channel " + std::to_string(m.channel));
}

void FakeHeadUnit::sendPing(int64_t timestamp)
{
    PbWriter ping;
    ping.int64(1, timestamp);
    send(Message(kControlChannel, ControlMsg::PingRequest, false, false, ping.data()));
}

void FakeHeadUnit::sendControlNotice(uint16_t id)
{
    send(Message(kControlChannel, id, false, false));
}

void FakeHeadUnit::sendTouch(uint32_t x, uint32_t y, TouchEvent::Action action)
{
    TouchEvent ev;
    ev.timestamp = 1;
    ev.action = action;
    ev.points.push_back({x, y, 0});
    send(Message(kInputChannel, InputMsg::InputEvent, false, true, encodeTouchInputEvent(ev)));
}

void FakeHeadUnit::sendKey(uint32_t code, bool down)
{
    KeyEvent ev;
    ev.code = code;
    ev.down = down;
    send(Message(kInputChannel, InputMsg::InputEvent, false, true, encodeKeyInputEvent(ev)));
}

void FakeHeadUnit::setFocus(bool focused)
{
    PbWriter ind;
    ind.uint(1, focused ? 1 : 2).boolean(2, false);
    send(Message(kVideoChannel, AvMsg::VideoFocusIndication, false, true, ind.data()));
}

void FakeHeadUnit::setAudioFocus(int state, bool unsolicited)
{
    PbWriter ind;
    ind.uint(1, uint64_t(state)).boolean(2, unsolicited);
    send(Message(kControlChannel, ControlMsg::AudioFocusResponse, false, true, ind.data()));
}

void FakeHeadUnit::sendAudioUnderflow()
{
    send(Message(kAudioChannel, AvMsg::AudioUnderflow, false, true));
}

void FakeHeadUnit::sendMicrophone(const Bytes &samples)
{
    Bytes body(8, 0); // the time
    body.insert(body.end(), samples.begin(), samples.end());
    send(Message(kMicrophoneChannel, AvMsg::MediaWithTimestamp, false, true, body));
}

void FakeHeadUnit::requestShutdown()
{
    PbWriter req;
    req.uint(1, 1);
    send(Message(kControlChannel, ControlMsg::ShutdownRequest, false, true, req.data()));
}

} // namespace coachman
