// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host-side tests for the protocol core. Run: ctest, or ./coachman-tests
#include "FakeHeadUnit.h"
#include "Relay.h"

#include "coachman/Aoa.h"

#include "coachman/Frame.h"
#include "coachman/H264.h"
#include "coachman/Ids.h"
#include "coachman/PhoneSession.h"
#include "coachman/Protobuf.h"
#include "coachman/Tls.h"
#include "coachman/WirelessBootstrap.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <thread>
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

TEST(tls_loads_certificate_chain)
{
    // A leaf followed by another certificate, as a chain PEM would carry it.
    const std::string chain = certs().phoneCert + certs().huCert;
    TlsEngine server, client;
    std::string err;
    CHECK(server.init(TlsEngine::Role::Server, chain, certs().phoneKey, err));
    CHECK(client.init(TlsEngine::Role::Client, certs().huCert, certs().huKey, err));

    // A combined PEM (chain + key in one blob) works for both arguments.
    const std::string combined = chain + certs().phoneKey;
    TlsEngine both;
    CHECK(both.init(TlsEngine::Role::Server, combined, combined, err));

    // A corrupt second certificate is reported, not silently ignored.
    std::string broken = certs().phoneCert + certs().huCert;
    const size_t mid = certs().phoneCert.size() + certs().huCert.size() / 2;
    broken[mid] = broken[mid] == 'A' ? 'B' : 'A';
    broken.insert(mid, "!!");
    TlsEngine bad;
    err.clear();
    CHECK(!bad.init(TlsEngine::Role::Server, broken, certs().phoneKey, err));
    CHECK(!err.empty());
}

TEST(certificate_pair_validation)
{
    std::time_t notAfter = 0;
    std::string err;
    CHECK(validateCertificatePair(certs().phoneCert, certs().phoneKey, notAfter, err));
    CHECK(notAfter > std::time(nullptr));

    const std::string combined = certs().phoneCert + certs().phoneKey;
    CHECK(validateCertificatePair(combined, combined, notAfter, err));

    err.clear();
    CHECK(!validateCertificatePair(certs().phoneCert, certs().huKey, notAfter, err));
    CHECK(err.find("do not match") != std::string::npos);

    err.clear();
    CHECK(!validateCertificatePair("not a pem", certs().phoneKey, notAfter, err));
    CHECK(!err.empty());

    err.clear();
    CHECK(!validateCertificatePair(certs().phoneCert, "", notAfter, err));
    CHECK(!err.empty());
}

TEST(certificate_files_load_from_disk)
{
    char dir[] = "/tmp/coachman-certs-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    const std::string certPath = std::string(dir) + "/cert.pem";
    const std::string keyPath = std::string(dir) + "/key.pem";
    const std::string emptyPath = std::string(dir) + "/empty.pem";
    auto write = [](const std::string &path, const std::string &data) {
        FILE *f = std::fopen(path.c_str(), "wb");
        if (!f)
            return false;
        const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        return std::fclose(f) == 0 && ok;
    };
    CHECK(write(certPath, certs().phoneCert));
    CHECK(write(keyPath, certs().phoneKey));
    CHECK(write(emptyPath, ""));

    std::string certPem, keyPem, err;
    CHECK(loadCertificateFiles(certPath, keyPath, certPem, keyPem, err));
    CHECK(certPem == certs().phoneCert);
    CHECK(keyPem == certs().phoneKey);

    err.clear();
    CHECK(!loadCertificateFiles(std::string(dir) + "/missing.pem", keyPath, certPem, keyPem, err));
    CHECK(err.find("could not open") != std::string::npos);

    err.clear();
    CHECK(!loadCertificateFiles(certPath, emptyPath, certPem, keyPem, err));
    CHECK(err.find("empty") != std::string::npos);

    ::unlink(certPath.c_str());
    ::unlink(keyPath.c_str());
    ::unlink(emptyPath.c_str());
    ::rmdir(dir);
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

TEST(aoa_requests_from_the_car)
{
    aoa::RequestHandler h;
    Bytes reply;

    aoa::ControlRequest getProtocol;
    getProtocol.requestType = 0xC0; // device-to-host, vendor, device
    getProtocol.request = aoa::kReqGetProtocol;
    getProtocol.length = 2;
    CHECK(h.onSetup(getProtocol, reply) == aoa::RequestHandler::Action::Reply);
    CHECK(reply == Bytes({2, 0})); // protocol 2, little-endian

    const char *strings[] = {"Android", "Android Auto", "Android Auto", "2.0.1", "https://x", "HU01"};
    for (int i = 0; i < aoa::StringCount; ++i) {
        aoa::ControlRequest s;
        s.requestType = 0x40;
        s.request = aoa::kReqSendString;
        s.index = uint16_t(i);
        s.length = uint16_t(std::strlen(strings[i]) + 1);
        CHECK(h.onSetup(s, reply) == aoa::RequestHandler::Action::ReadData);
        h.onData(s, reinterpret_cast<const uint8_t *>(strings[i]), s.length);
    }
    CHECK(h.string(aoa::Manufacturer) == "Android");
    CHECK(h.string(aoa::Model) == "Android Auto");
    CHECK(h.describe() == "Android / Android Auto / 2.0.1");
    CHECK(!h.startRequested());

    aoa::ControlRequest start;
    start.requestType = 0x40;
    start.request = aoa::kReqStart;
    CHECK(h.onSetup(start, reply) == aoa::RequestHandler::Action::Ack);
    CHECK(h.startRequested());

    aoa::ControlRequest standard; // e.g. GET_STATUS: not ours
    standard.requestType = 0x80;
    standard.request = 0;
    CHECK(h.onSetup(standard, reply) == aoa::RequestHandler::Action::Stall);
    aoa::ControlRequest badIndex = start;
    badIndex.request = aoa::kReqSendString;
    badIndex.index = 9;
    badIndex.length = 3;
    CHECK(h.onSetup(badIndex, reply) == aoa::RequestHandler::Action::Stall);
}

TEST(functionfs_descriptor_blobs)
{
    const Bytes d = aoa::functionFsDescriptors(true);
    auto le32 = [&](size_t at) { return uint32_t(d[at] | (d[at + 1] << 8) | (d[at + 2] << 16) | (uint32_t(d[at + 3]) << 24)); };
    CHECK(le32(0) == 3);           // FUNCTIONFS_DESCRIPTORS_MAGIC_V2
    CHECK(le32(4) == d.size());    // length
    CHECK(le32(8) == (1 | 2 | 4 | 64)); // FS, HS, SS, ALL_CTRL_RECIP
    CHECK(le32(12) == 3 && le32(16) == 3 && le32(20) == 5);
    // 3 x (9 + 7 + 7) + (9 + 7 + 6 + 7 + 6) after the 24-byte header
    CHECK(d.size() == 105); // 24-byte header + full speed 23 + high speed 23 + super speed 35
    // the descriptors themselves parse as one interface with bulk in/out
    aoa::BulkEndpoints eps;
    CHECK(aoa::findBulkEndpoints(d.data() + 24 + 23, 23, eps)); // the high-speed set
    CHECK(eps.in == 0x81 && eps.out == 0x02 && eps.maxPacket == 512);

    const Bytes noRecip = aoa::functionFsDescriptors(false);
    CHECK(noRecip.size() == d.size() && noRecip[8] == 7);

    const Bytes s = aoa::functionFsStrings("Android Accessory Interface");
    CHECK(s[0] == 2 && s[4] == s.size() && s[8] == 1 && s[12] == 1);
    CHECK(s[16] == 0x09 && s[17] == 0x04 && s.back() == 0);
}

TEST(usb_descriptor_parsing_picks_first_interface)
{
    // config header, interface 0 (bulk in 0x81, bulk out 0x01, interrupt 0x82), interface 1 (bulk 0x83/0x03)
    const Bytes cfg = {9, 2, 0, 0, 2, 1, 0, 0x80, 50,
                       9, 4, 0, 0, 3, 0xff, 0xff, 0, 0,
                       7, 5, 0x82, 3, 8, 0, 10,
                       7, 5, 0x81, 2, 0, 2, 0,
                       7, 5, 0x01, 2, 0, 2, 0,
                       9, 4, 1, 0, 2, 0xff, 0, 0, 0,
                       7, 5, 0x83, 2, 0, 2, 0,
                       7, 5, 0x03, 2, 0, 2, 0};
    aoa::BulkEndpoints eps;
    CHECK(aoa::findBulkEndpoints(cfg.data(), cfg.size(), eps));
    CHECK(eps.interfaceNumber == 0 && eps.in == 0x81 && eps.out == 0x01 && eps.maxPacket == 512);
    const Bytes none = {9, 2, 0, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 0, 0xff, 0, 0, 0};
    CHECK(!aoa::findBulkEndpoints(none.data(), none.size(), eps));
}

// The phone's USB helper relays bytes between the car (USB endpoints) and the app.
// Here socketpairs stand in for both, with a full Android Auto session through it.
TEST(usb_relay_carries_a_full_session)
{
    int car[2], app[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, car) == 0);
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, app) == 0);
    // car[0]: the "endpoints" seen by the relay; car[1]: the car. app[0]: relay side; app[1]: the app.
    std::vector<std::string> relayLog;
    std::mutex logLock;
    auto *relay = new Relay(car[0], car[0], app[0],
                            [&](const std::string &s) {
                                std::lock_guard<std::mutex> g(logLock);
                                relayLog.push_back(s);
                            },
                            512);
    relay->start();

    auto writeAllFd = [](int fd, const Bytes &b) {
        size_t off = 0;
        while (off < b.size()) {
            const ssize_t n = ::write(fd, b.data() + off, b.size() - off);
            if (n <= 0)
                return;
            off += size_t(n);
        }
    };
    PhoneSession::Callbacks pcb;
    bool focused = false;
    pcb.send = [&](const Bytes &b) { writeAllFd(app[1], b); };
    pcb.videoFocus = [&](bool f) { focused = f; };
    PhoneSession phone({certs().phoneCert, certs().phoneKey, "USB phone", "Sailfish OS"}, pcb);
    FakeHeadUnit hu({certs().huCert, certs().huKey, false, 4, kRes480p}, [&](const Bytes &b) { writeAllFd(car[1], b); });

    auto pump = [&](int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        uint8_t buf[65536];
        while (std::chrono::steady_clock::now() < until) {
            pollfd p[2] = {{car[1], POLLIN, 0}, {app[1], POLLIN, 0}};
            if (::poll(p, 2, 20) <= 0)
                continue;
            if (p[0].revents & POLLIN) {
                const ssize_t n = ::read(car[1], buf, sizeof buf);
                if (n > 0)
                    hu.onBytes(buf, size_t(n));
            }
            if (p[1].revents & POLLIN) {
                const ssize_t n = ::read(app[1], buf, sizeof buf);
                if (n > 0)
                    phone.onBytes(buf, size_t(n));
            }
        }
    };

    CHECK(phone.start());
    CHECK(hu.start());
    pump(1500);
    CHECK(phone.state() == PhoneSession::State::Streaming);
    CHECK(focused);
    CHECK(phone.sendCodecConfig(Bytes(511, 1))); // 2 + 511 + header: lengths near packet multiples
    CHECK(phone.sendVideoFrame(1, Bytes(1018, 2)));
    pump(300);
    CHECK(phone.sendVideoFrame(2, Bytes(40000, 3)));
    pump(500);
    CHECK(hu.stats().frames == 2);
    CHECK(hu.stats().codecConfigs == 1);
    CHECK(relay->bytesFromCar() > 0 && relay->bytesToCar() > 40000);

    ::shutdown(car[1], SHUT_RDWR); // the car is unplugged
    for (int i = 0; i < 100 && !relay->finished(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(relay->finished());
    delete relay; // joins both threads
    ::close(car[0]);
    ::close(car[1]);
    ::close(app[1]);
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
