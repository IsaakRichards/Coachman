// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Piper.h"

#include "c-api.h" // sherpa-onnx C API (third_party/piper/include)

#include <cmath>
#include <cstring>
#include <map>

#ifndef PIPER_DIR
#define PIPER_DIR "/usr/share/harbour-coachman/piper"
#endif

namespace coachman {
namespace {

// A Piper voice at −20 % speed (length_scale 1.2), natural pitch — chosen by the user.
// tokens and espeak-ng-data are the bundled ones; every Piper voice shares them.
const SherpaOnnxOfflineTts *makeTts(const std::string &modelPath)
{
    static const std::string tokens = std::string(PIPER_DIR) + "/tokens.txt";
    static const std::string dataDir = std::string(PIPER_DIR) + "/espeak-ng-data";

    SherpaOnnxOfflineTtsConfig config;
    std::memset(&config, 0, sizeof(config));
    config.model.vits.model = modelPath.c_str();
    config.model.vits.tokens = tokens.c_str();
    config.model.vits.data_dir = dataDir.c_str();
    config.model.vits.noise_scale = 0.667f;
    config.model.vits.noise_scale_w = 0.8f;
    config.model.vits.length_scale = 1.2f;
    config.model.num_threads = 1;
    config.model.provider = "cpu";
    config.max_num_sentences = 1;
    return SherpaOnnxCreateOfflineTts(&config);
}

} // namespace

bool synthesizePiper(const std::string &text, const std::string &modelPath, Bytes &pcm, uint32_t &sampleRate)
{
    static std::map<std::string, const SherpaOnnxOfflineTts *> cache; // one thread at a time
    auto it = cache.find(modelPath);
    if (it == cache.end())
        it = cache.emplace(modelPath, makeTts(modelPath)).first;
    const SherpaOnnxOfflineTts *const tts = it->second;
    if (!tts)
        return false;
    const SherpaOnnxGeneratedAudio *audio = SherpaOnnxOfflineTtsGenerate(tts, text.c_str(), 0, 1.0f);
    if (!audio)
        return false;
    pcm.clear();
    const int n = audio->n;
    if (n > 0) {
        sampleRate = uint32_t(audio->sample_rate);
        float peak = 1e-6f;
        for (int i = 0; i < n; ++i)
            peak = std::max(peak, std::fabs(audio->samples[i]));
        const float gain = std::min(4.0f, (29000.0f / 32767.0f) / peak); // as loud as the music
        pcm.resize(size_t(n) * 2);
        for (int i = 0; i < n; ++i) {
            int v = int(std::lrintf(audio->samples[i] * gain * 32767.0f));
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            pcm[size_t(i) * 2] = uint8_t(v);
            pcm[size_t(i) * 2 + 1] = uint8_t(v >> 8);
        }
    }
    SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
    return n > 0;
}

} // namespace coachman
