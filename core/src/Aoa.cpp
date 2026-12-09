// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/Aoa.h"

namespace coachman {
namespace aoa {

namespace {

void le16(Bytes &b, uint16_t v)
{
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
}

void le32(Bytes &b, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        b.push_back(uint8_t(v >> (8 * i)));
}

void setLe32(Bytes &b, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        b[at + size_t(i)] = uint8_t(v >> (8 * i));
}

// Values from <linux/usb/functionfs.h>; spelled out so this file builds anywhere.
constexpr uint32_t kFfsDescriptorsMagicV2 = 3;
constexpr uint32_t kFfsStringsMagic = 2;
constexpr uint32_t kFfsHasFs = 1, kFfsHasHs = 2, kFfsHasSs = 4, kFfsAllCtrlRecip = 64;

void interfaceDescriptor(Bytes &b)
{
    const uint8_t d[] = {9, 4 /*INTERFACE*/, 0 /*number*/, 0 /*alt*/, 2 /*endpoints*/,
                         0xff, 0xff, 0x00 /*vendor class/subclass/protocol*/, 1 /*iInterface*/};
    b.insert(b.end(), d, d + sizeof d);
}

void endpointDescriptor(Bytes &b, uint8_t address, uint16_t maxPacket)
{
    b.push_back(7);
    b.push_back(5); // ENDPOINT
    b.push_back(address);
    b.push_back(2); // bulk
    le16(b, maxPacket);
    b.push_back(0);
}

void ssCompanion(Bytes &b)
{
    const uint8_t d[] = {6, 0x30 /*SS_ENDPOINT_COMP*/, 0 /*burst*/, 0, 0, 0};
    b.insert(b.end(), d, d + sizeof d);
}

} // namespace

RequestHandler::Action RequestHandler::onSetup(const ControlRequest &req, Bytes &reply)
{
    reply.clear();
    if (!req.isVendor())
        return Action::Stall;

    switch (req.request) {
    case kReqGetProtocol:
        if (!req.isIn())
            return Action::Stall;
        le16(reply, kProtocolVersion);
        if (reply.size() > req.length)
            reply.resize(req.length);
        return Action::Reply;
    case kReqSendString:
        if (req.isIn() || req.index >= StringCount)
            return Action::Stall;
        return req.length ? Action::ReadData : Action::Ack;
    case kReqStart:
        if (req.isIn())
            return Action::Stall;
        m_start = true;
        return Action::Ack;
    default:
        return Action::Stall; // e.g. AOA audio/HID requests, which Android Auto does not use
    }
}

void RequestHandler::onData(const ControlRequest &req, const uint8_t *data, size_t size)
{
    if (req.request != kReqSendString || req.index >= StringCount)
        return;
    size_t n = 0;
    while (n < size && data[n])
        ++n; // strings arrive NUL-terminated
    m_strings[req.index] = std::string(reinterpret_cast<const char *>(data), n);
}

std::string RequestHandler::describe() const
{
    std::string s = m_strings[Manufacturer] + " / " + m_strings[Model];
    if (!m_strings[Version].empty())
        s += " / " + m_strings[Version];
    return s;
}

Bytes functionFsDescriptors(bool allControlRequests)
{
    Bytes b;
    le32(b, kFfsDescriptorsMagicV2);
    le32(b, 0); // total length, patched below
    le32(b, kFfsHasFs | kFfsHasHs | kFfsHasSs | (allControlRequests ? kFfsAllCtrlRecip : 0));
    le32(b, 3); // full-speed descriptor count
    le32(b, 3); // high-speed
    le32(b, 5); // super-speed (with endpoint companions)

    interfaceDescriptor(b); // full speed
    endpointDescriptor(b, 0x81, 64);
    endpointDescriptor(b, 0x02, 64);

    interfaceDescriptor(b); // high speed
    endpointDescriptor(b, 0x81, 512);
    endpointDescriptor(b, 0x02, 512);

    interfaceDescriptor(b); // super speed
    endpointDescriptor(b, 0x81, 1024);
    ssCompanion(b);
    endpointDescriptor(b, 0x02, 1024);
    ssCompanion(b);

    setLe32(b, 4, uint32_t(b.size()));
    return b;
}

Bytes functionFsStrings(const std::string &interfaceName)
{
    Bytes b;
    le32(b, kFfsStringsMagic);
    le32(b, 0); // length, patched below
    le32(b, 1); // strings per language
    le32(b, 1); // languages
    le16(b, 0x0409); // en-US
    b.insert(b.end(), interfaceName.begin(), interfaceName.end());
    b.push_back(0);
    setLe32(b, 4, uint32_t(b.size()));
    return b;
}

bool findBulkEndpoints(const uint8_t *config, size_t size, BulkEndpoints &out)
{
    // Only endpoints of the first interface, alternate setting 0, count.
    out = BulkEndpoints();
    int firstInterface = -1;
    bool active = false;
    size_t pos = 0;
    while (pos + 2 <= size) {
        const uint8_t len = config[pos];
        const uint8_t type = config[pos + 1];
        if (len < 2 || pos + len > size)
            break;
        if (type == 4 && len >= 9) { // interface
            const int number = config[pos + 2];
            const int alt = config[pos + 3];
            if (firstInterface < 0)
                firstInterface = number;
            active = number == firstInterface && alt == 0;
            if (active)
                out.interfaceNumber = uint8_t(number);
        } else if (type == 5 && len >= 7 && active && (config[pos + 3] & 3) == 2) { // bulk endpoint
            const uint8_t addr = config[pos + 2];
            if ((addr & 0x80) && !out.in)
                out.in = addr;
            else if (!(addr & 0x80) && !out.out)
                out.out = addr;
            out.maxPacket = uint16_t(config[pos + 4] | (config[pos + 5] << 8));
        }
        pos += len;
    }
    return out.in && out.out;
}

} // namespace aoa
} // namespace coachman
