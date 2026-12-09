// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The few Android Auto protobuf messages Coachman needs, with field numbers
// following aasdk's .proto definitions.
#pragma once

#include "coachman/Bytes.h"

#include <string>
#include <vector>

namespace coachman {

// AVStreamType / VideoResolution / VideoFPS enums
constexpr int kStreamAudio = 1;
constexpr int kStreamVideo = 3;
constexpr int kRes480p = 1;
constexpr int kRes720p = 2;
constexpr int kRes1080p = 3;
constexpr int kFps30 = 1;
constexpr int kFps60 = 2;

struct VideoConfig
{
    int resolution = kRes480p;
    int fps = kFps30;
    uint32_t marginWidth = 0;
    uint32_t marginHeight = 0;
    uint32_t dpi = 0;

    int width() const;
    int height() const;
    int framesPerSecond() const { return fps == kFps60 ? 60 : 30; }
};

struct ChannelInfo
{
    enum class Kind { Unknown, Sensor, AvOutput, Input, AvInput, Bluetooth, Navigation, Vendor };

    uint32_t id = 0;
    Kind kind = Kind::Unknown;
    int streamType = 0;                    // AvOutput
    int audioType = 0;                     // AvOutput (audio)
    std::vector<VideoConfig> videoConfigs; // AvOutput (video)
    uint32_t touchWidth = 0;               // Input
    uint32_t touchHeight = 0;
    std::vector<uint32_t> keycodes;        // Input

    bool isVideo() const { return kind == Kind::AvOutput && streamType == kStreamVideo; }
};

struct ServiceDiscovery
{
    std::vector<ChannelInfo> channels;
    std::string headUnitName;
    std::string carModel;
    std::string carYear;
    std::string manufacturer;
    std::string model;
    std::string swVersion;
    bool leftHandDrive = true;

    const ChannelInfo *videoChannel() const;
    const ChannelInfo *inputChannel() const;
};

bool parseServiceDiscovery(const uint8_t *data, size_t size, ServiceDiscovery &out);
Bytes encodeServiceDiscovery(const ServiceDiscovery &sd); // used by the test head unit

struct TouchPoint
{
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t pointerId = 0;
};

struct TouchEvent
{
    enum class Action { Press = 0, Release = 1, Drag = 2, PointerDown = 5, PointerUp = 6 };

    uint64_t timestamp = 0;
    Action action = Action::Press;
    uint32_t actionIndex = 0;
    std::vector<TouchPoint> points;
};

bool parseInputEvent(const uint8_t *data, size_t size, TouchEvent &out, bool &hasTouch);
Bytes encodeTouchInputEvent(const TouchEvent &ev); // used by the test head unit

// Reads a single varint field (status, timestamp, ...) from a small message; returns fallback if absent.
int64_t readVarintField(const uint8_t *data, size_t size, uint32_t field, int64_t fallback);

} // namespace coachman
