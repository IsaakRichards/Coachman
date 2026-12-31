// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Keeps the phone's internet on mobile data while it is on the car's Wi-Fi.
//
// That Wi-Fi has no internet, but ConnMan (Sailfish's network manager) makes it the default
// route and lets mobile data go idle. So, while the phone is on it:
//   - the Wi-Fi gets the address it already has as a fixed one, without a gateway; the car
//     stays reachable, and ConnMan has no reason to send anything else that way;
//   - mobile data is connected, and the default route is kept on it.
// Afterwards the phone leaves that Wi-Fi, whose settings go back to automatic. ConnMan
// saves them, so a note on disk makes sure of it even after a crash or a flat battery.
// Nothing is touched if mobile data is switched off, roaming, or not there.
//
// The approach is the one Carfish (https://github.com/IvanVojtko/carfish) found to work.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class MobileNet
{
public:
    struct System {
        // Runs a program; false if it failed. Its output goes to *out.
        std::function<bool(const std::vector<std::string> &args, std::string *out)> run;
        // Asks ConnMan to connect a service, without waiting for it.
        std::function<void(const std::string &path)> connect;
        std::function<void(const std::string &text)> log;
    };
    struct Service {
        std::string path, type, state, interface, address, netmask, gateway, method;
        bool autoConnect = false, roaming = false;
        bool up() const { return state == "ready" || state == "online"; }
    };

    MobileNet(System system, std::string noteFile);

    void start(const std::string &carIp); // the phone is on the car's Wi-Fi
    void stop();                          // done with the car: undo it all
    void tick(int64_t nowMs);             // call often; it paces itself
    bool active() const { return !m_carIp.empty(); }

    // From gdbus's text form of GetServices(). Only well-formed values come through.
    static std::vector<Service> parse(const std::string &text);
    static bool sameNetwork(const std::string &a, const std::string &b, const std::string &netmask);

private:
    bool services(std::vector<Service> &list);
    bool setAutomatic(const std::string &path);
    void takeOver(const std::vector<Service> &list);
    void keep(const std::vector<Service> &list);
    void say(const std::string &text); // each different thing once
    void restoreFromNote();

    System m_system;
    std::string m_noteFile;
    std::string m_carIp;
    std::string m_path, m_interface; // the car's Wi-Fi, once changed
    std::string m_said;
    int64_t m_next = 0, m_nextConnect = 0, m_now = 0;
    int m_tries = 0, m_gone = 0;
    bool m_restore = true; // a note may be left from before
};
