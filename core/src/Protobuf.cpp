// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/Protobuf.h"

namespace coachman {

void PbWriter::rawVarint(uint64_t value)
{
    while (value >= 0x80) {
        m_buf.push_back(uint8_t(value | 0x80));
        value >>= 7;
    }
    m_buf.push_back(uint8_t(value));
}

void PbWriter::tag(uint32_t field, WireType type)
{
    rawVarint((uint64_t(field) << 3) | uint8_t(type));
}

PbWriter &PbWriter::uint(uint32_t field, uint64_t value)
{
    tag(field, WireType::Varint);
    rawVarint(value);
    return *this;
}

PbWriter &PbWriter::int64(uint32_t field, int64_t value)
{
    tag(field, WireType::Varint);
    rawVarint(uint64_t(value));
    return *this;
}

PbWriter &PbWriter::boolean(uint32_t field, bool value)
{
    return uint(field, value ? 1 : 0);
}

PbWriter &PbWriter::string(uint32_t field, const std::string &value)
{
    return bytes(field, reinterpret_cast<const uint8_t *>(value.data()), value.size());
}

PbWriter &PbWriter::bytes(uint32_t field, const uint8_t *data, size_t size)
{
    tag(field, WireType::LengthDelimited);
    rawVarint(size);
    m_buf.insert(m_buf.end(), data, data + size);
    return *this;
}

PbWriter &PbWriter::message(uint32_t field, const PbWriter &nested)
{
    return bytes(field, nested.data().data(), nested.data().size());
}

bool PbReader::readVarint(uint64_t &out)
{
    out = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (m_p >= m_end)
            return false;
        const uint8_t b = *m_p++;
        out |= uint64_t(b & 0x7f) << shift;
        if (!(b & 0x80))
            return true;
    }
    return false;
}

bool PbReader::next(PbField &field)
{
    if (m_error || m_p >= m_end)
        return false;

    uint64_t key = 0;
    if (!readVarint(key)) {
        m_error = true;
        return false;
    }
    field = PbField();
    field.number = uint32_t(key >> 3);
    field.type = WireType(key & 7);

    switch (field.type) {
    case WireType::Varint:
        if (!readVarint(field.varint))
            m_error = true;
        break;
    case WireType::Fixed64:
        if (m_end - m_p < 8) {
            m_error = true;
        } else {
            for (int i = 7; i >= 0; --i) // little-endian on the wire
                field.varint = (field.varint << 8) | m_p[i];
            m_p += 8;
        }
        break;
    case WireType::Fixed32:
        if (m_end - m_p < 4) {
            m_error = true;
        } else {
            for (int i = 3; i >= 0; --i)
                field.varint = (field.varint << 8) | m_p[i];
            m_p += 4;
        }
        break;
    case WireType::LengthDelimited: {
        uint64_t len = 0;
        if (!readVarint(len) || uint64_t(m_end - m_p) < len) {
            m_error = true;
        } else {
            field.data = m_p;
            field.size = size_t(len);
            m_p += len;
        }
        break;
    }
    default:
        m_error = true; // groups (3/4) are not used by Android Auto
        break;
    }
    return !m_error;
}

} // namespace coachman
