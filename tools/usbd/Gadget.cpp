// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Gadget.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace gadget {

const char *kRoot = "/sys/kernel/config/usb_gadget";

bool exists(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

bool readFile(const std::string &path, std::string &out)
{
    out.clear();
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    char buf[4096];
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0)
        out.append(buf, size_t(n));
    ::close(fd);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return true;
}

bool writeFile(const std::string &path, const std::string &value)
{
    const int fd = ::open(path.c_str(), O_WRONLY);
    if (fd < 0)
        return false;
    const std::string v = value.empty() ? std::string("\n") : value;
    const bool ok = ::write(fd, v.data(), v.size()) == ssize_t(v.size());
    ::close(fd);
    return ok;
}

std::vector<std::string> listDir(const std::string &path)
{
    std::vector<std::string> out;
    DIR *d = ::opendir(path.c_str());
    if (!d)
        return out;
    while (dirent *e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, ".."))
            out.push_back(e->d_name);
    }
    ::closedir(d);
    return out;
}

std::string firstUdc()
{
    const auto udcs = listDir("/sys/class/udc");
    return udcs.empty() ? std::string() : udcs.front();
}

std::string udcState(const std::string &udc)
{
    std::string s;
    readFile("/sys/class/udc/" + udc + "/state", s);
    return s;
}

static uint16_t readHex(const std::string &path)
{
    std::string s;
    if (!readFile(path, s) || s.empty())
        return 0;
    return uint16_t(std::strtoul(s.c_str(), nullptr, 0));
}

bool currentBinding(Binding &out)
{
    for (const auto &g : listDir(kRoot)) {
        std::string udc;
        const std::string base = std::string(kRoot) + "/" + g;
        if (readFile(base + "/UDC", udc) && !udc.empty()) {
            out.gadget = g;
            out.udc = udc;
            out.vendor = readHex(base + "/idVendor");
            out.product = readHex(base + "/idProduct");
            return true;
        }
    }
    return false;
}

static std::string hex4(uint16_t v)
{
    char buf[8];
    std::snprintf(buf, sizeof buf, "0x%04x", v);
    return buf;
}

std::string Gadget::path() const
{
    return std::string(kRoot) + "/" + m_name;
}

bool Gadget::create(uint16_t vendor, uint16_t product, const std::string &functionType,
                    const std::string &instance, const std::string &serial, std::string &error)
{
    destroy(); // a leftover from a crash
    const std::string p = path();
    auto fail = [&](const std::string &what) {
        error = what + ": " + std::strerror(errno);
        destroy();
        return false;
    };

    if (::mkdir(p.c_str(), 0755) != 0 && errno != EEXIST)
        return fail("mkdir " + p);
    m_created = true;
    if (!setIds(vendor, product))
        return fail("writing USB ids");
    writeFile(p + "/bcdUSB", "0x0200");
    writeFile(p + "/bcdDevice", "0x0100");

    ::mkdir((p + "/strings/0x409").c_str(), 0755);
    writeFile(p + "/strings/0x409/manufacturer", "Coachman");
    writeFile(p + "/strings/0x409/product", "Sailfish OS (Android Auto)");
    writeFile(p + "/strings/0x409/serialnumber", serial);

    if (::mkdir((p + "/configs/c.1").c_str(), 0755) != 0 && errno != EEXIST)
        return fail("mkdir config");
    ::mkdir((p + "/configs/c.1/strings/0x409").c_str(), 0755);
    writeFile(p + "/configs/c.1/strings/0x409/configuration", "Android Auto");
    writeFile(p + "/configs/c.1/MaxPower", "500");

    m_function = functionType + "." + instance;
    const std::string fn = p + "/functions/" + m_function;
    if (::mkdir(fn.c_str(), 0755) != 0 && errno != EEXIST)
        return fail("this kernel has no '" + functionType + "' gadget function");
    if (::symlink(fn.c_str(), (p + "/configs/c.1/" + m_function).c_str()) != 0 && errno != EEXIST)
        return fail("linking the function");
    return true;
}

bool Gadget::setIds(uint16_t vendor, uint16_t product)
{
    return writeFile(path() + "/idVendor", hex4(vendor)) && writeFile(path() + "/idProduct", hex4(product));
}

bool Gadget::bind(const std::string &udc, std::string &error)
{
    if (!writeFile(path() + "/UDC", udc)) {
        error = "binding to " + udc + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

void Gadget::unbind()
{
    if (m_created)
        writeFile(path() + "/UDC", "");
}

void Gadget::destroy()
{
    const std::string p = path();
    if (!exists(p))
        return;
    unbind();
    // configfs wants things removed in reverse order of creation
    for (const auto &e : listDir(p + "/configs/c.1")) {
        const std::string link = p + "/configs/c.1/" + e;
        struct stat st;
        if (::lstat(link.c_str(), &st) == 0 && S_ISLNK(st.st_mode))
            ::unlink(link.c_str());
    }
    ::rmdir((p + "/configs/c.1/strings/0x409").c_str());
    ::rmdir((p + "/configs/c.1").c_str());
    for (const auto &f : listDir(p + "/functions"))
        ::rmdir((p + "/functions/" + f).c_str());
    ::rmdir((p + "/strings/0x409").c_str());
    ::rmdir(p.c_str());
    m_created = false;
}

} // namespace gadget
