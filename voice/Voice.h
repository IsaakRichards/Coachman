// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Turns text into speech on the phone itself, in American English (Flite).
#pragma once

#include "coachman/Bytes.h"

#include <cstdint>
#include <string>

namespace coachman {

// 16-bit little-endian samples, one channel. Call it from one thread at a time; it takes
// a fraction of the time the words do. This one always uses the built-in English voice.
bool synthesize(const std::string &text, Bytes &pcm, uint32_t &sampleRate);

// Same, but picks the voice by language: a Czech ("cs…") locale uses the neural Piper
// voice when it was built in, and otherwise falls back to the English voice.
bool synthesize(const std::string &text, const std::string &lang, Bytes &pcm, uint32_t &sampleRate);

} // namespace coachman
