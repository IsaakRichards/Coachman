// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "coachman/Bytes.h"

#include <vector>

namespace coachman {

struct NalUnit
{
    size_t offset = 0; // start of the start code
    size_t size = 0;   // including the start code
    uint8_t type = 0;  // nal_unit_type
};

// Finds NAL units in an Annex B byte stream (00 00 01 / 00 00 00 01 start codes).
std::vector<NalUnit> findNalUnits(const uint8_t *data, size_t size);

struct SplitAccessUnit
{
    Bytes codecConfig; // SPS (7) + PPS (8) NAL units, Annex B
    Bytes picture;     // everything else
    bool keyframe = false;
};

// Head units want SPS/PPS as a separate codec-config message, then the pictures.
SplitAccessUnit splitAccessUnit(const uint8_t *data, size_t size);

} // namespace coachman
