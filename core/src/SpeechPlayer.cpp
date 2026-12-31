// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/SpeechPlayer.h"

#include "coachman/Ids.h"

#include <algorithm>

namespace coachman {

namespace {
constexpr int64_t kAnswerUs = 700000;   // longer than this, a turn is missed
constexpr int64_t kStaleUs = 6000000;
constexpr int64_t kLeadUs = 300000;     // sent ahead of time
constexpr int64_t kTailUs = 450000;     // wait for the car to play ALL we sent (> kLeadUs)
                                        // before stopping, so no leftover replays on the next prompt
constexpr int kQuietMs = 500;           // before the first word, while the car opens the channel and other sound ducks
} // namespace

SpeechPlayer::SpeechPlayer(const AudioConfig &config, Callbacks callbacks)
    : m_config(config), m_cb(std::move(callbacks))
{
    const size_t frames = config.sampleRate == 44100 || config.sampleRate == 48000 ? 2048 : 1024;
    m_chunk = frames * config.channels * 2;
    m_bytesPerUs = double(config.sampleRate) * config.channels * 2 / 1e6;
}

void SpeechPlayer::say(const Bytes &mono, uint32_t rate, int64_t nowUs)
{
    const size_t in = mono.size() / 2;
    if (in == 0 || rate == 0)
        return;
    const auto sample = [&](size_t i) { return int(int16_t(uint16_t(mono[2 * i] | (mono[2 * i + 1] << 8)))); };
    const size_t quiet = size_t(m_config.sampleRate) * kQuietMs / 1000;
    const size_t out = size_t(uint64_t(in) * m_config.sampleRate / rate);
    Item item;
    item.sinceUs = nowUs;
    item.pcm.assign(quiet * m_config.channels * 2, 0);
    item.pcm.reserve((quiet + out) * m_config.channels * 2 + m_chunk);
    for (size_t i = 0; i < out; ++i) {
        const double at = double(i) * rate / m_config.sampleRate;
        const size_t k = size_t(at);
        const int a = sample(k), b = k + 1 < in ? sample(k + 1) : 0;
        const int v = int(a + (b - a) * (at - double(k)));
        for (uint32_t c = 0; c < m_config.channels; ++c) {
            item.pcm.push_back(uint8_t(v));
            item.pcm.push_back(uint8_t(v >> 8));
        }
    }
    item.pcm.resize((item.pcm.size() + m_chunk - 1) / m_chunk * m_chunk, 0);
    m_queue.push_back(std::move(item));

    if (m_state != State::Idle) {
        m_cb.log("speech: queued while busy (" + std::to_string(m_queue.size()) + " waiting)");
        return;
    }
    m_state = State::Asking;
    m_sinceUs = nowUs;
    // Always ask the car for focus, even while our own music plays: without it the car
    // does not play the speech channel (the directions pile up and only come out once the
    // music stops). GainMayDuck lets the music keep going, quieter.
    m_asked = true;
    m_cb.log(std::string("speech: asking focus (GainMayDuck), music ") + (m_cb.musicPlays() ? "on" : "off"));
    m_cb.requestFocus(AudioFocus::GainMayDuck);
}

void SpeechPlayer::begin(int64_t nowUs)
{
    m_cb.log("speech: begin — ducking music, starting the speech channel");
    m_cb.duckMusic(true);
    m_cb.start();
    m_state = State::Speaking;
    m_current = std::move(m_queue.front().pcm);
    m_queue.pop_front();
    m_sent = 0;
    m_sinceUs = nowUs;
    tick(nowUs);
}

void SpeechPlayer::tick(int64_t nowUs)
{
    if (m_state == State::Asking) {
        if (nowUs - m_sinceUs > kAnswerUs)
            begin(nowUs); // it does not answer; the driver still needs to know
        return;
    }
    if (m_state != State::Speaking)
        return;
    const int64_t played = nowUs - m_sinceUs;
    while (m_sent < m_current.size() && double(m_sent) / m_bytesPerUs < double(played + kLeadUs)) {
        if (!m_cb.hasRoom(nowUs))
            return;
        m_cb.send(uint64_t(m_sinceUs) + uint64_t(double(m_sent) / m_bytesPerUs), m_current.data() + m_sent, m_chunk);
        m_sent += m_chunk;
    }
    if (m_sent < m_current.size() || double(played) < double(m_current.size()) / m_bytesPerUs + double(kTailUs))
        return;
    while (!m_queue.empty() && nowUs - m_queue.front().sinceUs > kStaleUs)
        m_queue.pop_front();
    if (m_queue.empty()) {
        finish(nowUs);
        return;
    }
    m_current = std::move(m_queue.front().pcm); // on the same stream, whose clock goes on
    m_queue.pop_front();
    m_sent = 0;
    m_sinceUs = nowUs;
}

void SpeechPlayer::finish(int64_t)
{
    m_cb.log("speech: done");
    m_cb.stop();
    m_cb.duckMusic(false);
    m_state = State::Idle;
    // Release the focus only when our own music is not playing. While it is, we never
    // took full focus — we only asked the car to duck it for a moment — so releasing
    // would tell the car we are done with all audio and it would pause the music.
    if (m_asked && !m_cb.musicPlays())
        m_cb.requestFocus(AudioFocus::Release);
    m_asked = false;
}

bool SpeechPlayer::onFocus(int state, bool unsolicited, int64_t nowUs)
{
    if (m_state != State::Asking || unsolicited)
        return false;
    m_cb.log("speech: car answered focus " + std::to_string(state));
    if (state == AudioFocus::StateLossTransient) { // a call
        m_cb.log("speech: not now, says the car");
        m_queue.clear();
        m_state = State::Idle;
        m_asked = false;
        return true;
    }
    // Some cars answer "loss" here and mean the other sound's.
    begin(nowUs);
    return true;
}

} // namespace coachman
