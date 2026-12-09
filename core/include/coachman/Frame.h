// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Android Auto framing.
//
//   byte 0      channel id
//   byte 1      flags: bit0 FIRST, bit1 LAST, bit2 CONTROL, bit3 ENCRYPTED
//   bytes 2-3   frame payload size (big-endian; the ciphertext size if encrypted)
//   bytes 4-7   only on a FIRST frame that is not also LAST: total plaintext size
//   payload
//
// A message whose payload is 0x4000 bytes or more is split into FIRST, MIDDLE...,
// LAST frames. When encrypted, each frame's slice is encrypted separately.
#pragma once

#include "coachman/Bytes.h"

#include <functional>
#include <map>
#include <string>

namespace coachman {

namespace FrameFlag {
constexpr uint8_t First = 1 << 0;
constexpr uint8_t Last = 1 << 1;
constexpr uint8_t Bulk = First | Last;
constexpr uint8_t Control = 1 << 2;
constexpr uint8_t Encrypted = 1 << 3;
} // namespace FrameFlag

constexpr size_t kMaxFramePayload = 0x4000;

struct Message
{
    uint8_t channel = 0;
    bool control = false;   // "control" message type (e.g. channel open on a service channel)
    bool encrypted = false;
    Bytes payload;          // 2-byte message id followed by the body

    Message() = default;
    Message(uint8_t ch, uint16_t id, bool ctrl, bool enc, const Bytes &body = Bytes());

    uint16_t id() const { return payload.size() >= 2 ? getU16(payload.data()) : 0xffff; }
    const uint8_t *body() const { return payload.data() + 2; }
    size_t bodySize() const { return payload.size() >= 2 ? payload.size() - 2 : 0; }
};

// in -> out. Returns false on failure.
using CipherFn = std::function<bool(const Bytes &in, Bytes &out)>;

// Encodes a message into one or more frames. encrypt is required when message.encrypted.
bool encodeFrames(const Message &message, const CipherFn &encrypt, Bytes &out, std::string &error);

class FrameReader
{
public:
    // Feed received bytes. Complete messages are passed to onMessage in order.
    // decrypt is required once encrypted frames can arrive. Returns false on a protocol error.
    bool feed(const uint8_t *data, size_t size, const CipherFn &decrypt,
              const std::function<void(Message &&)> &onMessage, std::string &error);

    void reset();

private:
    struct Partial
    {
        Message message;
        size_t expected = 0;
    };

    Bytes m_buffer;
    std::map<uint8_t, Partial> m_partial;
};

} // namespace coachman
