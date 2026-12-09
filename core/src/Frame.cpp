// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/Frame.h"

#include <algorithm>

namespace coachman {

Message::Message(uint8_t ch, uint16_t msgId, bool ctrl, bool enc, const Bytes &body)
    : channel(ch), control(ctrl), encrypted(enc)
{
    payload.reserve(body.size() + 2);
    putU16(payload, msgId);
    payload.insert(payload.end(), body.begin(), body.end());
}

static void writeFrame(Bytes &out, const Message &m, uint8_t typeFlags, const Bytes &framePayload,
                       size_t totalSize)
{
    uint8_t flags = typeFlags;
    if (m.control)
        flags |= FrameFlag::Control;
    if (m.encrypted)
        flags |= FrameFlag::Encrypted;

    out.push_back(m.channel);
    out.push_back(flags);
    putU16(out, uint16_t(framePayload.size()));
    if ((typeFlags & FrameFlag::Bulk) == FrameFlag::First)
        putU32(out, uint32_t(totalSize));
    out.insert(out.end(), framePayload.begin(), framePayload.end());
}

bool encodeFrames(const Message &m, const CipherFn &encrypt, Bytes &out, std::string &error)
{
    if (m.encrypted && !encrypt) {
        error = "encrypted message but no encryption available yet";
        return false;
    }

    const size_t total = m.payload.size();
    size_t offset = 0;
    // Same rule as aasdk: split only when the payload reaches the maximum frame size.
    const bool split = total >= kMaxFramePayload;

    do {
        const size_t chunk = std::min(kMaxFramePayload, total - offset);
        Bytes slice(m.payload.begin() + long(offset), m.payload.begin() + long(offset + chunk));

        uint8_t type;
        if (!split)
            type = FrameFlag::Bulk;
        else if (offset == 0)
            type = FrameFlag::First;
        else if (offset + chunk >= total)
            type = FrameFlag::Last;
        else
            type = 0; // middle

        if (m.encrypted) {
            Bytes cipher;
            if (!encrypt(slice, cipher)) {
                error = "encryption failed";
                return false;
            }
            if (cipher.size() > 0xffff) {
                error = "encrypted frame too large";
                return false;
            }
            writeFrame(out, m, type, cipher, total);
        } else {
            writeFrame(out, m, type, slice, total);
        }
        offset += chunk;
    } while (offset < total);

    return true;
}

void FrameReader::reset()
{
    m_buffer.clear();
    m_partial.clear();
}

bool FrameReader::feed(const uint8_t *data, size_t size, const CipherFn &decrypt,
                       const std::function<void(Message &&)> &onMessage, std::string &error)
{
    append(m_buffer, data, size);

    size_t pos = 0;
    for (;;) {
        const size_t avail = m_buffer.size() - pos;
        if (avail < 4)
            break;

        const uint8_t *p = m_buffer.data() + pos;
        const uint8_t channel = p[0];
        const uint8_t flags = p[1];
        const uint8_t type = flags & FrameFlag::Bulk;
        const size_t headerSize = type == FrameFlag::First ? 8 : 4;
        if (avail < headerSize)
            break;

        const size_t frameSize = getU16(p + 2);
        const size_t totalSize = type == FrameFlag::First ? getU32(p + 4) : 0;
        if (avail < headerSize + frameSize)
            break;

        Bytes framePayload(p + headerSize, p + headerSize + frameSize);
        pos += headerSize + frameSize;

        if (flags & FrameFlag::Encrypted) {
            if (!decrypt) {
                error = "encrypted frame received before the TLS session was ready";
                return false;
            }
            Bytes plain;
            if (!decrypt(framePayload, plain)) {
                error = "failed to decrypt frame";
                return false;
            }
            framePayload.swap(plain);
        }

        const bool control = flags & FrameFlag::Control;
        const bool encrypted = flags & FrameFlag::Encrypted;

        if (type == FrameFlag::Bulk) {
            Message m;
            m.channel = channel;
            m.control = control;
            m.encrypted = encrypted;
            m.payload.swap(framePayload);
            onMessage(std::move(m));
            continue;
        }

        if (type == FrameFlag::First) {
            Partial &part = m_partial[channel];
            part = Partial();
            part.message.channel = channel;
            part.message.control = control;
            part.message.encrypted = encrypted;
            part.expected = totalSize;
            part.message.payload.reserve(totalSize);
            part.message.payload.swap(framePayload);
            continue;
        }

        auto it = m_partial.find(channel);
        if (it == m_partial.end()) {
            error = "continuation frame without a first frame on channel " + std::to_string(channel);
            return false;
        }
        append(it->second.message.payload, framePayload.data(), framePayload.size());

        if (type == FrameFlag::Last) {
            Message m = std::move(it->second.message);
            const size_t expected = it->second.expected;
            m_partial.erase(it);
            if (expected && m.payload.size() != expected) {
                error = "reassembled message size mismatch on channel " + std::to_string(channel);
                return false;
            }
            onMessage(std::move(m));
        }
    }

    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + long(pos));
    return true;
}

} // namespace coachman
