// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// coachman-usbd: the root helper for wired Android Auto.
//
// While wired mode is on, it turns Sailfish's USB gadget into one the car
// recognises as an Android accessory (see Gadget.h), and relays the USB byte stream to the
// Coachman app over a Unix socket. Turning wired mode off gives the USB port
// back to usb-moded.
//
//   /run/coachman/usbd.ctl   line commands from the app:
//                              enable [direct|switch] | disable | status | probe
//                              hold (after this session, ignore the car until it is
//                              unplugged) | resume
//                              wifi-on | wifi-join <connman service> <hex passphrase>
//                              contacts (stream the user's contacts: see sendContacts)
//                            replies/events:
//                              state <idle|waiting|connected|error|stopped> <detail>
//                              log <text>
//                              wifi ok | wifi error <text>
//                              probe <line> ... probe-end
//   /run/coachman/usbd.data  raw Android Auto bytes, once the state is "connected"
//
// Backends:
//   ffs        FunctionFS: we answer the car's accessory requests ourselves.
//   accessory  the Android kernel's f_accessory driver (/dev/usb_accessory).
// Modes:
//   switch     show up as the phone first and switch when the car asks, as an
//              Android phone does (ffs only).
//   direct     show up as an accessory (18D1:2D00) from the start.
// If the car says nothing in one mode, the other is tried (see LinkWatch.h).
//
//   coachman-usbd [--backend auto|ffs|accessory] [--uid 100000] [--keep-usb-moded]
//   coachman-usbd --probe        print what this phone's kernel supports, then exit
#include "Gadget.h"
#include "LinkWatch.h"
#include "Relay.h"

#include "coachman/Aoa.h"

#include <grp.h>
#include <pwd.h>
#include <sqlite3.h>
#include <linux/usb/functionfs.h>
#include <poll.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <endian.h>
#include <fcntl.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <chrono>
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

// Runs dbus-send as root with the group "privileged", which ConnMan requires of
// whoever changes or joins a network. Returns its pid; its output goes to *output.
pid_t connmanCall(const std::vector<std::string> &args, int *output)
{
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0)
        return -1;
    const group *g = ::getgrnam("privileged");
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(fds[1], 1);
        ::dup2(fds[1], 2);
        if (g && ::setgid(g->gr_gid) != 0)
            ::_exit(126);
        std::vector<char *> argv;
        for (const auto &a : args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp("dbus-send", argv.data());
        ::_exit(127);
    }
    ::close(fds[1]);
    if (pid < 0) {
        ::close(fds[0]);
        return -1;
    }
    *output = fds[0];
    return pid;
}

// Waits for connmanCall(); returns "" on success, else why not.
std::string connmanResult(pid_t pid, int output)
{
    std::string text;
    char buf[512];
    ssize_t n;
    while ((n = ::read(output, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0)
            text.append(buf, size_t(n));
    ::close(output);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return std::string();
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
        return "dbus-send is not installed";
    for (char &c : text)
        if (c == '\n' || c == '\r')
            c = ' ';
    return text.empty() ? "dbus-send failed" : text;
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
        const std::string base = gadget::kRoot + "/" + g;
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
            std::string err;
            const bool ok = gadget::hasFunction(type, err);
            r.push_back(std::string("can create '") + type + "' function: " + (ok ? "yes" : "no (" + err + ")"));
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
    enum class State { Idle, Waiting, Connected, Error, Stopped };

    void send(const std::string &line);
    void log(const std::string &text);
    void setState(State s, const std::string &detail);
    bool allowed(int fd);

    void handleControl(const std::string &line);
    bool enable(bool switchMode);
    void disable();
    bool startFfs(std::string &error);
    bool startAccessory(std::string &error);
    void stopBackend();
    void watchPort();
    void wifiJoin(const std::string &args);
    void netFix(const std::string &ipArg);
    void sendContacts();
    void pollWifi();
    bool makeGadget(uint16_t vendor, uint16_t product, const char *type, std::string &error);
    void handleEp0();
    void linkUp();
    void linkDown();
    void reenumerate();
    void acceptData();
    void checkRelay();
    void watchLink();
    void hold();
    bool asAccessory() const { return m_watch.accessoryIds() && !(m_hold && m_canSwitch); }
    const char *identity() const { return m_watch.accessoryIds() ? "an accessory" : "a phone"; }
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
    std::string m_portState; // last logged
    pid_t m_wifiPid = -1;    // the running "Connect" call
    int m_wifiOut = -1;
    std::string m_backend; // "ffs" or "accessory" while enabled
    bool m_switchMode = false;
    bool m_canSwitch = false; // the kernel passes us the car's accessory requests
    LinkWatch m_watch;
    bool m_hold = false; // the user stopped: be a plain phone to the car until unplugged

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
    static const char *names[] = {"idle", "waiting", "connected", "error", "stopped"};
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
    m_hold = false;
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
    m_portState.clear();

    m_canSwitch = false;
    m_watch.enable(switchMode, switchMode);

    std::string err;
    bool ok = false;
    if (m_backendPref == "ffs" || m_backendPref == "auto") {
        ok = startFfs(err);
        if (!ok) {
            log("FunctionFS: " + err);
            stopBackend();
        }
    }
    if (!ok && (m_backendPref == "accessory" || m_backendPref == "auto")) {
        if (switchMode)
            log("the kernel accessory driver only supports direct mode; using direct");
        m_switchMode = m_canSwitch = false;
        ok = startAccessory(err);
        if (!ok)
            log("accessory driver: " + err);
    }
    if (!ok) {
        disable();
        setState(State::Error, "could not set up USB accessory mode: " + err);
        return false;
    }
    m_watch.enable(m_switchMode, m_canSwitch);
    setState(State::Waiting, "plug the phone into the car (" + m_backend + ", " + (m_switchMode ? "switch" : "direct") + ")");
    return true;
}

bool Daemon::makeGadget(uint16_t vendor, uint16_t product, const char *type, std::string &error)
{
    if (!m_gadget.create(vendor, product, type, "coachman", "COACHMAN0001", error))
        return false;
    log(m_gadget.adopted().empty() ? "using a USB gadget of our own"
                                   : "using the phone's own USB gadget '" + m_gadget.adopted() + "'");
    return true;
}

bool Daemon::startFfs(std::string &error)
{
    m_backend = "ffs";
    m_canSwitch = true;
    const bool accessory = !m_switchMode;
    const uint16_t vid = accessory ? aoa::kGoogleVendorId : (m_havePrevious ? m_previous.vendor : 0x2931);
    const uint16_t pid = accessory ? aoa::kAccessoryProductId : (m_havePrevious ? m_previous.product : 0x0a02);
    if (!makeGadget(vid, pid, "ffs", error))
        return false;

    ::mkdir("/run/coachman", 0755);
    ::mkdir(m_ffsDir.c_str(), 0755);
    ::umount(m_ffsDir.c_str()); // left by a crash; fails harmlessly otherwise
    if (::mount("coachman", m_ffsDir.c_str(), "functionfs", 0, nullptr) != 0) {
        error = std::string("mounting functionfs: ") + std::strerror(errno);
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
        m_canSwitch = false;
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
    if (!makeGadget(aoa::kGoogleVendorId, aoa::kAccessoryProductId, "accessory", error))
        return false;
    if (!m_gadget.bind(m_udc, error))
        return false;
    return true;
}

void Daemon::stopBackend()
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
    m_gadget.destroy(); // puts Sailfish's gadget back as it was
    m_backend.clear();
}

void Daemon::disable()
{
    stopBackend();
    if (m_stoppedUsbModed) {
        shell("systemctl start usb-moded");
        m_stoppedUsbModed = false;
    } else if (m_havePrevious) {
        gadget::writeFile(gadget::kRoot + "/" + m_previous.gadget + "/UDC", m_previous.udc);
    }
    m_havePrevious = false;
    if (m_state != State::Error)
        setState(State::Idle, "USB port handed back to Sailfish");
}

void Daemon::linkUp()
{
    if (m_link || m_hold)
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
    log(std::string("the car sees ") + identity());
    setState(State::Connected, "car connected over USB");
}

void Daemon::linkDown()
{
    if (m_relay)
        m_relay->stop();
    const bool relayed = bool(m_relay);
    const size_t fromCar = relayed ? m_relay->bytesFromCar() : 0;
    const size_t toCar = relayed ? m_relay->bytesToCar() : 0;
    m_relay.reset(); // joins; endpoint reads fail once the link is gone
    m_watch.linkLost();
    if (relayed)
        log("link ended: " + std::to_string(fromCar) + " bytes from the car, " + std::to_string(toCar) + " to it");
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
    if (m_backend == "ffs" && m_canSwitch)
        m_gadget.setIds(asAccessory() ? aoa::kGoogleVendorId : (m_havePrevious ? m_previous.vendor : 0x2931),
                        asAccessory() ? aoa::kAccessoryProductId : (m_havePrevious ? m_previous.product : 0x0a02));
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
            switch (m_hold ? aoa::RequestHandler::Action::Stall : m_aoa.onSetup(req, reply)) {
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
                m_watch.accessoryRequested();
                reenumerate();
            }
            break;
        }
        default:
            break;
        }
    }
}

// Logs how far the car gets: "not attached" or "powered" means it never talked
// to the phone, "configured" means it accepted the phone as a USB device.
void Daemon::watchPort()
{
    if (m_backend.empty())
        return;
    const std::string state = gadget::udcState(m_udc);
    if (state == m_portState || state.empty())
        return;
    m_portState = state;
    std::string speed;
    gadget::readFile("/sys/class/udc/" + m_udc + "/current_speed", speed);
    log("port: " + state + (speed.empty() || speed == "UNKNOWN" ? "" : " (" + speed + ")"));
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
    // f_accessory sends zero-length packets itself; with FunctionFS the relay does.
    const size_t packet = m_backend == "ffs" ? 512 : 0;
    m_relay.reset(new Relay(in, out, fd, [](const std::string &s) { std::fprintf(stderr, "relay: %s\n", s.c_str()); },
                            packet));
    m_relay->start();
}

void Daemon::checkRelay()
{
    if (!m_relay || !m_relay->finished())
        return;
    std::fprintf(stderr, "relay ended (%zu bytes from car, %zu to car)\n", m_relay->bytesFromCar(), m_relay->bytesToCar());
    // The Android Auto session is over. Make the car start a new one.
    m_watch.sessionEnded(m_relay->bytesFromCar() > 0);
    if (m_hold) {
        hold();
        return;
    }
    if (!m_backend.empty())
        reenumerate();
    else
        linkDown();
}

void Daemon::hold()
{
    m_hold = true;
    if (m_backend.empty() || m_state == State::Stopped)
        return;
    reenumerate();
    if (m_state != State::Error)
        setState(State::Stopped, "stopped until you unplug the phone or tap Connect again");
}

void Daemon::watchLink()
{
    if (m_backend.empty())
        return;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    switch (m_watch.poll(now, m_portState != "not attached", bool(m_relay),
                         m_relay ? m_relay->bytesFromCar() : 0)) {
    case LinkWatch::Action::None:
        break;
    case LinkWatch::Action::Retry:
        log(std::string("the car accepted the phone but has said nothing; reconnecting as ") + identity() + " (try "
            + std::to_string(m_watch.retries()) + " of " + std::to_string(LinkWatch::kMaxRetries) + ")");
        reenumerate();
        break;
    case LinkWatch::Action::GiveUp:
        log("the car still says nothing; unplug the phone, restart the car's screen and try again");
        break;
    case LinkWatch::Action::Unplugged:
        m_hold = false;
        reenumerate(); // show the preferred identity again for the next plug-in
        if (m_state == State::Stopped)
            setState(State::Waiting, "plug the phone into the car");
        break;
    }
}

void Daemon::handleControl(const std::string &line)
{
    if (line.rfind("enable", 0) == 0) {
        enable(line.find("switch") != std::string::npos);
    } else if (line == "hold") {
        // The app closes its end next, which ends the relay once all it sent is out.
        m_hold = true;
        if (!m_relay)
            hold();
    } else if (line == "resume") {
        if (m_hold && !m_backend.empty()) {
            m_hold = false;
            setState(State::Waiting, "reconnecting to the car");
            reenumerate();
        }
    } else if (line == "disable") {
        disable();
    } else if (line == "status") {
        static const char *names[] = {"idle", "waiting", "connected", "error", "stopped"};
        send(std::string("state ") + names[int(m_state)] + " " + m_stateDetail);
    } else if (line == "probe") {
        for (const auto &l : probe())
            send("probe " + l);
        send("probe-end");
    } else if (line == "wifi-on") {
        int out;
        const pid_t pid = connmanCall({"dbus-send", "--system", "--print-reply", "--reply-timeout=3000",
                                       "--dest=net.connman", "/net/connman/technology/wifi",
                                       "net.connman.Technology.SetProperty", "string:Powered",
                                       "variant:boolean:true"}, &out);
        if (pid > 0) // it fails with "already enabled" when Wi-Fi is on, which is fine
            connmanResult(pid, out);
    } else if (line.rfind("wifi-join ", 0) == 0) {
        wifiJoin(line.substr(10));
    } else if (line.rfind("netfix ", 0) == 0) {
        netFix(line.substr(7));
    } else if (line == "contacts") {
        sendContacts();
    } else {
        send("log unknown command: " + line.substr(0, line.find(' ')));
    }
}

void Daemon::wifiJoin(const std::string &args)
{
    const size_t sp = args.find(' ');
    const std::string path = args.substr(0, sp);
    const std::string hex = sp == std::string::npos ? std::string() : args.substr(sp + 1);
    static const std::string prefix = "/net/connman/service/wifi_";
    bool ok = path.rfind(prefix, 0) == 0 && hex.size() % 2 == 0;
    for (size_t i = prefix.size(); ok && i < path.size(); ++i)
        ok = std::isalnum(static_cast<unsigned char>(path[i])) || path[i] == '_';
    std::string passphrase;
    for (size_t i = 0; ok && i < hex.size(); i += 2) {
        ok = std::isxdigit(static_cast<unsigned char>(hex[i])) && std::isxdigit(static_cast<unsigned char>(hex[i + 1]));
        if (ok)
            passphrase.push_back(char(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));
    }
    if (!ok || passphrase.find('\0') != std::string::npos) {
        send("wifi error bad request");
        return;
    }
    if (m_wifiPid > 0) {
        ::kill(m_wifiPid, SIGTERM);
        connmanResult(m_wifiPid, m_wifiOut);
        m_wifiPid = -1;
    }
    int out;
    if (!passphrase.empty()) {
        // Set beforehand, so that Sailfish does not ask for it on screen.
        const pid_t pid = connmanCall({"dbus-send", "--system", "--print-reply", "--reply-timeout=3000",
                                       "--dest=net.connman", path, "net.connman.Service.SetProperty",
                                       "string:Passphrase", "variant:string:" + passphrase}, &out);
        const std::string error = pid > 0 ? connmanResult(pid, out) : "could not start dbus-send";
        if (!error.empty()) {
            send("wifi error setting the password: " + error);
            return;
        }
    }
    m_wifiPid = connmanCall({"dbus-send", "--system", "--print-reply", "--reply-timeout=60000", "--dest=net.connman",
                             path, "net.connman.Service.Connect"}, &m_wifiOut);
    if (m_wifiPid <= 0)
        send("wifi error could not start dbus-send");
}

// Wireless Android Auto joins the car's Wi-Fi, which has no internet of its own but is
// made the default route, so the phone loses the internet (mobile data goes idle). Keep
// the internet on mobile data by dropping the car's default route; the head unit stays
// reachable over the on-link subnet route. Only removes it when a mobile-data default is
// there to take over, so we never leave the phone with no route at all. Also logs the
// routing/DNS state so a stack that behaves differently can be diagnosed from the log.
void Daemon::netFix(const std::string &ipArg)
{
    std::string ip; // trust nothing from the socket: digits and dots only
    for (char c : ipArg)
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.')
            ip.push_back(c);
    if (ip.size() < 7 || ip.size() > 15) {
        send("log netfix: bad head-unit address");
        return;
    }
    const std::string dev = shell("ip route get " + ip + " | sed -n 's/.* dev \\([^ ]*\\).*/\\1/p' | head -n1");
    if (dev.empty()) {
        log("netfix: no route to the car (" + ip + ") yet");
        return;
    }
    const std::string defaults = shell("ip -o route show default");
    log("netfix: car " + ip + " is on " + dev);
    log("netfix: default routes: " + (defaults.empty() ? std::string("(none)") : defaults));
    log("netfix: DNS: " + shell("cat /etc/resolv.conf | tr '\\n' ' '"));
    bool other = false; // a default route over something other than the car's Wi-Fi
    for (size_t a = 0; a < defaults.size();) {
        const size_t b = defaults.find('\n', a);
        const std::string ln = defaults.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!ln.empty() && ln.find(" dev " + dev) == std::string::npos)
            other = true;
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    if (!other) {
        log("netfix: the car's Wi-Fi is the only default route; mobile data has no default installed. "
            "Dropping it would leave no internet at all, so leaving it be — that missing mobile-data "
            "route is the real cause, to fix next.");
        return;
    }
    log("netfix: dropping the car's default route so the internet stays on mobile data");
    shell("ip route del default dev " + dev);
    log("netfix: default routes after: " + shell("ip -o route show default"));
}

// Reads the user's contacts from qtcontacts-sqlite and streams favourites and numbers to
// the app, one "contact <0|1 favourite> <0|1 primary> <number> <name>" line each (primary
// marks the one number per contact to show in the favourites list). The app itself cannot
// reach the privileged database; as root we can. We open it read-write but query_only so
// SQLite reads the live write-ahead log — immutable/read-only would skip the WAL and miss
// any contacts not yet checkpointed into the main file. Modern Sailfish splits names,
// numbers and favourites into their own tables (Names/PhoneNumbers/DisplayLabels/Favorites);
// older ones keep them as columns of Contacts. We detect which and log what we found, so the
// in-app Diagnostics shows the real database, schema and count without a terminal.
void Daemon::sendContacts()
{
    const passwd *pw = ::getpwuid(m_uid);
    const std::string home = pw && pw->pw_dir ? pw->pw_dir : "/home/defaultuser";
    // The privileged database is the real, aggregated phonebook; the non-privileged one
    // beside it is usually an empty shadow. Try the privileged path first, then fall back.
    const std::string candidates[] = {
        home + "/.local/share/system/privileged/Contacts/qtcontacts-sqlite/contacts.db",
        home + "/.local/share/system/Contacts/qtcontacts-sqlite/contacts.db",
    };
    sqlite3 *h = nullptr;
    std::string opened;
    for (const std::string &db : candidates) {
        if (sqlite3_open_v2(db.c_str(), &h, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK) {
            opened = db;
            break;
        }
        send(std::string("log contacts: cannot open ") + db + ": " + (h ? sqlite3_errmsg(h) : "open failed"));
        if (h) {
            sqlite3_close(h);
            h = nullptr;
        }
    }
    if (!h) {
        send("contacts-end");
        return;
    }
    send(std::string("log contacts: db ") + opened);
    sqlite3_exec(h, "PRAGMA query_only=1;", nullptr, nullptr, nullptr);

    // Detect the modern split-table schema by the presence of the Names table.
    bool modern = false;
    {
        sqlite3_stmt *c = nullptr;
        if (sqlite3_prepare_v2(h, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='Names'",
                               -1, &c, nullptr) == SQLITE_OK) {
            modern = (sqlite3_step(c) == SQLITE_ROW);
            sqlite3_finalize(c);
        }
    }
    send(std::string("log contacts: schema ") + (modern ? "modern" : "legacy"));

    // We read the real phoneNumber, never normalizedNumber: the latter is a shortened
    // match key (it can drop leading digits), not a dialable number. subTypes and contactId
    // let us group a contact's numbers and pick its primary (mobile) one. Ordered by contact.
    const char *sqlModern =
        "SELECT p.contactId, COALESCE(f.isFavorite,0), "
        "COALESCE(NULLIF(d.displayLabel,''), "
        "NULLIF(TRIM(COALESCE(n.firstName,'')||' '||COALESCE(n.lastName,'')),''), "
        "p.phoneNumber), "
        "p.phoneNumber, COALESCE(p.subTypes,'') "
        "FROM PhoneNumbers p "
        "LEFT JOIN DisplayLabels d ON d.contactId = p.contactId "
        "LEFT JOIN Names n ON n.contactId = p.contactId "
        "LEFT JOIN Favorites f ON f.contactId = p.contactId "
        "WHERE p.phoneNumber IS NOT NULL AND p.phoneNumber <> '' "
        "ORDER BY p.contactId, p.detailId";
    const char *sqlLegacy =
        "SELECT c.contactId, c.isFavorite, "
        "COALESCE(NULLIF(c.displayLabel,''), TRIM(COALESCE(c.firstName,'')||' '||COALESCE(c.lastName,''))), "
        "p.phoneNumber, COALESCE(p.subTypes,'') "
        "FROM Contacts c JOIN PhoneNumbers p ON p.contactId = c.contactId "
        "WHERE p.phoneNumber IS NOT NULL AND p.phoneNumber <> '' "
        "ORDER BY c.contactId, p.detailId";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(h, modern ? sqlModern : sqlLegacy, -1, &st, nullptr) != SQLITE_OK) {
        send(std::string("log contacts: query failed: ") + sqlite3_errmsg(h));
        sqlite3_close(h);
        send("contacts-end");
        return;
    }

    // Turn a stored number into E.164: keep only digits and a leading +, map a 00 prefix to +,
    // and give a bare nine-digit Czech number its +420 so the car dials it with the full code.
    auto normalize = [](const std::string &raw) {
        std::string t;
        for (char ch : raw) {
            if (std::isdigit(static_cast<unsigned char>(ch)))
                t.push_back(ch);
            else if (ch == '+' && t.empty())
                t.push_back('+');
        }
        if (t.empty() || t[0] == '+')
            return t;
        if (t.rfind("00", 0) == 0)
            return std::string("+") + t.substr(2);
        if (t.size() == 9)
            return std::string("+420") + t;
        return t;
    };

    struct Row { std::string number, name; bool fav; bool mobile; };
    std::vector<Row> group;
    long long curId = -1;
    int n = 0;
    // Stream every number (so an incoming call matches a name from any of them), but mark one
    // per contact as primary — the first with a Mobile subtype, else the first — for the
    // favourites list, which shows a single number per contact.
    auto flush = [&]() {
        if (group.empty())
            return;
        size_t primary = 0;
        for (size_t i = 0; i < group.size(); ++i)
            if (group[i].mobile) { primary = i; break; }
        for (size_t i = 0; i < group.size(); ++i) {
            send("contact " + std::to_string(group[i].fav ? 1 : 0) + " "
                 + std::to_string(i == primary ? 1 : 0) + " " + group[i].number + " " + group[i].name);
            ++n;
        }
        group.clear();
    };
    while (sqlite3_step(st) == SQLITE_ROW) {
        const long long id = sqlite3_column_int64(st, 0);
        const int fav = sqlite3_column_int(st, 1);
        const unsigned char *name = sqlite3_column_text(st, 2);
        const unsigned char *num = sqlite3_column_text(st, 3);
        const unsigned char *sub = sqlite3_column_text(st, 4);
        std::string nm = name ? reinterpret_cast<const char *>(name) : "";
        std::string number = normalize(num ? reinterpret_cast<const char *>(num) : "");
        std::string sub_s = sub ? reinterpret_cast<const char *>(sub) : "";
        for (char &ch : nm)
            if (ch == '\n' || ch == '\r')
                ch = ' ';
        if (number.empty())
            continue;
        for (char &ch : sub_s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const bool mobile = sub_s.find("mobile") != std::string::npos || sub_s.find("cell") != std::string::npos;
        if (id != curId) {
            flush();
            curId = id;
        }
        group.push_back({number, nm, fav != 0, mobile});
    }
    flush();
    sqlite3_finalize(st);
    sqlite3_close(h);
    send("log contacts: sent " + std::to_string(n) + " numbers");
    send("contacts-end");
}

void Daemon::pollWifi()
{
    if (m_wifiPid <= 0)
        return;
    siginfo_t info{};
    if (::waitid(P_PID, id_t(m_wifiPid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0)
        return; // still connecting
    std::string error = connmanResult(m_wifiPid, m_wifiOut);
    m_wifiPid = -1;
    if (error.find("AlreadyConnected") != std::string::npos || error.find("InProgress") != std::string::npos)
        error.clear();
    send(error.empty() ? "wifi ok" : "wifi error " + error);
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
        watchPort();
        pollWifi();
        pollAccessory();
        checkRelay();
        watchLink();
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
