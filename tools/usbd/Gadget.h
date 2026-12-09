// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A USB gadget built through configfs (/sys/kernel/config/usb_gadget).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gadget {

extern const char *kRoot; // /sys/kernel/config/usb_gadget

bool exists(const std::string &path);
bool readFile(const std::string &path, std::string &out);
bool writeFile(const std::string &path, const std::string &value);
std::vector<std::string> listDir(const std::string &path);
std::string firstUdc();
std::string udcState(const std::string &udc);

struct Binding
{
    std::string gadget; // name of the gadget that held the port before us
    std::string udc;
    uint16_t vendor = 0;
    uint16_t product = 0;
};
// The gadget currently bound to a UDC (usb-moded's), if any.
bool currentBinding(Binding &out);

class Gadget
{
public:
    explicit Gadget(std::string name) : m_name(std::move(name)) {}

    std::string path() const;
    // functionType: "ffs" or "accessory"; instance becomes functions/<type>.<instance>
    bool create(uint16_t vendor, uint16_t product, const std::string &functionType,
                const std::string &instance, const std::string &serial, std::string &error);
    bool setIds(uint16_t vendor, uint16_t product);
    bool bind(const std::string &udc, std::string &error);
    void unbind();
    void destroy();
    bool created() const { return m_created; }

private:
    std::string m_name;
    std::string m_function;
    bool m_created = false;
};

} // namespace gadget
