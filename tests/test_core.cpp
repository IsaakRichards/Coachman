// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host-side tests for the protocol core. Run: ctest, or ./coachman-tests
#include "AppRunner.h"
#include "MobileNet.h"
#include "FakeHeadUnit.h"
#include "Gadget.h"
#include "LinkWatch.h"
#include "Relay.h"

#include "coachman/Aoa.h"
#include "coachman/AudioStreamer.h"

#include "coachman/Frame.h"
#include "coachman/H264.h"
#include "coachman/Ids.h"
#include "coachman/PhoneSession.h"
#include "coachman/Protobuf.h"
#include "coachman/SpeechPlayer.h"
#include "coachman/VoiceRecorder.h"
#include "coachman/Tls.h"
#include "coachman/WirelessBootstrap.h"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sys/stat.h>
#include <sys/wait.h>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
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
    using Sound = PhoneSession::Sound;
    Loopback link;
    std::vector<std::string> phoneLog, huLog;
    std::vector<TouchEvent> touches;
    std::vector<KeyEvent> keys;
    bool focused = false;
    VideoConfig configured;
    std::string failure;
    std::vector<AudioConfig> audio; // one for each time the sound was ready
    std::unique_ptr<AudioStreamer> streamer;
    std::unique_ptr<SpeechPlayer> speech;
    int64_t now = 0;
    bool playing = false; // the music player
    int pauses = 0, resumes = 0;
    std::vector<bool> microphone; // the answers to opening it
    size_t heard = 0;             // bytes from it
    PhoneSession phone;
    FakeHeadUnit hu;

    explicit Rig(size_t chunk = 1 << 20, bool reject = false, bool wait = false,
                 const std::function<void(FakeHeadUnit::Options &)> &change = {}, const std::string &bluetooth = "")
        : link(chunk),
          phone(PhoneSession::Config{certs().phoneCert, certs().phoneKey, "Test Callback", "Sailfish OS", "test-id", bluetooth},
                PhoneSession::Callbacks{
                    [this](const Bytes &b) { link.toHu.insert(link.toHu.end(), b.begin(), b.end()); },
                    [this](const std::string &s) { phoneLog.push_back(s); },
                    nullptr,
                    [this](const VideoConfig &vc) { configured = vc; },
                    [this](bool f) { focused = f; },
                    [this](const TouchEvent &ev) { touches.push_back(ev); },
                    [this](const KeyEvent &ev) { keys.push_back(ev); },
                    [this](const std::string &why) { failure = why; },
                    [this](Sound sound, const AudioConfig &ac) { sound == Sound::Music ? onAudio(ac) : onSpeech(ac); },
                    [this](int state, bool unsolicited) {
                        if (!speech->onFocus(state, unsolicited, now))
                            streamer->onFocus(state, unsolicited, now);
                    },
                    [this](Sound) { streamer->onUnderflow(now); },
                    [this](bool open) { microphone.push_back(open); },
                    [this](const uint8_t *, size_t size) { heard += size; },
                }),
          hu(options(reject, wait, change),
             [this](const Bytes &b) { link.toPhone.insert(link.toPhone.end(), b.begin(), b.end()); },
             [this](const std::string &s) { huLog.push_back(s); })
    {
    }

    static FakeHeadUnit::Options options(bool reject, bool wait, const std::function<void(FakeHeadUnit::Options &)> &change)
    {
        FakeHeadUnit::Options opt{certs().huCert, certs().huKey, reject, 2, kRes720p, wait};
        if (change)
            change(opt);
        return opt;
    }

    void onAudio(const AudioConfig &ac)
    {
        audio.push_back(ac);
        AudioStreamer::Callbacks cb;
        cb.requestFocus = [this](int type) { phone.requestAudioFocus(type); };
        cb.start = [this] { phone.startAudio(Sound::Music); };
        cb.stop = [this] { phone.stopAudio(Sound::Music); };
        cb.hasRoom = [this](int64_t t) { return phone.audioHasRoom(Sound::Music, t); };
        cb.send = [this](uint64_t ts, const uint8_t *d, size_t n) { phone.sendAudio(Sound::Music, ts, d, n); };
        cb.pausePlayer = [this] {
            const bool was = playing;
            pauses += was;
            playing = false;
            return was;
        };
        cb.resumePlayer = [this] {
            ++resumes;
            playing = true;
        };
        cb.log = [this](const std::string &l) { phoneLog.push_back(l); };
        streamer.reset(new AudioStreamer(ac, cb));
    }

    void onSpeech(const AudioConfig &ac)
    {
        SpeechPlayer::Callbacks cb;
        cb.requestFocus = [this](int type) { phone.requestAudioFocus(type); };
        cb.musicPlays = [this] { return streamer && streamer->active(); };
        cb.duckMusic = [this](bool on) { streamer->setDucked(on); };
        cb.start = [this] { phone.startAudio(Sound::Speech); };
        cb.stop = [this] { phone.stopAudio(Sound::Speech); };
        cb.hasRoom = [this](int64_t t) { return phone.audioHasRoom(Sound::Speech, t); };
        cb.send = [this](uint64_t ts, const uint8_t *d, size_t n) { phone.sendAudio(Sound::Speech, ts, d, n); };
        cb.log = [this](const std::string &l) { phoneLog.push_back(l); };
        speech.reset(new SpeechPlayer(ac, cb));
    }

    // Time passes: what the phone plays arrives 20 ms at a time, silence while the player rests.
    void play(int ms)
    {
        for (int t = 0; t < ms; t += 20) {
            const Bytes pcm(48000 / 50 * 4, playing ? 0x11 : 0);
            now += 20000;
            streamer->feed(pcm.data(), pcm.size(), now);
            speech->tick(now);
            link.pump(phone, hu);
        }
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
    // 40002 bytes of payload -> two full frames + rest: FIRST(8) + MIDDLE(4) + LAST(4) headers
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

TEST(certificate_chain_ca_pin)
{
    auto sha256Hex = [](const std::string &pem) {
        BIO *b = BIO_new_mem_buf(pem.data(), int(pem.size()));
        X509 *x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int len = 0;
        X509_digest(x, EVP_sha256(), md, &len);
        X509_free(x);
        BIO_free(b);
        static const char d[] = "0123456789abcdef";
        std::string h;
        for (unsigned int i = 0; i < len; ++i) {
            h.push_back(d[md[i] >> 4]);
            h.push_back(d[md[i] & 0xf]);
        }
        return h;
    };

    std::string err;
    const std::string chain = certs().phoneCert + certs().huCert;

    // The pinned CA sits second in the chain and is found by its real digest.
    const std::string pin = sha256Hex(certs().huCert);
    CHECK(certificateChainHasCa(chain, pin, err));
    // The leaf's own digest is found too (the check scans every cert).
    CHECK(certificateChainHasCa(chain, sha256Hex(certs().phoneCert), err));

    // We pin lowercase hex; an uppercased copy must not match.
    std::string upper = pin;
    for (char &c : upper)
        c = char(std::toupper((unsigned char)c));
    err.clear();
    CHECK(!certificateChainHasCa(chain, upper, err));

    // A hash that is in no cert, and an empty PEM, both fail with a reason.
    err.clear();
    CHECK(!certificateChainHasCa(chain, std::string(64, '0'), err));
    CHECK(!err.empty());
    err.clear();
    CHECK(!certificateChainHasCa("", pin, err));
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

TEST(wireless_version_request_answered)
{
    Bytes sent;
    WirelessBootstrap bs({[&](const Bytes &b) { sent.insert(sent.end(), b.begin(), b.end()); },
                          nullptr, nullptr, nullptr});

    // Head unit opens with WifiVersionRequest {major:1, minor:0, channel_type:0, channels:[5220]},
    // exactly as a real Chevrolet does. It must be answered, not ignored.
    PbWriter req;
    req.int64(1, 1).int64(2, 0).int64(3, 0).int64(4, 5220);
    Bytes in = WirelessBootstrap::encode(WifiMsg::VersionRequest, req.data());
    bs.onBytes(in.data(), in.size());

    CHECK(sent.size() >= 4);
    CHECK(getU16(sent.data() + 2) == WifiMsg::VersionResponse);

    PbReader r(sent.data() + 4, getU16(sent.data()));
    PbField f;
    int major = -1, minor = -1, status = -1, chan = -1;
    bool haveId = false;
    while (r.next(f)) {
        if (f.number == 1) major = int(f.varint);
        else if (f.number == 2) minor = int(f.varint);
        else if (f.number == 4) status = int(f.varint);
        else if (f.number == 5) chan = int(f.varint);
        else if (f.number == 6) haveId = f.size > 0;
    }
    CHECK(!r.error());
    CHECK(major == 1 && minor == 0 && status == 0 && chan == 0); // its own version back
    CHECK(haveId);

    // Nothing more yet: the car gets 5 s to send its own WifiStartRequest, with a ping a second.
    CHECK(sent.size() == size_t(4 + getU16(sent.data())));
    auto ids = [&] {
        std::vector<int> out;
        for (size_t p = 0; p + 4 <= sent.size(); p += 4 + getU16(sent.data() + p))
            out.push_back(getU16(sent.data() + p + 2));
        sent.clear();
        return out;
    };
    const int ping = WifiMsg::PingRequest, ask = WifiMsg::StartRequest;
    sent.clear();
    for (int i = 0; i < 4; ++i)
        bs.tick(1000 * i);
    CHECK(ids() == std::vector<int>({ping, ping, ping, ping}));
    bs.tick(5000);
    CHECK(ids() == std::vector<int>({ping, ask}));

    // "Not started yet" is asked again two seconds later; "unsolicited message" is not.
    auto decline = [&](int status) {
        PbWriter no;
        no.int64(3, status);
        const Bytes b = WirelessBootstrap::encode(WifiMsg::StartResponse, no.data());
        bs.onBytes(b.data(), b.size());
        CHECK(sent.empty());
    };
    decline(-6);
    bs.tick(6000);
    bs.tick(7000);
    CHECK(ids() == std::vector<int>({ping, ping, ask}));
    decline(1);
    for (int i = 0; i < 5; ++i)
        bs.tick(8000);
    CHECK(ids() == std::vector<int>(5, ping));

    // The head unit answers with a WifiStartResponse carrying its AAP server;
    // Coachman takes the endpoint and asks for the Wi-Fi credentials.
    sent.clear();
    PbWriter sr;
    sr.string(1, "192.168.44.1").int64(2, 5288).int64(3, 0);
    Bytes srf = WirelessBootstrap::encode(WifiMsg::StartResponse, sr.data());
    bs.onBytes(srf.data(), srf.size());
    CHECK(sent == WirelessBootstrap::encode(WifiMsg::InfoRequest, Bytes()));
    CHECK(bs.details().headUnitIp == "192.168.44.1" && bs.details().headUnitPort == 5288);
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
    CHECK(rig.hu.stats().channelsOpened == 5); // video, input, sensors (as the official phone), music and speech
    CHECK(rig.hu.stats().bindingRequested);
    CHECK(rig.hu.stats().videoStarted);
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    CHECK(rig.focused);
    CHECK(rig.configured.width() == 1280 && rig.configured.height() == 720);
    CHECK(rig.phone.headUnitSubject().find("Test head unit") != std::string::npos);

    // codec config + frames, respecting the head unit's window of 2 unacked frames
    CHECK(rig.phone.sendCodecConfig({0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3}));
    CHECK(rig.phone.unackedFrames() == 0); // cars need not acknowledge the codec config
    CHECK(rig.phone.sendVideoFrame(1000, Bytes(100, 0x11)));
    CHECK(rig.phone.sendVideoFrame(1500, Bytes(100, 0x11)));
    CHECK(!rig.phone.canSendVideo()); // window full until acks arrive
    CHECK(!rig.phone.sendVideoFrame(2000, Bytes(100, 0x22)));
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.phone.unackedFrames() == 0);
    CHECK(rig.phone.sendVideoFrame(33000, Bytes(50000, 0x33))); // multi-frame message
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().codecConfigs == 1);
    CHECK(rig.hu.stats().frames == 3);
    CHECK(rig.hu.stats().videoBytes == 13 + 2 * 108 + 50008);

    rig.hu.sendPing(12345);
    rig.hu.sendTouch(400, 240, TouchEvent::Action::Press);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().pingResponses == 1);
    CHECK(rig.touches.size() == 1);
    if (!rig.touches.empty())
        CHECK(rig.touches[0].points.size() == 1 && rig.touches[0].points[0].x == 400 && rig.touches[0].points[0].y == 240);

    rig.hu.sendKey(87, true); // MEDIA_NEXT on the steering wheel
    rig.hu.sendKey(87, false);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.keys.size() == 2 && rig.keys[0].code == 87 && rig.keys[0].down && !rig.keys[1].down);
    CHECK(rig.touches.size() == 1); // a key is not a touch

    rig.hu.setFocus(false); // the driver goes to the car's own screen
    rig.link.pump(rig.phone, rig.hu);
    CHECK(!rig.focused);
    CHECK(!rig.phone.canSendVideo());
    CHECK(!rig.hu.stats().videoStarted); // the car switched to its own screen: STOP
    rig.hu.setFocus(true);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.focused && rig.phone.canSendVideo());
    CHECK(rig.hu.stats().videoStarted); // and a fresh START when it comes back

    rig.phone.tick(1);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().phonePings == 1);
    CHECK(rig.hu.stats().error.empty());

    rig.phone.requestShutdown();
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().shutdown);
    CHECK(rig.phone.state() == PhoneSession::State::Closed);

    if (g_failures)
        rig.dumpLogs();
}

TEST(sound_plays_in_the_car)
{
    Rig rig;
    rig.connect();
    const auto &hu = rig.hu.stats();
    CHECK(rig.audio.size() == 1 && rig.audio[0].sampleRate == 48000 && rig.audio[0].channels == 2);
    rig.play(1000);
    CHECK(hu.focusRequests.empty()); // the car keeps its radio while the phone is silent

    rig.playing = true;
    rig.play(10000);
    CHECK(hu.focusRequests == std::vector<int>{AudioFocus::Gain});
    CHECK(hu.audioStarts == 1 && hu.audioStarted);
    CHECK(hu.audioBytes == size_t(hu.audioMessages) * 8192); // as the official phone cuts it
    CHECK(hu.audioBytes > 48000u * 4 * 97 / 10); // all of it but what is on its way
    rig.playing = false;
    rig.play(2000);
    CHECK(hu.audioStarted); // a pause between songs
    rig.play(2000);
    CHECK(!hu.audioStarted);
    CHECK(hu.focusRequests == (std::vector<int>{AudioFocus::Gain, AudioFocus::Release}));

    rig.playing = true;
    rig.play(1000);
    CHECK(hu.audioStarts == 2 && hu.audioStarted);
    CHECK(rig.pauses == 0 && hu.error.empty() && rig.failure.empty());
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    if (g_failures)
        rig.dumpLogs();
}

TEST(sound_gives_way_to_the_car)
{
    Rig rig;
    rig.connect();
    const auto &hu = rig.hu.stats();
    rig.playing = true;
    rig.play(1000);

    rig.hu.setAudioFocus(AudioFocus::StateLossTransient, true); // a call
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.pauses == 1 && !hu.audioStarted);
    rig.playing = true; // the player takes a moment to obey
    rig.play(300);
    rig.playing = false;
    rig.play(5000);
    CHECK(hu.focusRequests.size() == 1 && !hu.audioStarted); // we do not ask for it back
    rig.hu.setAudioFocus(AudioFocus::StateGain, true);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.resumes == 1);
    rig.play(1000);
    CHECK(hu.audioStarted);

    rig.hu.setAudioFocus(AudioFocus::StateLoss, true); // the driver chose the radio
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.pauses == 2 && !hu.audioStarted);
    rig.play(5000);
    CHECK(rig.resumes == 1);
    const size_t asked = hu.focusRequests.size();
    rig.playing = true; // and later music on the phone again
    rig.play(1000);
    CHECK(hu.focusRequests.size() == asked + 1 && hu.audioStarted);

    rig.hu.setAudioFocus(AudioFocus::StateLossCanDuck, true); // the car talks over it
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.pauses == 2 && hu.audioStarted);
    CHECK(hu.error.empty());
}

TEST(directions_are_spoken)
{
    // over the car's radio: it is asked to turn that down for a moment
    Rig rig;
    rig.connect();
    const auto &hu = rig.hu.stats();
    const Bytes words(16000 * 2 * 2, 0x22); // two seconds
    rig.speech->say(words, 16000, rig.now);
    rig.link.pump(rig.phone, rig.hu);
    rig.play(1000);
    CHECK(hu.focusRequests == std::vector<int>{AudioFocus::GainMayDuck});
    CHECK(hu.speechStarted && rig.speech->busy());
    rig.play(2500);
    CHECK(!hu.speechStarted && !rig.speech->busy() && hu.audioStarts == 0);
    // speechBytes = the words plus the ~0.5 s of lead-in silence (16 kHz mono).
    CHECK(hu.speechBytes >= words.size() && hu.speechBytes < words.size() + 24000);
    CHECK(hu.focusRequests == (std::vector<int>{AudioFocus::GainMayDuck, AudioFocus::Release}));

    // over our own music, which goes on, quieter
    int loudest = 0;
    rig.hu.setAudioSink([&](const uint8_t *d, size_t n) {
        loudest = 0;
        for (size_t i = 0; i + 1 < n; i += 2)
            loudest = std::max(loudest, int(int16_t(uint16_t(d[i] | (d[i + 1] << 8)))));
    });
    rig.playing = true;
    rig.play(1000);
    const size_t asked = hu.focusRequests.size();
    CHECK(loudest == 0x1111);
    rig.speech->say(words, 16000, rig.now);
    rig.speech->say(words, 16000, rig.now); // one after the other
    rig.play(1500);
    CHECK(hu.speechStarted && hu.audioStarted && loudest > 0x300 && loudest < 0x500);
    rig.play(5500);
    CHECK(!hu.speechStarted && hu.audioStarted && loudest == 0x1111);
    // We now always ask the car for focus before speaking, even over our own music
    // (GainMayDuck, then Release), so the car actually plays the speech channel.
    CHECK(hu.focusRequests.size() >= asked + 1 && hu.speechStarts >= 1 && rig.pauses == 0);
    CHECK(hu.error.empty());

    // a car that does not answer still gets the words
    Rig mute(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.answersFocus = false; });
    mute.connect();
    mute.speech->say(words, 16000, mute.now);
    mute.play(1500);
    CHECK(mute.hu.stats().speechStarted);
}

TEST(sound_with_awkward_cars)
{
    // never answers: play anyway, after asking again
    Rig mute(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.answersFocus = false; });
    mute.connect();
    mute.playing = true;
    mute.play(2000);
    CHECK(!mute.hu.stats().audioStarted);
    mute.play(12000);
    CHECK(mute.hu.stats().audioStarted && mute.hu.stats().error.empty());

    // says no: stop asking, and pause
    Rig no(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.answersFocus = false; });
    no.connect();
    no.playing = true;
    for (int i = 0; i < 5; ++i) {
        no.play(1000);
        if (!no.hu.stats().focusRequests.empty() && no.playing)
            no.hu.setAudioFocus(AudioFocus::StateLoss, false);
        no.link.pump(no.phone, no.hu);
        no.play(1100);
    }
    CHECK(no.pauses == 1 && !no.hu.stats().audioStarted);

    // does not acknowledge sound: go on without
    Rig quiet(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.acksAudio = false; });
    quiet.connect();
    quiet.playing = true;
    quiet.play(10000);
    CHECK(quiet.hu.stats().audioMessages > 150);

    // refuses the channel, or has none: the picture is not affected
    for (bool refuses : {true, false}) {
        Rig none(1 << 20, false, false, [&](FakeHeadUnit::Options &o) { (refuses ? o.refusesAudio : o.offersAudio) = refuses; });
        none.connect();
        CHECK(none.audio.empty() && none.failure.empty());
        CHECK(none.phone.state() == PhoneSession::State::Streaming && none.phone.canSendVideo());
        CHECK(none.hu.stats().channelsOpened == 3); // video, input and sensors
    }
}

static void putLe16(Bytes &b, int16_t v)
{
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(uint16_t(v) >> 8));
}

// What a microphone in a driving car hears: noise, and a voice in it from one time to another.
static Bytes carNoise(double seconds, double from, double to, int noise = 120, int voice = 3000)
{
    Bytes out;
    uint32_t seed = 7;
    for (int i = 0; i < int(seconds * 16000); ++i) {
        seed = seed * 1103515245 + 12345;
        double v = double(int(seed >> 16 & 0x7fff) - 16384) / 16384 * noise;
        const double t = i / 16000.0;
        if (t >= from && t < to) // syllables
            v += voice * std::sin(t * 6.2832 * 180) * std::max(0.0, std::sin(t * 6.2832 * 3));
        putLe16(out, int16_t(v));
    }
    return out;
}

TEST(voice_recorder_finds_the_end)
{
    using State = VoiceRecorder::State;
    const AudioConfig mono{16000, 16, 1};
    {
        VoiceRecorder r(mono);
        const Bytes pcm = carNoise(8, 1.0, 3.0);
        for (size_t at = 0; at < pcm.size() && r.state() < State::Done; at += 1001) // odd pieces
            r.feed(pcm.data() + at, std::min<size_t>(1001, pcm.size() - at));
        CHECK(r.state() == State::Done);
        CHECK(r.seconds() > 3.8 && r.seconds() < 4.6);
        const Bytes wav = r.wav();
        CHECK(std::string(wav.begin(), wav.begin() + 4) == "RIFF");
        CHECK(wav.size() == 44 + size_t(r.seconds() * 32000 + 0.5) + 2 * 9600);
        CHECK(std::equal(pcm.begin(), pcm.begin() + 3000, wav.begin() + 44 + 9600));
        const size_t before = wav.size();
        r.feed(pcm.data(), 4000); // over
        CHECK(r.wav().size() == before);
    }
    {
        VoiceRecorder quiet(mono), bump(mono), silence(mono);
        const Bytes noise = carNoise(8, 0, 0, 900), door = carNoise(8, 1.0, 1.1), nothing(16000 * 2 * 8, 0);
        CHECK(quiet.feed(noise.data(), noise.size()) == State::Nothing);
        CHECK(bump.feed(door.data(), door.size()) == State::Nothing);
        CHECK(silence.feed(nothing.data(), nothing.size()) == State::Nothing);
    }
    {
        VoiceRecorder loud(mono), soft(mono), chatty(mono); // on a highway; softly, in a quiet car; without end
        const Bytes a = carNoise(8, 1.0, 3.0, 1500, 9000), b = carNoise(8, 1.0, 3.0, 30, 500), c = carNoise(20, 1.0, 20.0);
        CHECK(loud.feed(a.data(), a.size()) == State::Done && loud.seconds() < 5);
        CHECK(soft.feed(b.data(), b.size()) == State::Done && soft.seconds() < 5);
        CHECK(chatty.feed(c.data(), c.size()) == State::Done && chatty.seconds() < 12.1);
    }
    {
        VoiceRecorder digital(mono); // silence at first, then the car's noise
        Bytes pcm(16000, 0);
        const Bytes rest = carNoise(8, 2.0, 4.0, 200, 4000);
        pcm.insert(pcm.end(), rest.begin(), rest.end());
        CHECK(digital.feed(pcm.data(), pcm.size()) == State::Done);
        CHECK(digital.seconds() > 4 && digital.seconds() < 6.5);
    }
    {
        VoiceRecorder stereo(AudioConfig{16000, 16, 2});
        const Bytes pcm = carNoise(8, 1.0, 3.0);
        Bytes both;
        for (size_t i = 0; i + 1 < pcm.size(); i += 2)
            both.insert(both.end(), {pcm[i], pcm[i + 1], 0, 0});
        CHECK(stereo.feed(both.data(), both.size()) == State::Done && stereo.seconds() < 4.6);
        VoiceRecorder told(mono);
        told.feed(pcm.data(), 16000);
        CHECK(told.finish() == State::Done);
        CHECK(VoiceRecorder(mono).finish() == State::Nothing);
    }
}

TEST(music_keeps_the_sound_while_we_listen)
{
    Rig rig;
    rig.connect();
    rig.playing = true;
    rig.play(1000);
    CHECK(rig.streamer->active());
    const size_t asked = rig.hu.stats().focusRequests.size();
    rig.streamer->setHeld(true);
    rig.playing = false;
    rig.play(9000);
    CHECK(rig.streamer->active());
    rig.streamer->setHeld(false);
    rig.playing = true;
    rig.play(1000);
    CHECK(rig.streamer->active() && rig.hu.stats().focusRequests.size() == asked); // no more questions
    rig.playing = false;
    rig.play(4000);
    CHECK(!rig.streamer->active() && rig.hu.stats().focusRequests.back() == AudioFocus::Release);
}

TEST(car_microphone)
{
    const auto stream = [](Rig &rig) {
        rig.phone.start();
        rig.hu.start();
        rig.link.pump(rig.phone, rig.hu);
        CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    };
    const Bytes some(640, 1);
    {
        Rig rig;
        stream(rig);
        CHECK(rig.phone.hasMicrophone());
        CHECK(rig.hu.stats().channelsOpened == 5); // not before it is wanted (video, input, sensors, sound x2)
        for (int i = 1; i <= 2; ++i) {
            rig.phone.openMicrophone();
            rig.phone.openMicrophone();
            rig.link.pump(rig.phone, rig.hu);
            CHECK(rig.microphone == std::vector<bool>(size_t(i), true));
            CHECK(rig.hu.stats().microphoneOpen && rig.hu.stats().microphoneOpens == i);
            CHECK(rig.phone.microphoneConfig().sampleRate == 16000);
            rig.hu.sendMicrophone(some);
            rig.hu.sendMicrophone(some);
            rig.link.pump(rig.phone, rig.hu);
            CHECK(rig.heard == size_t(i) * 1280 && rig.hu.stats().microphoneAcks == 2 * i + (i - 1));
            rig.phone.closeMicrophone();
            rig.hu.sendMicrophone(some); // on its way already
            rig.link.pump(rig.phone, rig.hu);
            CHECK(!rig.hu.stats().microphoneOpen && rig.heard == size_t(i) * 1280);
        }
        CHECK((rig.hu.stats().voiceSessions == std::vector<int>{1, 2, 1, 2}));
        CHECK(rig.hu.stats().channelsOpened == 6 && rig.hu.stats().error.empty() && rig.failure.empty());
        CHECK(rig.phone.canSendVideo());
    }
    {
        Rig none(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.offersMicrophone = false; });
        stream(none);
        CHECK(!none.phone.hasMicrophone());
        none.phone.openMicrophone();
        CHECK(none.microphone == std::vector<bool>{false});
    }
    {
        Rig no(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.refusesMicrophone = true; });
        stream(no);
        no.phone.openMicrophone();
        no.link.pump(no.phone, no.hu);
        CHECK(no.microphone == std::vector<bool>{false} && !no.phone.hasMicrophone());
        CHECK(no.phone.state() == PhoneSession::State::Streaming);
    }
    {
        Rig mute(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.answersMicrophoneSetup = false; });
        stream(mute);
        mute.phone.openMicrophone();
        mute.link.pump(mute.phone, mute.hu);
        CHECK(mute.microphone.empty());
        mute.phone.tick(1);
        mute.phone.tick(2);
        mute.link.pump(mute.phone, mute.hu);
        CHECK(mute.microphone == std::vector<bool>{true});
    }
    {
        Rig quick; // closed before the car had opened it
        stream(quick);
        quick.phone.openMicrophone();
        quick.phone.closeMicrophone();
        quick.link.pump(quick.phone, quick.hu);
        CHECK(quick.microphone.empty() && quick.hu.stats().microphoneOpens == 0);
        quick.phone.openMicrophone();
        quick.link.pump(quick.phone, quick.hu);
        CHECK(quick.microphone == std::vector<bool>{true});
    }
}

TEST(full_session_with_fake_head_unit)
{
    runFullSession(1 << 20);
}

TEST(full_session_with_tiny_reads)
{
    runFullSession(7);
}

TEST(car_that_says_wait_and_unexpected_message)
{
    Rig rig(1 << 20, false, true);
    rig.connect();
    CHECK(rig.phone.state() == PhoneSession::State::SettingUpVideo);
    CHECK(!rig.hu.stats().videoStarted);
    rig.phone.tick(1);
    rig.phone.tick(2);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().videoStarted);

    rig.hu.sendControlNotice(ControlMsg::UnexpectedMessage);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.failure.empty()); // reported, not fatal
    rig.hu.sendControlNotice(ControlMsg::FramingError);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.failure.find("framing") != std::string::npos);
}

static bool logHas(const std::vector<std::string> &log, const std::string &text)
{
    return std::any_of(log.begin(), log.end(), [&](const std::string &l) { return l.find(text) != std::string::npos; });
}

// A car that never says to show the phone gets no picture before it does: a 2016 Honda
// Accord answered a picture sent early with "could not connect to smartphone".
TEST(car_that_never_answers_gets_no_picture_early)
{
    Rig rig(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.grantsVideoFocus = false; });
    rig.connect();
    CHECK(rig.failure.empty());
    CHECK(rig.phone.state() == PhoneSession::State::WaitingForFocus);
    for (int s = 1; s <= 10; ++s)
        rig.phone.tick(int64_t(s) * 1000000);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(!rig.focused);
    CHECK(!rig.phone.canSendVideo());
    CHECK(rig.phone.state() == PhoneSession::State::WaitingForFocus);
    CHECK(rig.hu.stats().frames == 0 && rig.hu.stats().codecConfigs == 0);
    CHECK(logHas(rig.phoneLog, "(first time)"));
    if (g_failures)
        rig.dumpLogs();
}

// A car that shows the phone only once it knows which phone it is, as the 2016 Honda Accord
// seems to: the phone says so over the car's Bluetooth service, as the official phone does.
TEST(car_that_waits_to_know_which_phone_it_is)
{
    Rig rig(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.waitsForPhoneBluetooth = true; },
            "aa:bb:cc:dd:ee:ff");
    rig.connect();
    CHECK(rig.failure.empty());
    CHECK(rig.hu.stats().error.empty());
    CHECK(rig.hu.stats().phoneBluetooth == "AA:BB:CC:DD:EE:FF");
    CHECK(rig.hu.stats().pairingMethod == 2); // numeric comparison, which the car offers
    CHECK(rig.focused);
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    CHECK(logHas(rig.phoneLog, "car screen shows Coachman"));
    // Every sensor the car offers, driving status and night mode first, one at a time.
    CHECK((rig.hu.stats().sensorRequests == std::vector<int>{13, 10, 1, 8, 7}));
    // video, input, sensors, Bluetooth, phone status, music and speech
    CHECK(rig.hu.stats().channelsOpened == 7);
    CHECK(logHas(rig.phoneLog, "car offers channel 7: bluetooth 00:11:22:33:44:55 (pairing -1 2)"));
    CHECK(logHas(rig.phoneLog, "car offers channel 8: phone status"));
    CHECK(logHas(rig.phoneLog, "leaving channel 9 (media browser) closed"));
    CHECK(logHas(rig.phoneLog, "leaving channel 10 (vendor extension) closed"));
    CHECK(logHas(rig.phoneLog, "car offers channel 2: sensors (1 7 8 10 13)"));
    CHECK(logHas(rig.phoneLog, "already paired with this phone"));
    CHECK(!logHas(rig.phoneLog, "ignored")); // nothing the car sent went unanswered or unread

    CHECK(rig.phone.sendCodecConfig({0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3}));
    CHECK(rig.phone.sendVideoFrame(1000, Bytes(100, 0x11)));
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.hu.stats().frames == 1);
    CHECK(logHas(rig.phoneLog, "the car acknowledged its first frame"));
    // What was said last, for when a car drops the link.
    rig.phone.tick(5000000);
    const std::string traffic = rig.phone.recentTraffic();
    CHECK(traffic.find("last video ack 5 s before") != std::string::npos);
    CHECK(traffic.find("last ping answer never") != std::string::npos); // no ping was due yet
    CHECK(traffic.find("car 0x8008 ch3") != std::string::npos);  // the car said to show the phone
    CHECK(traffic.find("car 0x8003 ch2") == std::string::npos);  // sensor reports stay out of it
    if (g_failures)
        rig.dumpLogs();
}

// The same car with a phone whose Bluetooth address is unknown: it never shows the phone,
// and the log says why.
TEST(car_that_waits_to_know_which_phone_it_is_without_an_address)
{
    Rig rig(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.waitsForPhoneBluetooth = true; });
    rig.connect();
    for (int s = 1; s <= 4; ++s)
        rig.phone.tick(int64_t(s) * 1000000);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.failure.empty());
    CHECK(rig.hu.stats().phoneBluetooth.empty());
    CHECK(!rig.focused);
    CHECK(logHas(rig.phoneLog, "own address is unknown"));
    CHECK(rig.hu.stats().frames == 0);
}

// A car that does not answer one sensor request does not hold back the others.
TEST(silent_sensor_request_does_not_hold_back_the_rest)
{
    Rig rig(1 << 20, false, false,
            [](FakeHeadUnit::Options &o) {
                o.waitsForPhoneBluetooth = true;
                o.answersSensors = false;
            },
            "aa:bb:cc:dd:ee:ff");
    rig.connect();
    CHECK(rig.hu.stats().sensorRequests.size() == 1); // one at a time
    CHECK(rig.focused); // the sensors don't hold back the picture
    for (int s = 1; s <= 10; ++s) {
        rig.phone.tick(int64_t(s) * 1000000);
        rig.link.pump(rig.phone, rig.hu);
    }
    CHECK((rig.hu.stats().sensorRequests == std::vector<int>{13, 10, 1, 8, 7}));
    CHECK(logHas(rig.phoneLog, "no answer about sensor 13"));
}

// A car that never answers opening one of the extra services still gets the phone.
TEST(car_that_ignores_opening_an_extra_service)
{
    Rig rig(1 << 20, false, false,
            [](FakeHeadUnit::Options &o) {
                o.waitsForPhoneBluetooth = true;
                o.answersPhoneStatusOpen = false;
            },
            "aa:bb:cc:dd:ee:ff");
    rig.connect();
    CHECK(rig.phone.state() == PhoneSession::State::OpeningChannels); // stuck on phone status
    for (int s = 1; s <= 3; ++s) {
        rig.phone.tick(int64_t(s) * 1000000);
        rig.link.pump(rig.phone, rig.hu);
    }
    CHECK(logHas(rig.phoneLog, "did not answer opening channel 8"));
    CHECK(rig.focused);
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    CHECK(rig.failure.empty());
    if (g_failures)
        rig.dumpLogs();
}

// A car that says "not now" (its own screen) is not overruled.
TEST(car_that_keeps_its_own_screen_is_not_overruled)
{
    Rig rig(1 << 20, false, false, [](FakeHeadUnit::Options &o) { o.grantsVideoFocus = false; });
    rig.connect();
    rig.hu.setFocus(false);
    rig.link.pump(rig.phone, rig.hu);
    for (int s = 1; s <= 4; ++s)
        rig.phone.tick(int64_t(s) * 1000000);
    rig.link.pump(rig.phone, rig.hu);
    CHECK(!rig.focused);
    CHECK(rig.phone.state() == PhoneSession::State::WaitingForFocus);
    CHECK(!logHas(rig.phoneLog, "sending the picture anyway"));
    rig.hu.setFocus(true); // the driver taps Android Auto
    rig.link.pump(rig.phone, rig.hu);
    CHECK(rig.focused);
    CHECK(rig.phone.state() == PhoneSession::State::Streaming);
    if (g_failures)
        rig.dumpLogs();
}

// A car that answers at once is never second-guessed.
TEST(car_that_answers_at_once_is_left_alone)
{
    Rig rig;
    rig.connect();
    CHECK(rig.focused);
    for (int s = 1; s <= 3; ++s)
        rig.phone.tick(int64_t(s) * 1000000);
    CHECK(!logHas(rig.phoneLog, "sending the picture anyway"));
    CHECK(logHas(rig.phoneLog, "car screen shows Coachman"));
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
    CHECK(le32(8) == (1 | 2 | 4 | 64 | 128)); // FS, HS, SS, ALL_CTRL_RECIP, CONFIG0_SETUP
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

// An ordinary directory tree standing in for configfs. configfs creates the
// attribute files itself, so the test does it here.
TEST(usb_gadget_is_borrowed_and_restored)
{
    char tmpl[] = "/tmp/coachman-gadget-XXXXXX";
    const std::string root = ::mkdtemp(tmpl);
    const std::string savedRoot = gadget::kRoot;
    gadget::kRoot = root;
    const std::string g1 = root + "/g1";
    for (const char *d : {"", "/configs", "/configs/b.1", "/configs/b.1/strings", "/configs/b.1/strings/0x409",
                          "/functions", "/functions/rndis_bam.rndis", "/strings", "/strings/0x409"})
        ::mkdir((g1 + d).c_str(), 0755);
    const std::vector<std::pair<std::string, std::string>> files = {
        {"UDC", "musb-hdrc"}, {"idVendor", "0x2931"}, {"idProduct", "0x0a02"}, {"bcdUSB", "0x0200"},
        {"bcdDevice", "0x0223"}, {"bDeviceClass", "0x02"}, {"bDeviceSubClass", "0x00"}, {"bDeviceProtocol", "0x00"},
        {"strings/0x409/manufacturer", "Commodore"}, {"strings/0x409/product", "Callback"},
        {"strings/0x409/serialnumber", "123"}, {"configs/b.1/MaxPower", "500"},
        {"configs/b.1/strings/0x409/configuration", "rndis"}};
    auto put = [&](const std::string &f, const std::string &v) { std::ofstream(g1 + "/" + f) << v << "\n"; };
    // O_WRONLY without O_TRUNC, as configfs wants, leaves a longer old value's tail in a plain file
    auto starts = [&](const std::string &f, const std::string &v) {
        std::string s;
        return gadget::readFile(g1 + "/" + f, s) && s.compare(0, v.size(), v) == 0;
    };
    for (const auto &f : files)
        put(f.first, f.second);
    const std::string link = g1 + "/configs/b.1/f1";
    CHECK(::symlink("../../../../usb_gadget/g1/functions/rndis_bam.rndis", link.c_str()) == 0);
    put("UDC", ""); // usb-moded has let go of the port

    gadget::Gadget g("coachman");
    std::string error;
    CHECK(g.create(0x18D1, 0x2D00, "ffs", "coachman", "S1", error));
    CHECK(g.adopted() == "g1");
    CHECK(!gadget::exists(root + "/coachman")); // no second gadget
    CHECK(starts("idVendor", "0x18d1") && starts("idProduct", "0x2d00") && starts("bDeviceClass", "0x00"));
    struct stat st;
    CHECK(::lstat(link.c_str(), &st) != 0); // Sailfish's function is out of the configuration
    CHECK(gadget::exists(g1 + "/configs/b.1/ffs.coachman"));

    g.destroy();
    for (const auto &f : files)
        CHECK(f.first == "UDC" || starts(f.first, f.second));
    CHECK(!gadget::exists(g1 + "/functions/ffs.coachman"));
    CHECK(::lstat((g1 + "/configs/b.1/ffs.coachman").c_str(), &st) != 0);
    CHECK(::stat(link.c_str(), &st) == 0); // back, and pointing at the right function
    CHECK(gadget::exists(g1 + "/functions/rndis_bam.rndis"));

    gadget::kRoot = savedRoot;
    CHECK(::system(("rm -rf " + root).c_str()) == 0);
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
// Packet sockets keep write boundaries, as USB transfers do.
TEST(usb_relay_sends_one_frame_per_transfer)
{
    int car[2], app[2];
    CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, car) == 0);
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, app) == 0);
    auto *relay = new Relay(car[0], car[0], app[0], nullptr, 512);
    relay->start();

    Bytes stream;
    std::vector<size_t> want;
    std::string err;
    for (size_t body : {size_t(10), size_t(506), size_t(40000), size_t(3)}) { // 4 + 2 + 506 = one full packet
        const size_t before = stream.size();
        CHECK(encodeFrames(Message(1, 1, false, false, Bytes(body, 7)), nullptr, stream, err));
        for (size_t p = before; p < stream.size();) {
            const size_t n = frameLength(stream.data() + p, stream.size() - p);
            CHECK(n > 0 && n <= kMaxFrame);
            if (!n)
                break;
            want.push_back(n);
            p += n;
        }
    }
    CHECK(want.size() == 6);
    // hand it over in pieces that ignore the frames
    for (size_t p = 0; p < stream.size(); p += 700)
        CHECK(::write(app[1], stream.data() + p, std::min<size_t>(700, stream.size() - p)) > 0);

    std::vector<size_t> got;
    Bytes buf(65536);
    pollfd pf = {car[1], POLLIN, 0};
    size_t empty = 0;
    while (::poll(&pf, 1, 300) > 0) {
        const ssize_t n = ::recv(car[1], buf.data(), buf.size(), 0);
        if (n < 0)
            break;
        if (n == 0)
            ++empty;
        else
            got.push_back(size_t(n));
    }
    CHECK(got == want);
    CHECK(empty <= 1); // the packet after the 512-byte frame; Linux may drop an empty write()

    ::shutdown(car[1], SHUT_RDWR);
    ::shutdown(app[1], SHUT_RDWR);
    delete relay;
    ::close(car[0]);
    ::close(car[1]);
    ::close(app[1]);
}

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
    PhoneSession phone({certs().phoneCert, certs().phoneKey, "USB phone", "Sailfish OS", "test-id"}, pcb);
    FakeHeadUnit hu({certs().huCert, certs().huKey, false, 4, kRes480p, false}, [&](const Bytes &b) { writeAllFd(car[1], b); });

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

TEST(link_watch_tries_the_other_identity_when_the_car_is_silent)
{
    using A = LinkWatch::Action;
    LinkWatch w;
    w.enable(true, true);
    CHECK(!w.accessoryIds());
    CHECK(w.poll(0, true, true, 0) == A::None);
    CHECK(w.poll(29999, true, true, 0) == A::None); // the car may be asking its driver
    CHECK(w.poll(30000, true, true, 0) == A::Retry);
    CHECK(w.accessoryIds());
    CHECK(w.poll(31000, true, true, 0) == A::None);
    CHECK(w.poll(43000, true, true, 0) == A::Retry);
    CHECK(!w.accessoryIds());
    CHECK(w.poll(44000, true, true, 0) == A::None);
    CHECK(w.poll(74000, true, true, 0) == A::Retry);
    CHECK(w.poll(75000, true, true, 0) == A::None);
    CHECK(w.poll(87000, true, true, 0) == A::GiveUp);
    CHECK(w.poll(200000, true, true, 0) == A::None); // reported once

    CHECK(w.poll(201000, false, false, 0) == A::None);
    CHECK(w.poll(206000, false, false, 0) == A::Unplugged);
    CHECK(!w.accessoryIds() && w.retries() == 0);
    CHECK(w.poll(300000, false, false, 0) == A::None);
}

TEST(link_watch_leaves_a_talking_car_alone)
{
    using A = LinkWatch::Action;
    LinkWatch w;
    w.enable(true, true);
    CHECK(w.poll(0, true, true, 0) == A::None);
    w.accessoryRequested();
    CHECK(w.accessoryIds());
    CHECK(w.poll(500, false, false, 0) == A::None); // dropping off the bus is not unplugging
    CHECK(w.poll(1500, true, true, 0) == A::None);
    CHECK(w.accessoryIds());
    CHECK(w.poll(2000, true, true, 10) == A::None);
    CHECK(w.poll(900000, true, true, 10) == A::None);
    w.sessionEnded(true);
    CHECK(!w.accessoryIds());

    w.enable(true, false); // a kernel that cannot switch stays an accessory
    CHECK(w.accessoryIds());
    CHECK(w.poll(0, true, true, 0) == A::None);
    CHECK(w.poll(12000, true, true, 0) == A::Retry);
    CHECK(w.accessoryIds());
}

TEST(app_runner_accepts_only_plain_requests)
{
    using apprunner::checkedArguments;
    CHECK(checkedArguments("start 800 480 104 0 696 480 160 25 com.waze/.FreeMapAppActivity")
          == "800 480 104 0 696 480 160 25 com.waze/.FreeMapAppActivity");
    for (const char *bad : {"", "start", "stop 800 480 104 0 696 480 160 25 a/b", "start 800 480 104 0 696 480 160 a/b",
                            "start 800 480 104 0 696 480 160 25 a", "start 800 480 104 0 696 480 160 25 /b",
                            "start 800 480 104 0 696 480 160 25 a/b;id", "start 800 480 104 0 696 480 160 25 a/$(id)",
                            "start 800 480 -1 0 696 480 160 25 a/b", "start 80000 480 104 0 696 480 160 25 a/b",
                            "start 800 480 104 0 696 480 160 25 a/b c", "start 800 480 104 0 696 480 160 25 a/b/c"})
        CHECK(checkedArguments(bad).empty());
}

// With a script in place of the way into Android: it takes the program, then talks to the client.
TEST(app_runner_serves_a_client)
{
    char dir[] = "/tmp/coachman-app-XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string d = dir, dex = d + "/appstream.dex", attach = d + "/attach";
    std::ofstream(dex) << "PROGRAM";
    std::ofstream(attach) << "#!/bin/sh\ncase \"$3\" in\n*'cat >'*) cat > " << d << "/copied;;\n"
                          << "*force-stop*) echo \"$3\" > " << d << "/closed;;\n"
                          << "*) echo \"$3\" > " << d << "/ran; read -r l; echo \"got $l\";;\nesac\n";
    ::chmod(attach.c_str(), 0755);
    const auto serve = [&](const std::string &say, const std::string &program) {
        int fds[2];
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
        const pid_t pid = apprunner::serve(fds[1], program, attach, 0);
        ::close(fds[1]);
        CHECK(::write(fds[0], say.data(), say.size()) == ssize_t(say.size()));
        std::string got;
        char buf[256];
        for (ssize_t n; (n = ::read(fds[0], buf, sizeof buf)) > 0;)
            got.append(buf, size_t(n));
        ::close(fds[0]);
        int status = -1;
        CHECK(::waitpid(pid, &status, 0) == pid && status == 0);
        return got;
    };
    const auto text = [](const std::string &path) {
        std::ifstream f(path);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    CHECK(serve("start 800 480 104 0 696 480 160 25 com.waze/.A\nback\n", dex) == "got back\n");
    CHECK(text(d + "/copied") == "PROGRAM");
    CHECK(text(d + "/ran").find("AppStream 800 480 104 0 696 480 160 25 com.waze/.A;") != std::string::npos);
    CHECK(text(d + "/closed").find("|| am force-stop com.waze\n") != std::string::npos); // the car did not come back
    ::unlink((d + "/closed").c_str());
    int again[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, again) == 0);
    const pid_t waiting = apprunner::serve(again[1], dex, attach, 30);
    ::close(again[1]);
    const std::string start = "start 800 480 104 0 696 480 160 25 com.waze/.A\nx\n";
    CHECK(::write(again[0], start.data(), start.size()) == ssize_t(start.size()));
    char rest[256];
    while (::read(again[0], rest, sizeof rest) > 0) {
    }
    ::close(again[0]);
    apprunner::supersede(waiting); // it did: the app stays open, and the wait ends at once
    const time_t since = ::time(nullptr);
    int ended = -1;
    CHECK(::waitpid(waiting, &ended, 0) == waiting && ended == 0 && ::time(nullptr) - since < 5);
    CHECK(::access((d + "/closed").c_str(), F_OK) != 0);
    CHECK(serve("start 800; reboot\n", dex).find("bad request") == 5);
    CHECK(serve("start 800 480 104 0 696 480 160 25 com.waze/.A\n", d + "/none").find("missing") != std::string::npos);
    for (const char *f : {"/appstream.dex", "/attach", "/copied", "/ran"})
        ::unlink((d + f).c_str());
    ::rmdir(dir);
}

// A ConnMan and a routing table to try MobileNet on.
struct FakeNetwork {
    std::string wifiState = "ready", wifiMethod = "dhcp", mobileState = "idle", route = "default via 10.0.0.1 dev wlan0 ";
    bool autoConnect = true, roaming = false, refuse = false;
    int connects = 0, left = 0;
    std::vector<std::string> log;
    const std::string wifi = "/net/connman/service/wifi_a_managed_psk", mobile = "/net/connman/service/cellular_1_context1";

    std::string services() const
    {
        const std::string gateway = wifiMethod == "dhcp" ? ", 'Gateway': <'10.0.0.1'>" : "";
        return "([(objectpath '" + wifi + "', {'Type': <'wifi'>, 'State': <'" + wifiState
            + "'>, 'AutoConnect': <true>, 'Name': <\"Bob's car\">, 'Ethernet': <{'Method': <'auto'>, 'Interface': <'wlan0'>, "
              "'Address': <'AA:BB:CC:DD:EE:FF'>}>, 'IPv4': <{'Method': <'dhcp'>, 'Address': <'10.0.0.7'>, "
              "'Netmask': <'255.255.255.0'>" + gateway + "}>, 'IPv4.Configuration': <{'Method': <'" + wifiMethod
            + "'>}>}), ('" + mobile + "', {'Type': <'cellular'>, 'State': <'" + mobileState + "'>, 'AutoConnect': <"
            + (autoConnect ? "true" : "false") + ">, 'Roaming': <" + (roaming ? "true" : "false")
            + ">, 'Ethernet': <{'Interface': <'ccmni0'>}>, 'IPv4': <"
            + (mobileState == "ready" ? "{'Method': <'fixed'>, 'Address': <'25.1.2.3'>, 'Netmask': <'255.255.255.255'>}" : "@a{sv} {}")
            + ">, 'IPv4.Configuration': <{'Method': <'fixed'>}>})],)";
    }
    MobileNet::System system()
    {
        MobileNet::System s;
        s.log = [this](const std::string &t) { log.push_back(t); };
        s.connect = [this](const std::string &path) { connects += path == mobile; };
        s.run = [this](const std::vector<std::string> &a, std::string *out) {
            std::string all;
            for (const auto &x : a)
                all += x + " ";
            out->clear();
            const auto has = [&](const char *t) { return all.find(t) != std::string::npos; };
            if (has("GetServices"))
                *out = services();
            else if (has("SetProperty") && refuse)
                return false;
            else if (has("<{'Method': <'dhcp'>}>") && has(wifi.c_str()))
                wifiMethod = "dhcp";
            else if (has("'manual'")) {
                CHECK(has(wifi.c_str()) && has("'Address': <'10.0.0.7'>, 'Netmask': <'255.255.255.0'>") && !has("Gateway"));
                wifiMethod = "manual";
                route = "default dev wlan0 scope link ";
            } else if (has("Service.Disconnect")) {
                ++left;
                wifiState = "idle";
            } else if (has("route show default"))
                *out = route;
            else if (has("route replace default dev ccmni0"))
                route = "default dev ccmni0 scope link ";
            else if (has("route del default dev wlan0"))
                return false; // replaced already
            else
                CHECK(false);
            return true;
        };
        return s;
    }
};

TEST(mobile_net)
{
    const std::string note = "mobile-net-note";
    const auto noted = [&] { return ::access(note.c_str(), F_OK) == 0; };
    ::unlink(note.c_str());
    CHECK(MobileNet::sameNetwork("10.0.0.7", "10.0.0.1", "255.255.255.0"));
    CHECK(!MobileNet::sameNetwork("10.0.0.7", "10.0.1.1", "255.255.255.0") && !MobileNet::sameNetwork("10.0.0.7", "x", "255.0.0.0"));

    { // the usual drive
        FakeNetwork f;
        const auto list = MobileNet::parse(f.services());
        CHECK(list.size() == 2 && list[0].path == f.wifi && list[0].address == "10.0.0.7" && list[0].gateway == "10.0.0.1");
        CHECK(list[0].interface == "wlan0" && list[0].method == "dhcp" && list[1].type == "cellular" && list[1].autoConnect);
        MobileNet n(f.system(), note);
        n.start("10.0.0.1");
        CHECK(f.wifiMethod == "manual" && noted() && f.connects == 1);
        for (int t = 0; t <= 9000; t += 500)
            n.tick(t);
        CHECK(f.connects == 1); // it takes a while; not asked again yet
        f.mobileState = "ready";
        n.tick(12000);
        CHECK(f.route == "default dev ccmni0 scope link ");
        f.route = "default dev wlan0 scope link "; // ConnMan had another go
        n.tick(16000);
        CHECK(f.route == "default dev ccmni0 scope link ");
        f.wifiState = "configuration"; // a blink
        n.tick(20000);
        f.wifiState = "ready";
        n.tick(24000);
        CHECK(n.active() && f.left == 0);
        n.stop();
        CHECK(!n.active() && f.left == 1 && f.wifiMethod == "dhcp" && !noted());
    }
    { // out of the car's reach
        FakeNetwork f;
        MobileNet n(f.system(), note);
        n.start("10.0.0.1");
        f.wifiState = "idle";
        for (int t = 4000; t <= 40000; t += 4000)
            n.tick(t);
        CHECK(!n.active() && f.wifiMethod == "dhcp" && !noted());
    }
    for (int why = 0; why < 4; ++why) { // hands off
        FakeNetwork f;
        f.autoConnect = why != 0; // mobile data is switched off
        f.roaming = why == 1;
        if (why == 2)
            f.wifiMethod = "fixed"; // set by hand
        MobileNet n(f.system(), note);
        n.start(why == 3 ? "10.9.0.1" : "10.0.0.1"); // the car is elsewhere
        for (int t = 0; t <= 60000; t += 500)
            n.tick(t);
        n.stop();
        CHECK(!n.active() && !noted() && f.connects == 0 && f.left == 0 && f.route == "default via 10.0.0.1 dev wlan0 ");
        CHECK(f.log.size() == 1);
    }
    { // the helper died in the car; ConnMan is not up at first
        FakeNetwork f;
        { MobileNet n(f.system(), note); n.start("10.0.0.1"); }
        CHECK(f.wifiMethod == "manual" && noted());
        MobileNet n(f.system(), note);
        f.refuse = true;
        n.tick(1000);
        CHECK(noted());
        f.refuse = false;
        n.tick(62000);
        CHECK(f.wifiMethod == "dhcp" && !noted());
    }
    { // the settings are still changed, without a note: left by an older version
        FakeNetwork f;
        f.wifiMethod = "manual";
        f.route = "default dev wlan0 scope link ";
        f.mobileState = "ready";
        MobileNet n(f.system(), note);
        n.start("10.0.0.1");
        CHECK(n.active() && noted() && f.route == "default dev ccmni0 scope link ");
        n.stop();
        CHECK(f.wifiMethod == "dhcp" && f.left == 1 && !noted());
    }
    FakeNetwork f; // nonsense from the socket
    MobileNet n(f.system(), note);
    n.start("10.0.0.1; reboot");
    CHECK(!n.active());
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
