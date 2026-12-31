// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Voice.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>

#ifdef COACHMAN_PIPER
#include "Piper.h"

#ifndef PIPER_DIR
#define PIPER_DIR "/usr/share/harbour-coachman/piper"
#endif
#endif

extern "C" {
#include "flite.h"
cst_voice *register_cmu_us_slt(const char *voxdir);
}

namespace coachman {

bool synthesize(const std::string &text, Bytes &pcm, uint32_t &sampleRate)
{
    static cst_voice *const voice = [] {
        flite_init();
        cst_voice *v = register_cmu_us_slt(nullptr);
        if (v) // a little slower than it likes, to be understood in a car
            feat_set_float(v->features, "duration_stretch", 1.08f);
        return v;
    }();
    pcm.clear();
    cst_wave *wave = voice ? flite_text_to_wave(text.c_str(), voice) : nullptr;
    if (!wave)
        return false;
    const int n = cst_wave_num_samples(wave);
    const short *in = cst_wave_samples(wave);
    sampleRate = uint32_t(cst_wave_sample_rate(wave));
    int peak = 1;
    for (int i = 0; i < n; ++i)
        peak = std::max(peak, std::abs(int(in[i])));
    const float gain = std::min(4.0f, 29000.0f / float(peak)); // as loud as music is
    pcm.resize(size_t(n) * 2);
    for (int i = 0; i < n; ++i) {
        const int v = int(float(in[i]) * gain);
        pcm[size_t(i) * 2] = uint8_t(v);
        pcm[size_t(i) * 2 + 1] = uint8_t(v >> 8);
    }
    delete_wave(wave);
    return n > 0;
}

#ifdef COACHMAN_PIPER
namespace {
bool readable(const std::string &path)
{
    std::ifstream f(path);
    return f.good();
}
// The neural model to speak a language with: first one the user downloaded in the app
// (~/.local/share/harbour-coachman/voices/<lang>.onnx), then a Czech model bundled with
// the app should a build ship one (none does by default now), else none — the caller
// uses the English Flite voice.
std::string piperModelFor(const std::string &lang)
{
    const std::string code = lang.substr(0, 2);
    const char *home = std::getenv("HOME");
    if (home) {
        const std::string downloaded = std::string(home) + "/.local/share/harbour-coachman/voices/" + code + ".onnx";
        if (readable(downloaded))
            return downloaded;
    }
    const std::string bundled = std::string(PIPER_DIR) + "/cs_CZ-kasandra-medium.onnx";
    if (code == "cs" && readable(bundled))
        return bundled;
    return std::string();
}
} // namespace
#endif

bool synthesize(const std::string &text, const std::string &lang, Bytes &pcm, uint32_t &sampleRate)
{
#ifdef COACHMAN_PIPER
    const std::string model = piperModelFor(lang);
    if (!model.empty() && synthesizePiper(text, model, pcm, sampleRate))
        return true;
#else
    (void)lang;
#endif
    return synthesize(text, pcm, sampleRate); // the English voice
}

} // namespace coachman
