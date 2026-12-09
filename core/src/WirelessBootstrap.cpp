// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/WirelessBootstrap.h"

#include "coachman/Ids.h"
#include "coachman/Protobuf.h"

namespace coachman {

Bytes WirelessBootstrap::encode(uint16_t id, const Bytes &body)
{
    Bytes out;
    out.reserve(body.size() + 4);
    putU16(out, uint16_t(body.size()));
    putU16(out, id);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

void WirelessBootstrap::send(uint16_t id, const Bytes &body)
{
    if (m_cb.send)
        m_cb.send(encode(id, body));
}

void WirelessBootstrap::onBytes(const uint8_t *data, size_t size)
{
    append(m_buffer, data, size);
    size_t pos = 0;
    while (m_buffer.size() - pos >= 4) {
        const size_t len = getU16(m_buffer.data() + pos);
        const uint16_t id = getU16(m_buffer.data() + pos + 2);
        if (m_buffer.size() - pos < 4 + len)
            break;
        handle(id, m_buffer.data() + pos + 4, len);
        pos += 4 + len;
    }
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + long(pos));
}

void WirelessBootstrap::handle(uint16_t id, const uint8_t *body, size_t size)
{
    PbReader r(body, size);
    PbField f;

    switch (id) {
    case WifiMsg::StartRequest:
        while (r.next(f)) {
            if (f.number == 1)
                m_details.headUnitIp = f.asString();
            else if (f.number == 2)
                m_details.headUnitPort = uint16_t(f.varint);
        }
        if (!m_details.headUnitPort)
            m_details.headUnitPort = kWirelessDefaultPort;
        if (m_cb.log)
            m_cb.log("head unit listens on " + m_details.headUnitIp + ":" + std::to_string(m_details.headUnitPort));
        m_haveStart = true;
        send(WifiMsg::InfoRequest, Bytes());
        break;

    case WifiMsg::InfoResponse:
        while (r.next(f)) {
            switch (f.number) {
            case 1: m_details.ssid = f.asString(); break;
            case 2: m_details.key = f.asString(); break;
            case 3: m_details.bssid = f.asString(); break;
            case 4: m_details.securityMode = int(f.varint); break;
            case 5: m_details.accessPointType = int(f.varint); break;
            default: break;
            }
        }
        if (m_cb.log)
            m_cb.log("car Wi-Fi: \"" + m_details.ssid + "\" (" + m_details.bssid + ")");
        m_haveInfo = true;
        break;

    case WifiMsg::PingRequest:
        send(WifiMsg::PingResponse, Bytes(body, body + size));
        return;

    default:
        if (m_cb.log)
            m_cb.log("bootstrap message " + std::to_string(id) + " ignored (" + hexDump(body, size) + ")");
        return;
    }

    if (r.error() && m_cb.failed)
        m_cb.failed("malformed bootstrap message " + std::to_string(id));
    else if (m_haveStart && m_haveInfo && !m_reported && m_cb.ready)
        m_cb.ready(m_details);
}

void WirelessBootstrap::reportWifiResult(int status, const std::string &phoneIp)
{
    m_reported = true;
    PbWriter start;
    if (!phoneIp.empty())
        start.string(1, phoneIp);
    start.int64(2, 0).int64(3, status);
    send(WifiMsg::StartResponse, start.data());

    PbWriter connect;
    connect.int64(1, status);
    send(WifiMsg::ConnectStatus, connect.data());
}

} // namespace coachman
