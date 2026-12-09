// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A tiny protobuf wire-format writer and reader. Android Auto messages are
// small and we only need a handful of them, so this avoids pulling libprotobuf
// onto the phone.
#pragma once

#include "coachman/Bytes.h"

#include <string>

namespace coachman {

enum class WireType : uint8_t { Varint = 0, Fixed64 = 1, LengthDelimited = 2, Fixed32 = 5 };

class PbWriter
{
public:
    PbWriter &uint(uint32_t field, uint64_t value);
    // int32/int64/enum: negative values are sign-extended to 10 bytes, as protobuf does.
    PbWriter &int64(uint32_t field, int64_t value);
    PbWriter &boolean(uint32_t field, bool value);
    PbWriter &string(uint32_t field, const std::string &value);
    PbWriter &bytes(uint32_t field, const uint8_t *data, size_t size);
    PbWriter &message(uint32_t field, const PbWriter &nested);

    const Bytes &data() const { return m_buf; }

private:
    void tag(uint32_t field, WireType type);
    void rawVarint(uint64_t value);

    Bytes m_buf;
};

struct PbField
{
    uint32_t number = 0;
    WireType type = WireType::Varint;
    uint64_t varint = 0;          // Varint, Fixed32, Fixed64
    const uint8_t *data = nullptr; // LengthDelimited
    size_t size = 0;

    int64_t asInt() const { return int64_t(varint); }
    std::string asString() const { return std::string(reinterpret_cast<const char *>(data), size); }
};

class PbReader
{
public:
    PbReader(const uint8_t *data, size_t size) : m_p(data), m_end(data + size) {}

    // Returns false at the end of the buffer or on malformed input (see error()).
    bool next(PbField &field);
    bool error() const { return m_error; }

private:
    bool readVarint(uint64_t &out);

    const uint8_t *m_p;
    const uint8_t *m_end;
    bool m_error = false;
};

} // namespace coachman
