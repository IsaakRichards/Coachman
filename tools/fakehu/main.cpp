// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// coachman-fakehu: a pretend car on your PC. Listens on TCP (default 5288),
// lets Coachman (on the phone, or coachman-phone on the PC) connect, runs the
// full Android Auto handshake and acknowledges video. Optionally writes the
// received H.264 to a file you can play with `ffplay out.h264`, the music to one
// for `ffplay -f s16le -ar 48000 -ac 2 out.pcm`, and (separately) the spoken
// directions for `ffplay -f s16le -ar 16000 -ac 1 speech.pcm` — so you can hear
// whether the music was turned down while the directions played.
//
//   coachman-fakehu [--port 5288] [--save out.h264] [--save-audio out.pcm] [--save-speech speech.pcm] [--reject-cert] [--720p|--1080p] [--no-focus] [--honda] [--input]
//
// --no-focus never answers the phone's request to be shown.
// --honda    offers sensors and Bluetooth, and shows the phone only once it has said over
//            Bluetooth which phone it is, as a 2016 Honda Accord seems to.
//
// With --input it reads the driver's hands from its standard input, a line each:
// "down|move|up <x> <y>", or "key <Android keycode>".
#include "FakeHeadUnit.h"

#include "coachman/Ids.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using namespace coachman;

static bool writeAll(int fd, const Bytes &b)
{
    size_t off = 0;
    while (off < b.size()) {
        const ssize_t n = ::send(fd, b.data() + off, b.size() - off, MSG_NOSIGNAL);
        if (n <= 0)
            return false;
        off += size_t(n);
    }
    return true;
}

// One line of --input.
static void act(FakeHeadUnit &hu, const std::string &line)
{
    char what[8];
    unsigned x = 0, y = 0;
    const int n = std::sscanf(line.c_str(), "%7s %u %u", what, &x, &y);
    if (!hu.stats().bindingRequested || n < 2)
        return;
    const std::string w = what;
    if (w == "key") {
        hu.sendKey(x, true);
        hu.sendKey(x, false);
    } else if (n == 3 && (w == "down" || w == "move" || w == "up")) {
        hu.sendTouch(x, y, w == "down" ? TouchEvent::Action::Press : w == "up" ? TouchEvent::Action::Release
                                                                                : TouchEvent::Action::Drag);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    uint16_t port = kWirelessDefaultPort;
    std::string savePath, audioPath, speechPath;
    bool input = false;
    std::string typed;
    FakeHeadUnit::Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--port" && i + 1 < argc)
            port = uint16_t(std::stoi(argv[++i]));
        else if (a == "--save" && i + 1 < argc)
            savePath = argv[++i];
        else if (a == "--save-audio" && i + 1 < argc)
            audioPath = argv[++i];
        else if (a == "--save-speech" && i + 1 < argc)
            speechPath = argv[++i];
        else if (a == "--input")
            input = true;
        else if (a == "--reject-cert")
            opt.rejectPhoneCertificate = true;
        else if (a == "--720p")
            opt.resolution = kRes720p;
        else if (a == "--1080p")
            opt.resolution = kRes1080p;
        else if (a == "--no-focus")
            opt.grantsVideoFocus = false;
        else if (a == "--honda")
            opt.waitsForPhoneBluetooth = true;
        else {
            std::fprintf(stderr, "usage: %s [--port N] [--save out.h264] [--save-audio out.pcm] [--save-speech speech.pcm] [--reject-cert] [--720p|--1080p] [--no-focus] [--honda] [--input]\n", argv[0]);
            return 2;
        }
    }

    std::string err;
    if (!generateSelfSignedCertificate("Coachman Test Head Unit", opt.certPem, opt.keyPem, err)) {
        std::fprintf(stderr, "certificate: %s\n", err.c_str());
        return 1;
    }

    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    const int one = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (::bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0 || ::listen(srv, 1) != 0) {
        std::perror("listen");
        return 1;
    }
    std::printf("fake head unit listening on port %u — point Coachman at this PC's IP\n", unsigned(port));

    for (;;) {
        sockaddr_in peer{};
        socklen_t plen = sizeof peer;
        const int fd = ::accept(srv, reinterpret_cast<sockaddr *>(&peer), &plen);
        if (fd < 0)
            continue;
        std::printf("phone connected from %s\n", inet_ntoa(peer.sin_addr));

        std::ofstream save;
        if (!savePath.empty())
            save.open(savePath, std::ios::binary | std::ios::trunc);

        bool alive = true;
        FakeHeadUnit hu(opt, [&](const Bytes &b) { alive = alive && writeAll(fd, b); },
                        [](const std::string &s) { std::printf("  %s\n", s.c_str()); });
        if (save.is_open())
            hu.setVideoSink([&](const uint8_t *d, size_t n) { save.write(reinterpret_cast<const char *>(d), long(n)).flush(); });
        std::ofstream sound;
        if (!audioPath.empty()) {
            sound.open(audioPath, std::ios::binary | std::ios::trunc);
            hu.setAudioSink([&](const uint8_t *d, size_t n) { sound.write(reinterpret_cast<const char *>(d), long(n)); });
        }
        std::ofstream speech;
        if (!speechPath.empty()) {
            speech.open(speechPath, std::ios::binary | std::ios::trunc);
            hu.setSpeechSink([&](const uint8_t *d, size_t n) { speech.write(reinterpret_cast<const char *>(d), long(n)); });
        }
        hu.start();

        int lastFrames = 0;
        auto lastPing = std::chrono::steady_clock::now();
        while (alive) {
            pollfd p[2] = {{fd, POLLIN, 0}, {input ? 0 : -1, POLLIN, 0}};
            ::poll(p, 2, 1000);
            if (p[1].revents) {
                char buf[512];
                const ssize_t n = ::read(0, buf, sizeof buf);
                if (n <= 0)
                    input = false;
                else
                    typed.append(buf, size_t(n));
                for (size_t nl; (nl = typed.find('\n')) != std::string::npos; typed.erase(0, nl + 1))
                    act(hu, typed.substr(0, nl));
            }
            if (p[0].revents) {
                uint8_t buf[65536];
                const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
                if (n <= 0)
                    break;
                hu.onBytes(buf, size_t(n));
            }
            const auto &st = hu.stats();
            if (st.frames != lastFrames && (st.frames % 30 == 0 || lastFrames == 0)) {
                std::printf("  video: %d frames, %zu KiB\n", st.frames, st.videoBytes / 1024);
                lastFrames = st.frames;
            }
            const auto now = std::chrono::steady_clock::now();
            if (st.tlsEstablished && now - lastPing > std::chrono::seconds(5)) {
                hu.sendPing(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
                lastPing = now;
            }
            if (!st.error.empty() || st.shutdown)
                break;
        }
        if (save.is_open())
            std::printf("video saved to %s (play it with: ffplay %s)\n", savePath.c_str(), savePath.c_str());
        if (sound.is_open())
            std::printf("music saved to %s (play it with: ffplay -f s16le -ar 48000 -ac 2 %s)\n", audioPath.c_str(), audioPath.c_str());
        if (speech.is_open())
            std::printf("speech saved to %s (play it with: ffplay -f s16le -ar 16000 -ac 1 %s)\n", speechPath.c_str(), speechPath.c_str());
        std::printf("phone disconnected (%d frames received)%s%s\n", hu.stats().frames,
                    hu.stats().error.empty() ? "" : " — ", hu.stats().error.c_str());
        ::close(fd);
    }
}
