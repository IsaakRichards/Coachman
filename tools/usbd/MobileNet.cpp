// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "MobileNet.h"

#include <arpa/inet.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace {
constexpr int64_t kEveryMs = 3000;
constexpr int64_t kConnectEveryMs = 20000;
constexpr int kTries = 10; // for the car's Wi-Fi to get its address
constexpr int kGone = 4;   // looks in a row; changing the address makes it blink
const std::string kServices = "/net/connman/service/";

bool plain(const std::string &s, const char *more)
{
    return !s.empty() && s.size() < 200 && std::all_of(s.begin(), s.end(), [more](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || std::string(more).find(c) != std::string::npos;
    });
}

// The value of 'name': <...>, up to `end`.
std::string value(const std::string &text, const std::string &name, const std::string &open, const std::string &end)
{
    const std::string key = "'" + name + "': <" + open;
    const size_t a = text.find(key);
    if (a == std::string::npos)
        return std::string();
    const size_t b = text.find(end, a + key.size());
    return b == std::string::npos ? std::string() : text.substr(a + key.size(), b - a - key.size());
}

std::string word(const std::string &text, const std::string &name)
{
    const std::string v = value(text, name, "'", "'");
    return plain(v, "._-") ? v : std::string();
}

std::string address(const std::string &text, const std::string &name)
{
    const std::string v = value(text, name, "'", "'");
    in_addr a;
    return ::inet_pton(AF_INET, v.c_str(), &a) == 1 ? v : std::string();
}

std::vector<std::string> connmanCall(const std::string &path, const std::string &method)
{
    return {"gdbus", "call", "--system", "--timeout", "3", "--dest", "net.connman", "--object-path", path,
            "--method", method};
}
} // namespace

MobileNet::MobileNet(System system, std::string noteFile)
    : m_system(std::move(system)), m_noteFile(std::move(noteFile))
{
}

std::vector<MobileNet::Service> MobileNet::parse(const std::string &text)
{
    std::vector<Service> list;
    const std::string start = "'" + kServices;
    for (size_t a = text.find(start); a != std::string::npos;) {
        const size_t next = text.find(start, a + 1);
        const std::string part = text.substr(a + 1, next == std::string::npos ? next : next - a - 1);
        Service s;
        s.path = part.substr(0, part.find('\''));
        s.type = word(part, "Type");
        s.state = word(part, "State");
        s.autoConnect = value(part, "AutoConnect", "", ">") == "true";
        s.roaming = value(part, "Roaming", "", ">") == "true";
        s.interface = word(value(part, "Ethernet", "{", "}>"), "Interface");
        const std::string ipv4 = value(part, "IPv4", "{", "}>");
        s.address = address(ipv4, "Address");
        s.netmask = address(ipv4, "Netmask");
        s.gateway = address(ipv4, "Gateway");
        s.method = word(value(part, "IPv4.Configuration", "{", "}>"), "Method");
        if (plain(s.path, "/_"))
            list.push_back(s);
        a = next;
    }
    return list;
}

bool MobileNet::sameNetwork(const std::string &a, const std::string &b, const std::string &netmask)
{
    in_addr x, y, m;
    return ::inet_pton(AF_INET, a.c_str(), &x) == 1 && ::inet_pton(AF_INET, b.c_str(), &y) == 1
        && ::inet_pton(AF_INET, netmask.c_str(), &m) == 1 && m.s_addr != 0
        && (x.s_addr & m.s_addr) == (y.s_addr & m.s_addr);
}

bool MobileNet::services(std::vector<Service> &list)
{
    std::string out;
    if (!m_system.run(connmanCall("/", "net.connman.Manager.GetServices"), &out))
        return false;
    list = parse(out);
    return true;
}

bool MobileNet::setAutomatic(const std::string &path)
{
    std::vector<std::string> args = connmanCall(path, "net.connman.Service.SetProperty");
    args.push_back("IPv4.Configuration");
    args.push_back("<{'Method': <'dhcp'>}>");
    std::string out;
    return m_system.run(args, &out);
}

void MobileNet::say(const std::string &text)
{
    if (text == m_said)
        return;
    m_said = text;
    m_system.log("internet: " + text);
}

void MobileNet::start(const std::string &carIp)
{
    in_addr a;
    if (::inet_pton(AF_INET, carIp.c_str(), &a) != 1) {
        m_system.log("internet: bad head-unit address");
        return;
    }
    m_carIp = carIp;
    m_said.clear();
    m_tries = m_gone = 0;
    m_next = m_nextConnect = 0;
    tick(m_now);
}

void MobileNet::stop()
{
    m_carIp.clear();
    if (m_path.empty())
        return;
    // Leave it first: on automatic it would become the default route again.
    std::string out;
    m_system.run(connmanCall(m_path, "net.connman.Service.Disconnect"), &out);
    m_path.clear();
    m_interface.clear();
    m_restore = true;
    restoreFromNote();
    m_system.log(m_restore ? "internet: left the car's Wi-Fi; its settings are still to be put back"
                           : "internet: left the car's Wi-Fi and put its settings back");
}

void MobileNet::restoreFromNote()
{
    std::string path;
    std::ifstream(m_noteFile) >> path;
    if (path.rfind(kServices + "wifi_", 0) != 0 || !plain(path, "/_")) {
        ::unlink(m_noteFile.c_str());
        m_restore = false;
        return;
    }
    if (setAutomatic(path)) {
        ::unlink(m_noteFile.c_str());
        m_restore = false;
        return;
    }
}

void MobileNet::tick(int64_t nowMs)
{
    m_now = nowMs;
    if (nowMs < m_next || (!active() && !m_restore))
        return;
    m_next = nowMs + kEveryMs;
    if (m_restore && m_path.empty()) {
        restoreFromNote();
        if (m_restore && !active())
            m_next = nowMs + 20 * kEveryMs; // ConnMan is not up yet, or that Wi-Fi is out of reach
    }
    if (!active())
        return;
    std::vector<Service> list;
    if (!services(list)) {
        say("ConnMan did not list its networks");
        return;
    }
    if (m_path.empty())
        takeOver(list);
    if (!m_path.empty())
        keep(list);
}

void MobileNet::takeOver(const std::vector<Service> &list)
{
    const auto mobile = std::find_if(list.begin(), list.end(), [](const Service &s) {
        return s.type == "cellular" && (s.up() || (s.autoConnect && !s.roaming));
    });
    if (mobile == list.end()) {
        say("mobile data is off, roaming or missing; leaving the network as it is");
        m_carIp.clear();
        return;
    }
    const auto wifi = std::find_if(list.begin(), list.end(), [this](const Service &s) {
        return s.type == "wifi" && s.up() && !s.interface.empty() && sameNetwork(s.address, m_carIp, s.netmask);
    });
    if (wifi == list.end()) {
        if (++m_tries >= kTries) {
            say("the car is not on a Wi-Fi network of the phone's; leaving the network as it is");
            m_carIp.clear();
        }
        return;
    }
    // Without a gateway it is what Coachman makes of it, left from a drive that ended badly.
    const bool ours = wifi->method == "manual" && (wifi->gateway.empty() || wifi->gateway == "0.0.0.0");
    if (wifi->method != "dhcp" && !ours) { // the user's own settings
        say("the car's Wi-Fi has settings made by hand; leaving them alone");
        m_carIp.clear();
        return;
    }
    {
        std::ofstream note(m_noteFile, std::ios::trunc);
        note << wifi->path << std::endl;
        if (!note) {
            say("could not write " + m_noteFile + "; leaving the network as it is");
            m_carIp.clear();
            return;
        }
    }
    std::vector<std::string> args = connmanCall(wifi->path, "net.connman.Service.SetProperty");
    args.push_back("IPv4.Configuration");
    args.push_back("<{'Method': <'manual'>, 'Address': <'" + wifi->address + "'>, 'Netmask': <'" + wifi->netmask + "'>}>");
    std::string out;
    if (!ours && !m_system.run(args, &out)) {
        say("could not change the car's Wi-Fi: " + out);
        m_restore = true; // it may have been done all the same
        m_carIp.clear();
        return;
    }
    m_path = wifi->path;
    m_interface = wifi->interface;
    m_gone = 0;
    say("the car's Wi-Fi (" + m_interface + ") is for the car only now");
}

void MobileNet::keep(const std::vector<Service> &list)
{
    const bool there = std::any_of(list.begin(), list.end(),
                                   [this](const Service &s) { return s.path == m_path && s.up(); });
    m_gone = there ? 0 : m_gone + 1;
    if (m_gone >= kGone) {
        stop();
        return;
    }
    const Service *up = nullptr, *idle = nullptr;
    for (const Service &s : list) {
        if (s.type != "cellular")
            continue;
        if (s.up() && !s.interface.empty() && !up)
            up = &s;
        else if (!s.up() && s.autoConnect && !s.roaming && !idle)
            idle = &s;
    }
    if (!up) {
        say(idle ? "connecting mobile data" : "mobile data went away");
        if (idle && m_now >= m_nextConnect) {
            m_nextConnect = m_now + kConnectEveryMs;
            if (idle->state == "idle" || idle->state == "failure")
                m_system.connect(idle->path);
        }
        return;
    }
    if (up->address.empty()) {
        say("mobile data has no IPv4 address; leaving its route to ConnMan");
        return;
    }
    std::string routes;
    if (!m_system.run({"ip", "-4", "-o", "route", "show", "default"}, &routes))
        return;
    const bool viaCar = (routes + " ").find(" dev " + m_interface + " ") != std::string::npos;
    const bool viaMobile = (routes + " ").find(" dev " + up->interface + " ") != std::string::npos;
    std::string out;
    if (!viaMobile) {
        std::vector<std::string> args = {"ip", "-4", "route", "add", "default"};
        if (!up->gateway.empty() && up->gateway != "0.0.0.0")
            args.insert(args.end(), {"via", up->gateway});
        args.insert(args.end(), {"dev", up->interface});
        if (viaCar) // add would clash with it; replace takes its place
            args[3] = "replace";
        if (!m_system.run(args, &out)) {
            say("could not send the internet over mobile data: " + out);
            return;
        }
    }
    if (viaCar) // fails if it was just replaced
        m_system.run({"ip", "-4", "route", "del", "default", "dev", m_interface}, &out);
    say("on mobile data (" + up->interface + ")");
}
