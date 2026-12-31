// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// coachman-phone: runs Coachman's phone side from a PC over TCP. Useful to
// test against coachman-fakehu, or Google's Desktop Head Unit (port 5277),
// before going near the car.
//
//   coachman-phone HOST [PORT] [--cert phone.pem --key phone.key] [--h264 clip.h264] [--bt AA:BB:CC:DD:EE:FF]
//
// --bt is the phone's Bluetooth address, announced to cars that offer a Bluetooth service.
//
// Make a test clip (single slice per frame, baseline profile):
//   ffmpeg -f lavfi -i testsrc=size=800x480:rate=30 -t 20 -pix_fmt yuv420p -c:v libx264
//     -profile:v baseline -x264-params slices=1:keyint=30 -f h264 clip.h264
#include "coachman/H264.h"
#include "coachman/Ids.h"
#include "coachman/PhoneSession.h"

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace coachman;

static std::string readFile(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Groups an Annex B stream into access units: non-picture NALs attach to the next picture.
static std::vector<Bytes> accessUnits(const Bytes &stream)
{
    std::vector<Bytes> out;
    Bytes current;
    for (const NalUnit &nal : findNalUnits(stream.data(), stream.size())) {
        append(current, stream.data() + nal.offset, nal.size);
        if (nal.type == 1 || nal.type == 5) {
            out.push_back(std::move(current));
            current.clear();
        }
    }
    return out;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::vector<std::string> pos;
    std::string certPath, keyPath, clipPath, btAddress;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--cert" && i + 1 < argc) certPath = argv[++i];
        else if (a == "--key" && i + 1 < argc) keyPath = argv[++i];
        else if (a == "--h264" && i + 1 < argc) clipPath = argv[++i];
        else if (a == "--bt" && i + 1 < argc) btAddress = argv[++i];
        else pos.push_back(a);
    }
    if (pos.empty()) {
        std::fprintf(stderr, "usage: %s HOST [PORT] [--cert phone.pem --key phone.key] [--h264 clip.h264] [--bt AA:BB:CC:DD:EE:FF]\n", argv[0]);
        return 2;
    }
    const std::string host = pos[0];
    const std::string port = pos.size() > 1 ? pos[1] : std::to_string(kWirelessDefaultPort);

    PhoneSession::Config cfg;
    cfg.deviceName = "Coachman (PC)";
    cfg.bluetoothAddress = btAddress;
    if (!certPath.empty()) {
        cfg.certPem = readFile(certPath);
        cfg.keyPem = readFile(keyPath);
    } else {
        std::string err;
        if (!generateSelfSignedCertificate("Coachman", cfg.certPem, cfg.keyPem, err)) {
            std::fprintf(stderr, "certificate: %s\n", err.c_str());
            return 1;
        }
        std::printf("using a throwaway self-signed certificate (real cars will refuse it)\n");
    }

    std::vector<Bytes> clip;
    if (!clipPath.empty()) {
        const std::string raw = readFile(clipPath);
        clip = accessUnits(Bytes(raw.begin(), raw.end()));
        std::printf("loaded %zu frames from %s\n", clip.size(), clipPath.c_str());
    }

    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        std::fprintf(stderr, "cannot resolve %s\n", host.c_str());
        return 1;
    }
    const int fd = ::socket(res->ai_family, SOCK_STREAM, 0);
    if (::connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        std::perror("connect");
        return 1;
    }
    freeaddrinfo(res);

    bool alive = true;
    bool focused = false;
    PhoneSession::Callbacks cb;
    cb.send = [&](const Bytes &b) {
        size_t off = 0;
        while (alive && off < b.size()) {
            const ssize_t n = ::send(fd, b.data() + off, b.size() - off, MSG_NOSIGNAL);
            if (n <= 0)
                alive = false;
            else
                off += size_t(n);
        }
    };
    cb.log = [](const std::string &s) { std::printf("%s\n", s.c_str()); };
    cb.videoFocus = [&](bool f) { focused = f; };
    cb.touch = [](const TouchEvent &ev) {
        if (!ev.points.empty())
            std::printf("touch %d at %u,%u\n", int(ev.action), ev.points[0].x, ev.points[0].y);
    };
    PhoneSession session(cfg, cb);
    if (!session.start())
        return 1;

    size_t next = 0;
    bool configSent = false;
    const auto t0 = std::chrono::steady_clock::now();
    auto lastFrame = t0;
    auto lastTick = t0;

    while (alive && session.state() != PhoneSession::State::Failed && session.state() != PhoneSession::State::Closed) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 5) > 0) {
            uint8_t buf[65536];
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0)
                break;
            session.onBytes(buf, size_t(n));
        }
        // Once a second, as the app does: pings, and the waits for cars that stay silent.
        const auto tickNow = std::chrono::steady_clock::now();
        if (tickNow - lastTick >= std::chrono::seconds(1)) {
            lastTick = tickNow;
            session.tick(std::chrono::duration_cast<std::chrono::microseconds>(tickNow - t0).count());
        }

        if (clip.empty() || !focused || !session.canSendVideo())
            continue;
        const auto now = std::chrono::steady_clock::now();
        const int fps = session.videoConfig().framesPerSecond();
        if (now - lastFrame < std::chrono::microseconds(1000000 / fps))
            continue;
        lastFrame = now;

        const SplitAccessUnit au = splitAccessUnit(clip[next].data(), clip[next].size());
        if (!au.codecConfig.empty() && !configSent) {
            session.sendCodecConfig(au.codecConfig);
            configSent = true;
            continue; // wait for the ack window before the picture
        }
        const uint64_t ts = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(now - t0).count());
        if (session.sendVideoFrame(ts, au.picture.empty() ? clip[next] : au.picture))
            next = (next + 1) % clip.size();
    }

    std::printf("session ended: %s\n", PhoneSession::stateName(session.state()));
    ::close(fd);
    return session.state() == PhoneSession::State::Failed ? 1 : 0;
}
