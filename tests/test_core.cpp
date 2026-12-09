// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host-side tests for the protocol core. Run: ctest, or ./coachman-tests
#include "FakeHeadUnit.h"

#include "coachman/Frame.h"
#include "coachman/H264.h"
#include "coachman/Ids.h"
#include "coachman/PhoneSession.h"
#include "coachman/Protobuf.h"
#include "coachman/Tls.h"
#include "coachman/WirelessBootstrap.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

using namespace coachman;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        ++g_checks;                                                                        \
        if (!(cond)) {                                                                     \
            ++g_failures;                                                                  \
            std::fprintf(stderr, "  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                                  \
    } while (0)

struct TestCase
{
    const char *name;
    std::function<void()> fn;
};

std::vector<TestCase> &registry()
{
    static std::vector<TestCase> tests;
    return tests;
}

struct Register
{
    Register(const char *name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

#define TEST(name)                                       \
    static void name();                                  \
    static Register reg_##name(#name, name);             \
    static void name()

struct Certs
{
    std::string phoneCert, phoneKey, huCert, huKey;
};

const Certs &certs()
{
    static Certs c = [] {
        Certs out;
        std::string err;
        if (!generateSelfSignedCertificate("Coachman phone", out.phoneCert, out.phoneKey, err)
            || !generateSelfSignedCertificate("Test head unit", out.huCert, out.huKey, err)) {
            std::fprintf(stderr, "certificate generation failed: %s\n", err.c_str());
            std::exit(2);
        }
        return out;
    }();
    return c;
}

// Connects a PhoneSession and a FakeHeadUnit through in-memory pipes.
struct Loopback
{
    Bytes toPhone, toHu;
    size_t chunk; // deliver at most this many bytes per read, to test partial reads

    explicit Loopback(size_t chunkSize = 1 << 20) : chunk(chunkSize) {}

    template <typename Phone, typename Hu>
    void pump(Phone &phone, Hu &hu, int maxRounds = 100000)
    {
        for (int i = 0; i < maxRounds && (!toPhone.empty() || !toHu.empty()); ++i) {
            if (!toHu.empty()) {
                const size_t n = std::min(chunk, toHu.size());
                Bytes part(toHu.begin(), toHu.begin() + long(n));
                toHu.erase(toHu.begin(), toHu.begin() + long(n));
                hu.onBytes(part.data(), part.size());
            }
            if (!toPhone.empty()) {
                const size_t n = std::min(chunk, toPhone.size());
                Bytes part(toPhone.begin(), toPhone.begin() + long(n));
                toPhone.erase(toPhone.begin(), toPhone.begin() + long(n));
                phone.onBytes(part.data(), part.size());
            }
        }
    }
};

struct Rig
{
    Loopback link;
    std::vector<std::string> phoneLog, huLog;
    std::vector<TouchEvent> touches;
    bool focused = false;
    VideoConfig configured;
    std::string failure;
    PhoneSession phone;
    FakeHeadUnit hu;

    explicit Rig(size_t chunk = 1 << 20, bool reject = false)
        : link(chunk),
          phone(PhoneSession::Config{certs().phoneCert, certs().phoneKey, "Test Callback", "Sailfish OS"},
                PhoneSession::Callbacks{
                    [this](const Bytes &b) { link.toHu.insert(link.toHu.end(), b.begin(), b.end()); },
                    [this](const std::string &s) { phoneLog.push_back(s); },
                    nullptr,
                    [this](const VideoConfig &vc) { configured = vc; },
                    [this](bool f) { focused = f; },
                    [this](const TouchEvent &ev) { touches.push_back(ev); },
                    [this](const std::string &why) { failure = why; },
                }),
          hu(FakeHeadUnit::Options{certs().huCert, certs().huKey, reject, 2, kRes720p},
             [this](const Bytes &b) { link.toPhone.insert(link.toPhone.end(), b.begin(), b.end()); },
             [this](const std::string &s) { huLog.push_back(s); })
    {
    }

    void connect()
    {
        CHECK(phone.start());
        CHECK(hu.start());
        link.pump(phone, hu);
    }

    void dumpLogs() const
    {
        for (const auto &l : phoneLog)
            std::fprintf(stderr, "    phone: %s\n", l.c_str());
        for (const auto &l : huLog)
            std::fprintf(stderr, "    hu:    %s\n", l.c_str());
    }
};

} // namespace

TEST(protobuf_round_trip)
{
    PbWriter nested;
    nested.uint(1, 300).string(2, "hi");
    PbWriter w;
    w.uint(1, 1).int64(2, -3).boolean(3, true).message(4, nested).uint(5, 0xffffffffull);

    PbReader r(w.data().data(), w.data().size());
    PbField f;
    int seen = 0;
    while (r.next(f)) {
        ++seen;
        if (f.number == 1) CHECK(f.varint == 1);
        if (f.number == 2) CHECK(f.asInt() == -3);
        if (f.number == 3) CHECK(f.varint == 1);
        if (f.number == 5) CHECK(f.varint == 0xffffffffull);
        if (f.number == 4) {
            PbReader nr(f.data, f.size);
            PbField nf;
            CHECK(nr.next(nf) && nf.number == 1 && nf.varint == 300);
            CHECK(nr.next(nf) && nf.number == 2 && nf.asString() == "hi");
        }
    }
    CHECK(seen == 5);
    CHECK(!r.error());
    // a negative int32 takes the full 10 bytes, as protobuf requires
    PbWriter neg;
    neg.int64(1, -1);
    CHECK(neg.data().size() == 11);
}

TEST(protobuf_rejects_truncated_input)
{
    const uint8_t bad[] = {0x12, 0x05, 'a', 'b'}; // field 2, length 5, only 2 bytes
    PbReader r(bad, sizeof bad);
    PbField f;
    CHECK(!r.next(f));
    CHECK(r.error());
}

TEST(frame_header_layout_matches_aasdk)
{
    // The first thing a head unit sends: VERSION_REQUEST 1.1 = a 10-byte frame.
    Bytes body;
    putU16(body, 1);
    putU16(body, 1);
    Bytes out;
    std::string err;
    CHECK(encodeFrames(Message(0, ControlMsg::VersionRequest, false, false, body), nullptr, out, err));
    const Bytes expected = {0x00, 0x03, 0x00, 0x06, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01};
    CHECK(out == expected);

    // channel-control frame on channel 3: CONTROL flag set
    out.clear();
    CHECK(encodeFrames(Message(3, ControlMsg::ChannelOpenRequest, true, false), nullptr, out, err));
    CHECK(out.size() == 6 && out[0] == 3 && out[1] == (FrameFlag::Bulk | FrameFlag::Control));
}

TEST(frames_split_and_reassemble)
{
    Bytes big(40000);
    for (size_t i = 0; i < big.size(); ++i)
        big[i] = uint8_t(i * 7);
    Message m(5, AvMsg::MediaWithTimestamp, false, false, big);

    Bytes wire;
    std::string err;
    CHECK(encodeFrames(m, nullptr, wire, err));
    // 40002 bytes of payload -> 0x4000 + 0x4000 + rest: FIRST(8) + MIDDLE(4) + LAST(4) headers
    CHECK(wire.size() == 40002 + 8 + 4 + 4);
    CHECK(wire[1] == FrameFlag::First);

    FrameReader reader;
    std::vector<Message> got;
    // deliver in awkward pieces
    for (size_t pos = 0; pos < wire.size(); pos += 777) {
        const size_t n = std::min<size_t>(777, wire.size() - pos);
        CHECK(reader.feed(wire.data() + pos, n, nullptr, [&](Message &&x) { got.push_back(std::move(x)); }, err));
    }
    CHECK(got.size() == 1);
    if (!got.empty()) {
        CHECK(got[0].channel == 5);
        CHECK(got[0].payload == m.payload);
    }
}

TEST(tls_handshake_and_records)
{
    TlsEngine server, client;
    std::string err;
    CHECK(server.init(TlsEngine::Role::Server, certs().phoneCert, certs().phoneKey, err));
    CHECK(client.init(TlsEngine::Role::Client, certs().huCert, certs().huKey, err));

    Bytes c2s, s2c;
    CHECK(client.handshake(Bytes(), c2s, err));
    for (int i = 0; i < 10 && !(server.established() && client.established()); ++i) {
        s2c.clear();
        CHECK(server.handshake(c2s, s2c, err));
        c2s.clear();
        if (!s2c.empty())
            CHECK(client.handshake(s2c, c2s, err));
    }
    CHECK(server.established());
    CHECK(client.established());
    CHECK(!server.peerFingerprint().empty());
    CHECK(server.peerSubject().find("Test head unit") != std::string::npos);

    Bytes plain(5000, 0x42), cipher, back;
    CHECK(client.encrypt(plain, cipher));
    CHECK(cipher.size() > plain.size());
    CHECK(server.decrypt(cipher, back));
    CHECK(back == plain);
}

TEST(tls_rejects_mismatched_key)
{
    TlsEngine e;
    std::string err;
    CHECK(!e.init(TlsEngine::Role::Server, certs().phoneCert, certs().huKey, err));
    CHECK(!err.empty());
}

TEST(h264_split_access_unit)
{
    const Bytes au = {0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1f, // SPS
                      0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80, // PPS
                      0, 0, 1, 0x65, 0x88, 0x84, 0x00};   // IDR slice, 3-byte start code
    const auto nals = findNalUnits(au.data(), au.size());
    CHECK(nals.size() == 3);
    if (nals.size() == 3) {
        CHECK(nals[0].type == 7 && nals[1].type == 8 && nals[2].type == 5);
        CHECK(nals[2].size == 7);
    }
    const SplitAccessUnit s = splitAccessUnit(au.data(), au.size());
    CHECK(s.keyframe);
    CHECK(s.codecConfig.size() == 16);
    CHECK(s.picture.size() == 7);
}

TEST(wireless_bootstrap_flow)
{
    Bytes sent;
    WifiDetails got;
    bool ready = false;
    WirelessBootstrap bs({[&](const Bytes &b) { sent.insert(sent.end(), b.begin(), b.end()); }, nullptr,
                          [&](const WifiDetails &d) { got = d; ready = true; }, nullptr});

    PbWriter start;
    start.string(1, "192.168.42.1").int64(2, 5288);
    Bytes in = WirelessBootstrap::encode(WifiMsg::StartRequest, start.data());
    bs.onBytes(in.data(), 3); // split read
    bs.onBytes(in.data() + 3, in.size() - 3);

    // phone answers with an empty WifiInfoRequest
    CHECK(sent == WirelessBootstrap::encode(WifiMsg::InfoRequest, Bytes()));
    CHECK(!ready);

    PbWriter info;
    info.string(1, "MyCar-1234").string(2, "hunter22").string(3, "aa:bb:cc:dd:ee:ff").uint(4, 8).uint(5, 0);
    in = WirelessBootstrap::encode(WifiMsg::InfoResponse, info.data());
    bs.onBytes(in.data(), in.size());
    CHECK(ready);
    CHECK(got.ssid == "MyCar-1234" && got.key == "hunter22" && got.securityMode == 8);
    CHECK(got.headUnitIp == "192.168.42.1" && got.headUnitPort == 5288);

    sent.clear();
    bs.reportWifiResult(0, "192.168.42.17");
    // two messages: StartResponse (7) then ConnectStatus (6)
    CHECK(sent.size() > 8);
    CHECK(getU16(sent.data() + 2) == WifiMsg::StartResponse);
    const size_t first = 4 + getU16(sent.data());
    CHECK(getU16(sent.data() + first + 2) == WifiMsg::ConnectStatus);
}

TEST(service_discovery_round_trip)
{
    ServiceDiscovery sd;
    ChannelInfo v;
    v.id = 3;
    v.kind = ChannelInfo::Kind::AvOutput;
    v.streamType = kStreamVideo;
    VideoConfig vc;
    vc.resolution = kRes720p;
    vc.marginWidth = 256;
    v.videoConfigs = {vc};
    ChannelInfo in;
    in.id = 1;
    in.kind = ChannelInfo::Kind::Input;
    in.touchWidth = 1280;
    in.touchHeight = 720;
    in.keycodes = {3, 4, 84};
    sd.channels = {in, v};
    sd.carModel = "Trailblazer";
    sd.carYear = "2023";

    const Bytes wire = encodeServiceDiscovery(sd);
    ServiceDiscovery back;
    CHECK(parseServiceDiscovery(wire.data(), wire.size(), back));
    CHECK(back.channels.size() == 2);
    CHECK(back.videoChannel() && back.videoChannel()->id == 3);
    CHECK(back.videoChannel() && back.videoChannel()->videoConfigs.size() == 1
          && back.videoChannel()->videoConfigs[0].width() == 1280
          && back.videoChannel()->videoConfigs[0].marginWidth == 256);
    CHECK(back.inputChannel() && back.inputChannel()->touchWidth == 1280
          && back.inputChannel()->keycodes.size() == 3);
    CHECK(back.carModel == "Trailblazer" && back.carYear == "2023");
}

static void runFullSession(size_t chunk)
{
    Rig rig(chunk);
    rig.connect();

    CHECK(rig.failure.empty());
    CHECK(rig.hu.stats().error.empty());
    CHECK(rig.hu.stats().versionAgreed);
    CHECK(rig.hu.stats().tlsEstablished);
    CHECK(rig.hu.stats().phoneName == "Test Callback");
    CHECK(rig.hu.stats().channelsOpened == 2); // video + input
    CHECK(rig.hu.stats().bindingRequested);
    CHECK(rig.hu.stats().videoStarted);
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    CHECK(rig.focused);
    CHECK(rig.configured.width() == 1280 && rig.configured.height() == 720);
    CHECK(rig.phone.headUnitSubject().find("Test head unit") != std::string::npos);

    // codec config + frames, respecting the head unit's window of 2 unacked frames
    CHECK(rig.phone.sendCodecConfig({0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3}));
    CHECK(rig.phone.sendVideoFrame(1000, Bytes(100, 0x11)));
    CHECK(!rig.phone.canSendVideo()); // window full until acks arrive
    CHECK(!rig.phone.sendVideoFrame(2000, Bytes(100, 0x22)));
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.phone.unackedFrames() == 0);
    CHECK(rig.phone.sendVideoFrame(33000, Bytes(50000, 0x33))); // multi-frame message
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().codecConfigs == 1);
    CHECK(rig.hu.stats().frames == 2);
    CHECK(rig.hu.stats().videoBytes == 13 + 108 + 50008);

    rig.hu.sendPing(12345);
    rig.hu.sendTouch(400, 240, TouchEvent::Action::Press);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().pingResponses == 1);
    CHECK(rig.touches.size() == 1);
    if (!rig.touches.empty())
        CHECK(rig.touches[0].points.size() == 1 && rig.touches[0].points[0].x == 400 && rig.touches[0].points[0].y == 240);

    rig.hu.setFocus(false);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(!rig.focused);
    CHECK(!rig.phone.canSendVideo());

    rig.phone.requestShutdown();
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().shutdown);
    CHECK(rig.phone.state() == PhoneSession::State::Closed);

    if (g_failures)
        rig.dumpLogs();
}

TEST(full_session_with_fake_head_unit)
{
    runFullSession(1 << 20);
}

TEST(full_session_with_tiny_reads)
{
    runFullSession(7);
}

TEST(head_unit_rejects_certificate)
{
    Rig rig(1 << 20, true);
    rig.connect();
    CHECK(rig.phone.state() == PhoneSession::State::Failed);
    CHECK(rig.failure.find("rejected the phone certificate") != std::string::npos);
    CHECK(!rig.hu.stats().discoveryRequested);
}

TEST(phone_requires_certificate)
{
    PhoneSession::Config cfg; // no cert
    std::string failure;
    PhoneSession::Callbacks cb;
    cb.send = [](const Bytes &) {};
    cb.failed = [&](const std::string &w) { failure = w; };
    PhoneSession phone(cfg, cb);
    CHECK(!phone.start());
    CHECK(phone.state() == PhoneSession::State::Failed);
    CHECK(!failure.empty());
}

int main()
{
    for (const auto &t : registry()) {
        const int before = g_failures;
        t.fn();
        std::printf("%s %s\n", g_failures == before ? "ok  " : "FAIL", t.name);
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
