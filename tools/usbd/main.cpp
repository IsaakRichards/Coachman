// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// coachman-usbd: the root helper for wired Android Auto.
//
// While wired mode is on, it replaces Sailfish's USB gadget with one the car
// recognises as an Android accessory, and relays the USB byte stream to the
// Coachman app over a Unix socket. Turning wired mode off gives the USB port
// back to usb-moded.
//
//   /run/coachman/usbd.ctl   line commands from the app:
//                              enable [direct|switch] | disable | status | probe
//                            replies/events:
//                              state <idle|waiting|connected|error> <detail>
//                              log <text>
//                              probe <line> ... probe-end
//   /run/coachman/usbd.data  raw Android Auto bytes, once the state is "connected"
//
// Backends:
//   ffs        FunctionFS: we answer the car's accessory requests ourselves.
//   accessory  the Android kernel's f_accessory driver (/dev/usb_accessory).
// Modes:
//   direct     show up as an accessory (18D1:2D00) from the start; most head
//              units then go straight to Android Auto.
//   switch     show up as the phone first and switch when the car asks (ffs only).
//
//   coachman-usbd [--backend auto|ffs|accessory] [--uid 100000] [--keep-usb-moded]
//   coachman-usbd --probe        print what this phone's kernel supports, then exit
#include "Gadget.h"
#include "Relay.h"

#include "coachman/Aoa.h"

#include <linux/usb/functionfs.h>
#include <poll.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/un.h>
#include <endian.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace coachman;

namespace {

volatile sig_atomic_t g_quit = 0;
void onSignal(int)
{
    g_quit = 1;
}

std::string shell(const std::string &cmd)
{
    std::string out;
    if (FILE *p = ::popen((cmd + " 2>/dev/null").c_str(), "r")) {
        char buf[512];
        while (std::fgets(buf, sizeof buf, p))
            out += buf;
        ::pclose(p);
    }
    while (!out.empty() && out.back() == '\n')
        out.pop_back();
    return out;
}

int listenUnix(const std::string &path)
{
    ::unlink(path.c_str());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", path.c_str());
    if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ::listen(fd, 2) != 0) {
        std::perror(path.c_str());
        std::exit(1);
    }
    ::chmod(path.c_str(), 0666); // access is checked per connection (SO_PEERCRED)
    return fd;
}

std::vector<std::string> probe()
{
    std::vector<std::string> r;
    utsname u{};
    ::uname(&u);
    r.push_back(std::string("kernel: ") + u.release + " " + u.machine);

    const bool configfs = gadget::exists(gadget::kRoot);
    r.push_back(std::string("configfs usb_gadget: ") + (configfs ? "yes" : "NO"));
    for (const auto &g : gadget::listDir(gadget::kRoot)) {
        std::string udc, vid, pid;
        const std::string base = std::string(gadget::kRoot) + "/" + g;
        gadget::readFile(base + "/UDC", udc);
        gadget::readFile(base + "/idVendor", vid);
        gadget::readFile(base + "/idProduct", pid);
        std::string fns;
        for (const auto &f : gadget::listDir(base + "/functions"))
            fns += (fns.empty() ? "" : ",") + f;
        r.push_back("  gadget " + g + " " + vid + ":" + pid + " udc=" + (udc.empty() ? "-" : udc) + " functions=" + fns);
    }
    for (const auto &udc : gadget::listDir("/sys/class/udc"))
        r.push_back("udc: " + udc + " state=" + gadget::udcState(udc));

    std::string fs;
    gadget::readFile("/proc/filesystems", fs);
    r.push_back(std::string("functionfs filesystem: ") + (fs.find("functionfs") != std::string::npos ? "yes" : "no"));
    r.push_back(std::string("/dev/usb_accessory: ") + (gadget::exists("/dev/usb_accessory") ? "yes" : "no"));

    const std::string cfg = shell("zcat /proc/config.gz | grep -E 'CONFIG_USB_(CONFIGFS_F_FS|FUNCTIONFS|CONFIGFS_F_ACC|CONFIGFS_UEVENT|CONFIGFS)='");
    if (cfg.empty()) {
        r.push_back("kernel config: /proc/config.gz not available");
    } else {
        size_t a = 0;
        while (a < cfg.size()) {
            const size_t b = cfg.find('\n', a);
            r.push_back("  " + cfg.substr(a, b == std::string::npos ? std::string::npos : b - a));
            if (b == std::string::npos)
                break;
            a = b + 1;
        }
    }

    if (configfs) {
        for (const char *type : {"ffs", "accessory"}) {
            gadget::Gadget g("coachman-probe");
            std::string err;
            const bool ok = g.create(aoa::kGoogleVendorId, aoa::kAccessoryProductId, type, "probe", "probe", err);
            r.push_back(std::string("can create '") + type + "' function: " + (ok ? "yes" : "no (" + err + ")"));
            g.destroy();
        }
    }
    r.push_back("usb-moded: " + shell("systemctl is-active usb-moded"));
    return r;
}

class Daemon
{
public:
    Daemon(std::string backend, uid_t uid, bool manageUsbModed)
        : m_backendPref(std::move(backend)), m_uid(uid), m_manageUsbModed(manageUsbModed)
    {
    }

    int run();

private:
    enum class State { Idle, Waiting, Connected, Error };

    void send(const std::string &line);
    void log(const std::string &text);
    void setState(State s, const std::string &detail);
    bool allowed(int fd);

    void handleControl(const std::string &line);
    bool enable(bool switchMode);
    void disable();
    bool startFfs(std::string &error);
    bool startAccessory(std::string &error);
    void handleEp0();
    void linkUp();
    void linkDown();
    void reenumerate();
    void acceptData();
    void checkRelay();
    void pollAccessory();

    std::string m_backendPref;
    uid_t m_uid;
    bool m_manageUsbModed;

    int m_ctlListen = -1, m_dataListen = -1, m_ctl = -1;
    std::string m_ctlBuf;
    State m_state = State::Idle;
    std::string m_stateDetail;

    gadget::Gadget m_gadget{"coachman"};
    gadget::Binding m_previous;
    bool m_havePrevious = false;
    bool m_stoppedUsbModed = false;
    std::string m_udc;
    std::string m_backend; // "ffs" or "accessory" while enabled
    bool m_switchMode = false;
    bool m_accessoryIds = true;

    const std::string m_ffsDir = "/run/coachman/ffs";
    bool m_mounted = false;
    int m_ep0 = -1, m_ep1 = -1, m_ep2 = -1, m_acc = -1;
    bool m_link = false;
    aoa::RequestHandler m_aoa;
    std::unique_ptr<Relay> m_relay;
};

void Daemon::send(const std::string &line)
{
    if (m_ctl < 0)
        return;
    const std::string l = line + "\n";
    if (::send(m_ctl, l.data(), l.size(), MSG_NOSIGNAL) < 0) {
        ::close(m_ctl);
        m_ctl = -1;
    }
}

void Daemon::log(const std::string &text)
{
    std::fprintf(stderr, "%s\n", text.c_str());
    send("log " + text);
}

void Daemon::setState(State s, const std::string &detail)
{
    static const char *names[] = {"idle", "waiting", "connected", "error"};
    m_state = s;
    m_stateDetail = detail;
    std::fprintf(stderr, "state %s %s\n", names[int(s)], detail.c_str());
    send(std::string("state ") + names[int(s)] + " " + detail);
}

bool Daemon::allowed(int fd)
{
    ucred cred{};
    socklen_t len = sizeof cred;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
        return false;
    return cred.uid == 0 || cred.uid == m_uid;
}

bool Daemon::enable(bool switchMode)
{
    disable();
    m_switchMode = switchMode;
    m_udc = gadget::firstUdc();
    if (m_udc.empty()) {
        setState(State::Error, "this phone has no USB device controller in /sys/class/udc");
        return false;
    }

    m_havePrevious = gadget::currentBinding(m_previous);
    if (m_manageUsbModed && shell("systemctl is-active usb-moded") == "active") {
        shell("systemctl stop usb-moded");
        m_stoppedUsbModed = true;
    }
    if (m_havePrevious)
        gadget::writeFile(std::string(gadget::kRoot) + "/" + m_previous.gadget + "/UDC", "");

    std::string err;
    bool ok = false;
    if (m_backendPref == "ffs" || m_backendPref == "auto") {
        ok = startFfs(err);
        if (!ok)
            log("FunctionFS: " + err);
    }
    if (!ok && (m_backendPref == "accessory" || m_backendPref == "auto")) {
        if (switchMode)
            log("the kernel accessory driver only supports direct mode; using direct");
        m_switchMode = false;
        ok = startAccessory(err);
        if (!ok)
            log("accessory driver: " + err);
    }
    if (!ok) {
        disable();
        setState(State::Error, "could not set up USB accessory mode: " + err);
        return false;
    }
    setState(State::Waiting, "plug the phone into the car (" + m_backend + ", " + (m_switchMode ? "switch" : "direct") + ")");
    return true;
}

bool Daemon::startFfs(std::string &error)
{
    m_backend = "ffs";
    m_accessoryIds = !m_switchMode;
    const uint16_t vid = m_accessoryIds ? aoa::kGoogleVendorId : (m_havePrevious ? m_previous.vendor : 0x2931);
    const uint16_t pid = m_accessoryIds ? aoa::kAccessoryProductId : (m_havePrevious ? m_previous.product : 0x0a02);
    if (!m_gadget.create(vid, pid, "ffs", "coachman", "COACHMAN0001", error))
        return false;

    ::mkdir("/run/coachman", 0755);
    ::mkdir(m_ffsDir.c_str(), 0755);
    if (::mount("coachman", m_ffsDir.c_str(), "functionfs", 0, nullptr) != 0) {
        error = std::string("mounting functionfs: ") + std::strerror(errno);
        m_gadget.destroy();
        return false;
    }
    m_mounted = true;

    m_ep0 = ::open((m_ffsDir + "/ep0").c_str(), O_RDWR | O_CLOEXEC);
    if (m_ep0 < 0) {
        error = std::string("opening ep0: ") + std::strerror(errno);
        return false;
    }
    Bytes desc = aoa::functionFsDescriptors(true);
    if (::write(m_ep0, desc.data(), desc.size()) != ssize_t(desc.size())) {
        // older kernels reject FUNCTIONFS_ALL_CTRL_RECIP; direct mode still works without it
        if (m_switchMode) {
            error = std::string("kernel does not pass accessory requests to FunctionFS: ") + std::strerror(errno);
            return false;
        }
        ::close(m_ep0);
        m_ep0 = ::open((m_ffsDir + "/ep0").c_str(), O_RDWR | O_CLOEXEC);
        desc = aoa::functionFsDescriptors(false);
        if (m_ep0 < 0 || ::write(m_ep0, desc.data(), desc.size()) != ssize_t(desc.size())) {
            error = std::string("writing descriptors: ") + std::strerror(errno);
            return false;
        }
        log("FunctionFS without control-request access (direct mode only)");
    }
    const Bytes strings = aoa::functionFsStrings("Android Accessory Interface");
    if (::write(m_ep0, strings.data(), strings.size()) != ssize_t(strings.size())) {
        error = std::string("writing strings: ") + std::strerror(errno);
        return false;
    }
    if (!m_gadget.bind(m_udc, error))
        return false;
    return true;
}

bool Daemon::startAccessory(std::string &error)
{
    m_backend = "accessory";
    if (!m_gadget.create(aoa::kGoogleVendorId, aoa::kAccessoryProductId, "accessory", "coachman", "COACHMAN0001", error))
        return false;
    if (!m_gadget.bind(m_udc, error))
        return false;
    return true;
}

void Daemon::disable()
{
    m_gadget.unbind(); // first, so blocked endpoint reads fail and the relay can stop
    linkDown();
    if (m_ep0 >= 0)
        ::close(m_ep0);
    m_ep0 = -1;
    m_gadget.unbind();
    if (m_mounted) {
        ::umount(m_ffsDir.c_str());
        m_mounted = false;
    }
    m_gadget.destroy();
    m_backend.clear();

    if (m_stoppedUsbModed) {
        shell("systemctl start usb-moded");
        m_stoppedUsbModed = false;
    } else if (m_havePrevious) {
        gadget::writeFile(std::string(gadget::kRoot) + "/" + m_previous.gadget + "/UDC", m_previous.udc);
    }
    m_havePrevious = false;
    if (m_state != State::Error)
        setState(State::Idle, "USB port handed back to Sailfish");
}

void Daemon::linkUp()
{
    if (m_link)
        return;
    if (m_backend == "ffs") {
        m_ep1 = ::open((m_ffsDir + "/ep1").c_str(), O_WRONLY | O_CLOEXEC);
        m_ep2 = ::open((m_ffsDir + "/ep2").c_str(), O_RDONLY | O_CLOEXEC);
        if (m_ep1 < 0 || m_ep2 < 0) {
            log(std::string("opening endpoints: ") + std::strerror(errno));
            return;
        }
    } else {
        m_acc = ::open("/dev/usb_accessory", O_RDWR | O_CLOEXEC);
        if (m_acc < 0) {
            log(std::string("opening /dev/usb_accessory: ") + std::strerror(errno));
            return;
        }
    }
    m_link = true;
    setState(State::Connected, "car connected over USB");
}

void Daemon::linkDown()
{
    if (m_relay)
        m_relay->stop();
    m_relay.reset(); // joins; endpoint reads fail once the link is gone
    for (int *fd : {&m_ep1, &m_ep2, &m_acc}) {
        if (*fd >= 0)
            ::close(*fd);
        *fd = -1;
    }
    if (m_link) {
        m_link = false;
        if (!m_backend.empty())
            setState(State::Waiting, "car disconnected");
    }
}

void Daemon::reenumerate()
{
    // Dropping off the bus and coming back is what a phone does after START,
    // and it makes the car begin a fresh Android Auto session. Unbinding first
    // also fails any endpoint read the relay is blocked in.
    m_gadget.unbind();
    linkDown();
    if (m_backend == "ffs" && m_switchMode)
        m_gadget.setIds(m_accessoryIds ? aoa::kGoogleVendorId : (m_havePrevious ? m_previous.vendor : 0x2931),
                        m_accessoryIds ? aoa::kAccessoryProductId : (m_havePrevious ? m_previous.product : 0x0a02));
    ::usleep(200 * 1000);
    std::string err;
    if (!m_gadget.bind(m_udc, err))
        setState(State::Error, err);
}

void Daemon::handleEp0()
{
    usb_functionfs_event events[4];
    const ssize_t n = ::read(m_ep0, events, sizeof events);
    if (n <= 0)
        return;
    for (ssize_t i = 0; i < n / ssize_t(sizeof events[0]); ++i) {
        const usb_functionfs_event &e = events[i];
        switch (e.type) {
        case FUNCTIONFS_ENABLE:
            linkUp();
            break;
        case FUNCTIONFS_DISABLE:
        case FUNCTIONFS_UNBIND:
            linkDown();
            break;
        case FUNCTIONFS_SETUP: {
            aoa::ControlRequest req;
            req.requestType = e.u.setup.bRequestType;
            req.request = e.u.setup.bRequest;
            req.value = le16toh(e.u.setup.wValue);
            req.index = le16toh(e.u.setup.wIndex);
            req.length = le16toh(e.u.setup.wLength);
            Bytes reply;
            char dummy = 0;
            switch (m_aoa.onSetup(req, reply)) {
            case aoa::RequestHandler::Action::Reply:
                if (::write(m_ep0, reply.data(), reply.size()) < 0)
                    log(std::string("ep0 reply: ") + std::strerror(errno));
                break;
            case aoa::RequestHandler::Action::ReadData: {
                std::vector<uint8_t> buf(req.length);
                const ssize_t r = ::read(m_ep0, buf.data(), buf.size());
                if (r > 0)
                    m_aoa.onData(req, buf.data(), size_t(r));
                break;
            }
            case aoa::RequestHandler::Action::Ack: {
                // a zero-length read completes the status stage
                const ssize_t r = ::read(m_ep0, &dummy, 0);
                if (r < 0)
                    log(std::string("ep0 ack: ") + std::strerror(errno));
                break;
            }
            case aoa::RequestHandler::Action::Stall: {
                // FunctionFS stalls when we do I/O in the wrong direction; the call is meant to fail
                const ssize_t r = req.isIn() ? ::read(m_ep0, &dummy, 0) : ::write(m_ep0, &dummy, 0);
                static_cast<void>(r);
                break;
            }
            }
            if (m_aoa.startRequested()) {
                m_aoa.clearStart();
                log("car asked for accessory mode: " + m_aoa.describe());
                m_accessoryIds = true;
                reenumerate();
            }
            break;
        }
        default:
            break;
        }
    }
}

void Daemon::pollAccessory()
{
    if (m_backend != "accessory")
        return;
    const bool configured = gadget::udcState(m_udc) == "configured";
    if (configured && !m_link)
        linkUp();
    else if (!configured && m_link)
        linkDown();
}

void Daemon::acceptData()
{
    const int fd = ::accept4(m_dataListen, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0)
        return;
    if (!allowed(fd) || !m_link || m_relay) {
        ::close(fd);
        return;
    }
    const int in = m_backend == "ffs" ? m_ep2 : m_acc;
    const int out = m_backend == "ffs" ? m_ep1 : m_acc;
    // f_accessory sends zero-length packets itself; with FunctionFS we avoid needing them.
    const size_t split = m_backend == "ffs" ? 512 : 0;
    m_relay.reset(new Relay(in, out, fd, [](const std::string &s) { std::fprintf(stderr, "relay: %s\n", s.c_str()); },
                            split));
    m_relay->start();
}

void Daemon::checkRelay()
{
    if (!m_relay || !m_relay->finished())
        return;
    std::fprintf(stderr, "relay ended (%zu bytes from car, %zu to car)\n", m_relay->bytesFromCar(), m_relay->bytesToCar());
    // The Android Auto session is over. Make the car start a new one.
    if (!m_backend.empty())
        reenumerate();
    else
        linkDown();
}

void Daemon::handleControl(const std::string &line)
{
    if (line.rfind("enable", 0) == 0) {
        enable(line.find("switch") != std::string::npos);
    } else if (line == "disable") {
        disable();
    } else if (line == "status") {
        static const char *names[] = {"idle", "waiting", "connected", "error"};
        send(std::string("state ") + names[int(m_state)] + " " + m_stateDetail);
    } else if (line == "probe") {
        for (const auto &l : probe())
            send("probe " + l);
        send("probe-end");
    } else {
        send("log unknown command: " + line);
    }
}

int Daemon::run()
{
    ::mkdir("/run/coachman", 0755);
    m_ctlListen = listenUnix("/run/coachman/usbd.ctl");
    m_dataListen = listenUnix("/run/coachman/usbd.data");
    std::fprintf(stderr, "coachman-usbd ready\n");

    while (!g_quit) {
        std::vector<pollfd> fds = {{m_ctlListen, POLLIN, 0}, {m_dataListen, POLLIN, 0}};
        if (m_ctl >= 0)
            fds.push_back({m_ctl, POLLIN, 0});
        if (m_ep0 >= 0)
            fds.push_back({m_ep0, POLLIN, 0});

        const int r = ::poll(fds.data(), fds.size(), 500);
        if (r < 0 && errno != EINTR)
            break;

        for (const pollfd &p : fds) {
            if (!(p.revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            if (p.fd == m_ctlListen) {
                const int fd = ::accept4(m_ctlListen, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd >= 0 && allowed(fd)) {
                    if (m_ctl >= 0)
                        ::close(m_ctl);
                    m_ctl = fd;
                    m_ctlBuf.clear();
                } else if (fd >= 0) {
                    ::close(fd);
                }
            } else if (p.fd == m_dataListen) {
                acceptData();
            } else if (p.fd == m_ctl) {
                char buf[512];
                const ssize_t n = ::recv(m_ctl, buf, sizeof buf, 0);
                if (n <= 0) {
                    ::close(m_ctl);
                    m_ctl = -1;
                    continue;
                }
                m_ctlBuf.append(buf, size_t(n));
                size_t nl;
                while ((nl = m_ctlBuf.find('\n')) != std::string::npos) {
                    std::string line = m_ctlBuf.substr(0, nl);
                    m_ctlBuf.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    handleControl(line);
                }
            } else if (p.fd == m_ep0) {
                handleEp0();
            }
        }
        pollAccessory();
        checkRelay();
    }

    disable();
    ::unlink("/run/coachman/usbd.ctl");
    ::unlink("/run/coachman/usbd.data");
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    std::string backend = "auto";
    uid_t uid = 100000; // Sailfish OS's defaultuser
    bool manageUsbModed = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--probe") {
            for (const auto &l : probe())
                std::printf("%s\n", l.c_str());
            return 0;
        } else if (a == "--backend" && i + 1 < argc) {
            backend = argv[++i];
        } else if (a == "--uid" && i + 1 < argc) {
            uid = uid_t(std::strtoul(argv[++i], nullptr, 10));
        } else if (a == "--keep-usb-moded") {
            manageUsbModed = false;
        } else {
            std::fprintf(stderr, "usage: %s [--probe] [--backend auto|ffs|accessory] [--uid N] [--keep-usb-moded]\n", argv[0]);
            return 2;
        }
    }
    if (::geteuid() != 0) {
        std::fprintf(stderr, "coachman-usbd needs root (it reconfigures the USB port)\n");
        return 1;
    }
    signal(SIGTERM, onSignal);
    signal(SIGINT, onSignal);
    signal(SIGPIPE, SIG_IGN);
    Daemon d(backend, uid, manageUsbModed);
    return d.run();
}
