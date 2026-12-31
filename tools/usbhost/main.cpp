// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// coachman-usbhost: a pretend car on the end of a USB cable. Plug the phone
// (running Coachman in wired mode) into a Linux PC and run this; it plays the
// head unit side just like the car would.
//
//   sudo ./coachman-usbhost [--switch VID:PID] [--save got.h264] [--save-audio got.pcm] [--save-speech speech.pcm] [--wait 60]
//
// Without --switch it waits for a device that is already an Android accessory
// (18D1:2D00/2D01), which is how Coachman's "direct" mode shows up.
// With --switch it first sends the accessory requests to the given device,
// the way most cars do, and waits for it to come back as an accessory.
//
// Uses the kernel's usbfs directly (/dev/bus/usb), so no libusb is needed.
#include "FakeHeadUnit.h"

#include "coachman/Aoa.h"

#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace coachman;

namespace {

std::atomic<bool> g_quit{false};
void onSignal(int)
{
    g_quit = true;
}

std::string readSys(const std::string &path)
{
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

struct Found
{
    std::string node; // /dev/bus/usb/BBB/DDD
    uint16_t vid = 0, pid = 0;
};

bool findDevice(bool wantAccessory, uint16_t vid, uint16_t pid, Found &out)
{
    std::FILE *p = ::popen("ls /sys/bus/usb/devices", "r");
    if (!p)
        return false;
    char name[256];
    bool found = false;
    while (!found && std::fgets(name, sizeof name, p)) {
        std::string n(name);
        n.erase(n.find_last_not_of("\n") + 1);
        const std::string base = "/sys/bus/usb/devices/" + n;
        const std::string v = readSys(base + "/idVendor"), d = readSys(base + "/idProduct");
        if (v.empty() || d.empty())
            continue;
        const uint16_t dv = uint16_t(std::strtoul(v.c_str(), nullptr, 16));
        const uint16_t dp = uint16_t(std::strtoul(d.c_str(), nullptr, 16));
        const bool match = wantAccessory ? aoa::isAccessory(dv, dp) : (dv == vid && dp == pid);
        if (!match)
            continue;
        char node[64];
        std::snprintf(node, sizeof node, "/dev/bus/usb/%03d/%03d", std::atoi(readSys(base + "/busnum").c_str()),
                      std::atoi(readSys(base + "/devnum").c_str()));
        out = {node, dv, dp};
        found = true;
    }
    ::pclose(p);
    return found;
}

int control(int fd, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len)
{
    usbdevfs_ctrltransfer c{};
    c.bRequestType = type;
    c.bRequest = req;
    c.wValue = value;
    c.wIndex = index;
    c.wLength = len;
    c.timeout = 1000;
    c.data = data;
    return ::ioctl(fd, USBDEVFS_CONTROL, &c);
}

bool switchToAccessory(const std::string &node)
{
    const int fd = ::open(node.c_str(), O_RDWR);
    if (fd < 0) {
        std::perror(node.c_str());
        return false;
    }
    uint8_t ver[2] = {0, 0};
    if (control(fd, aoa::kDirIn | aoa::kRequestTypeVendor, aoa::kReqGetProtocol, 0, 0, ver, 2) < 0) {
        std::fprintf(stderr, "the phone did not answer GET_PROTOCOL (%s)\n", std::strerror(errno));
        ::close(fd);
        return false;
    }
    std::printf("phone speaks accessory protocol %d\n", ver[0] | (ver[1] << 8));
    const char *strings[aoa::StringCount] = {"Android", "Android Auto", "Android Auto", "2.0.1",
                                             "https://github.com/IsaakRichards/Coachman", "COACHMANHU01"};
    for (int i = 0; i < aoa::StringCount; ++i) {
        std::string s(strings[i]);
        if (control(fd, aoa::kRequestTypeVendor, aoa::kReqSendString, 0, uint16_t(i), &s[0], uint16_t(s.size() + 1)) < 0)
            std::fprintf(stderr, "SEND_STRING %d failed (%s)\n", i, std::strerror(errno));
    }
    if (control(fd, aoa::kRequestTypeVendor, aoa::kReqStart, 0, 0, nullptr, 0) < 0)
        std::fprintf(stderr, "START: %s (the phone may already be re-connecting)\n", std::strerror(errno));
    ::close(fd);
    return true;
}

int bulk(int fd, uint8_t ep, void *data, unsigned len, unsigned timeoutMs)
{
    usbdevfs_bulktransfer b{};
    b.ep = ep;
    b.len = len;
    b.timeout = timeoutMs;
    b.data = data;
    return ::ioctl(fd, USBDEVFS_BULK, &b);
}

} // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    uint16_t switchVid = 0, switchPid = 0;
    std::string savePath, audioPath, speechPath;
    int waitSeconds = 60;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--switch" && i + 1 < argc) {
            const std::string id = argv[++i];
            const size_t colon = id.find(':');
            switchVid = uint16_t(std::strtoul(id.substr(0, colon).c_str(), nullptr, 16));
            switchPid = colon == std::string::npos ? 0 : uint16_t(std::strtoul(id.substr(colon + 1).c_str(), nullptr, 16));
        } else if (a == "--save" && i + 1 < argc) {
            savePath = argv[++i];
        } else if (a == "--save-audio" && i + 1 < argc) {
            audioPath = argv[++i];
        } else if (a == "--save-speech" && i + 1 < argc) {
            speechPath = argv[++i];
        } else if (a == "--wait" && i + 1 < argc) {
            waitSeconds = std::atoi(argv[++i]);
        } else {
            std::fprintf(stderr, "usage: %s [--switch VID:PID] [--save got.h264] [--save-audio got.pcm] [--save-speech speech.pcm] [--wait SECONDS]\n", argv[0]);
            return 2;
        }
    }
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);

    Found dev;
    if (switchVid) {
        if (!findDevice(false, switchVid, switchPid, dev)) {
            std::fprintf(stderr, "no device %04x:%04x found (see lsusb)\n", switchVid, switchPid);
            return 1;
        }
        std::printf("asking %s to switch to accessory mode\n", dev.node.c_str());
        if (!switchToAccessory(dev.node))
            return 1;
    }

    std::printf("waiting for an Android accessory (18d1:2d00) on USB...\n");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
    while (!findDevice(true, 0, 0, dev)) {
        if (g_quit || std::chrono::steady_clock::now() > deadline) {
            std::fprintf(stderr, "no accessory appeared. Is wired mode on in Coachman?\n");
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // let udev finish with the node
    std::printf("found accessory %04x:%04x at %s\n", dev.vid, dev.pid, dev.node.c_str());

    const int fd = ::open(dev.node.c_str(), O_RDWR);
    if (fd < 0) {
        std::perror(dev.node.c_str());
        std::fprintf(stderr, "run with sudo, or add a udev rule for 18d1:2d00\n");
        return 1;
    }

    // usbfs gives the device descriptor (18 bytes) followed by the configuration descriptors
    std::vector<uint8_t> desc(65536);
    const ssize_t dn = ::read(fd, desc.data(), desc.size());
    aoa::BulkEndpoints eps;
    if (dn <= 18 || !aoa::findBulkEndpoints(desc.data() + 18, size_t(dn - 18), eps)) {
        std::fprintf(stderr, "the accessory has no bulk endpoints\n");
        return 1;
    }
    std::printf("interface %u: bulk in 0x%02x, out 0x%02x, %u-byte packets\n", eps.interfaceNumber, eps.in, eps.out,
                eps.maxPacket);

    usbdevfs_ioctl detach{};
    detach.ifno = eps.interfaceNumber;
    detach.ioctl_code = USBDEVFS_DISCONNECT;
    ::ioctl(fd, USBDEVFS_IOCTL, &detach); // fine if no driver was attached
    unsigned ifno = eps.interfaceNumber;
    if (::ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifno) != 0) {
        std::perror("claiming the interface");
        return 1;
    }

    std::mutex lock;
    std::deque<Bytes> inbox;
    std::atomic<bool> linkDead{false};
    std::thread reader([&] {
        std::vector<uint8_t> buf(16384);
        while (!g_quit && !linkDead) {
            const int n = bulk(fd, eps.in, buf.data(), unsigned(buf.size()), 200);
            if (n > 0) {
                std::lock_guard<std::mutex> g(lock);
                inbox.emplace_back(buf.begin(), buf.begin() + n);
            } else if (n < 0 && errno != ETIMEDOUT) {
                std::fprintf(stderr, "reading from the phone: %s\n", std::strerror(errno));
                linkDead = true;
            }
        }
    });

    std::string err;
    FakeHeadUnit::Options opt;
    if (!generateSelfSignedCertificate("Coachman USB Test Head Unit", opt.certPem, opt.keyPem, err)) {
        std::fprintf(stderr, "certificate: %s\n", err.c_str());
        return 1;
    }
    std::ofstream save;
    if (!savePath.empty())
        save.open(savePath, std::ios::binary | std::ios::trunc);

    FakeHeadUnit hu(
        opt,
        [&](const Bytes &b) {
            size_t off = 0;
            while (off < b.size() && !linkDead) {
                size_t n = std::min<size_t>(16384, b.size() - off);
                // never end a transfer on a full packet; the phone's read would wait for more
                if (n % eps.maxPacket == 0 && n > 1)
                    --n;
                if (bulk(fd, eps.out, const_cast<uint8_t *>(b.data() + off), unsigned(n), 2000) < 0) {
                    std::fprintf(stderr, "writing to the phone: %s\n", std::strerror(errno));
                    linkDead = true;
                    return;
                }
                off += n;
            }
        },
        [](const std::string &s) { std::printf("  %s\n", s.c_str()); });
    if (save.is_open())
        hu.setVideoSink([&](const uint8_t *d, size_t n) { save.write(reinterpret_cast<const char *>(d), long(n)); });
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
    while (!g_quit && !linkDead) {
        std::deque<Bytes> batch;
        {
            std::lock_guard<std::mutex> g(lock);
            batch.swap(inbox);
        }
        for (const Bytes &b : batch)
            hu.onBytes(b.data(), b.size());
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
        if (batch.empty())
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    linkDead = true;
    reader.join();
    ::ioctl(fd, USBDEVFS_RELEASEINTERFACE, &ifno);
    ::close(fd);
    std::printf("done: %d frames received%s%s\n", hu.stats().frames, hu.stats().error.empty() ? "" : " — ",
                hu.stats().error.c_str());
    if (save.is_open())
        std::printf("video saved to %s (play it with: ffplay %s)\n", savePath.c_str(), savePath.c_str());
    if (sound.is_open())
        std::printf("music saved to %s (play it with: ffplay -f s16le -ar 48000 -ac 2 %s)\n", audioPath.c_str(), audioPath.c_str());
    if (speech.is_open())
        std::printf("speech saved to %s (play it with: ffplay -f s16le -ar 16000 -ac 1 %s)\n", speechPath.c_str(), speechPath.c_str());
    return hu.stats().error.empty() ? 0 : 1;
}
