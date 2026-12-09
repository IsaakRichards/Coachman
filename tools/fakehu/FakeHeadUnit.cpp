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
            sd.channels = {input, sensor, video};
            sd.headUnitName = "Coachman Test Head Unit";
            sd.carModel = "Test Car";
            sd.carYear = "2026";
            sd.manufacturer = "Coachman";
            sd.model = "fakehu";
            sd.swVersion = "1.0";
            send(Message(kControlChannel, ControlMsg::ServiceDiscoveryResponse, false, true, encodeServiceDiscovery(sd)));
            break;
        }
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
        ++m_stats.channelsOpened;
        PbWriter resp;
        resp.int64(1, 0);
        send(Message(m.channel, ControlMsg::ChannelOpenResponse, true, true, resp.data()));
        return;
    }

    if (m.channel == kVideoChannel) {
        switch (id) {
        case AvMsg::SetupRequest: {
            PbWriter resp;
            resp.int64(1, 2).uint(2, m_opt.maxUnacked).uint(3, 0);
            send(Message(kVideoChannel, AvMsg::SetupResponse, false, true, resp.data()));
            setFocus(true);
            break;
        }
        case AvMsg::VideoFocusRequest:
            break; // focus is already granted after setup, like OpenAuto does
        case AvMsg::StartIndication:
            m_stats.videoStarted = true;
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

void FakeHeadUnit::sendTouch(uint32_t x, uint32_t y, TouchEvent::Action action)
{
    TouchEvent ev;
    ev.timestamp = 1;
    ev.action = action;
    ev.points.push_back({x, y, 0});
    send(Message(kInputChannel, InputMsg::InputEvent, false, true, encodeTouchInputEvent(ev)));
}

void FakeHeadUnit::setFocus(bool focused)
{
    PbWriter ind;
    ind.uint(1, focused ? 1 : 2).boolean(2, false);
    send(Message(kVideoChannel, AvMsg::VideoFocusIndication, false, true, ind.data()));
}

void FakeHeadUnit::requestShutdown()
{
    PbWriter req;
    req.uint(1, 1);
    send(Message(kControlChannel, ControlMsg::ShutdownRequest, false, true, req.data()));
}

} // namespace coachman
