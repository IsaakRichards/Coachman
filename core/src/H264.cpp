// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/H264.h"

namespace coachman {

std::vector<NalUnit> findNalUnits(const uint8_t *data, size_t size)
{
    std::vector<NalUnit> units;
    size_t i = 0;
    auto startCodeAt = [&](size_t at, size_t &len) {
        if (at + 3 <= size && data[at] == 0 && data[at + 1] == 0 && data[at + 2] == 1) {
            len = 3;
            return true;
        }
        if (at + 4 <= size && data[at] == 0 && data[at + 1] == 0 && data[at + 2] == 0 && data[at + 3] == 1) {
            len = 4;
            return true;
        }
        return false;
    };

    while (i < size) {
        size_t scLen = 0;
        if (!startCodeAt(i, scLen)) {
            ++i;
            continue;
        }
        NalUnit nal;
        nal.offset = i;
        size_t j = i + scLen;
        if (j < size)
            nal.type = data[j] & 0x1f;
        // find the next start code
        size_t next = size;
        for (size_t k = j; k + 3 <= size; ++k) {
            size_t l = 0;
            if (startCodeAt(k, l)) {
                next = k;
                break;
            }
        }
        nal.size = next - i;
        units.push_back(nal);
        i = next;
    }
    return units;
}

SplitAccessUnit splitAccessUnit(const uint8_t *data, size_t size)
{
    SplitAccessUnit out;
    for (const NalUnit &nal : findNalUnits(data, size)) {
        Bytes &dst = (nal.type == 7 || nal.type == 8) ? out.codecConfig : out.picture;
        append(dst, data + nal.offset, nal.size);
        if (nal.type == 5)
            out.keyframe = true;
    }
    return out;
}

} // namespace coachman
