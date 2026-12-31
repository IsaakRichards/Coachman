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
// AudioType: what a sound channel is for
constexpr int kAudioSpeech = 1;
constexpr int kAudioMedia = 3;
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

struct AudioConfig
{
    uint32_t sampleRate = 48000;
    uint32_t bits = 16;
    uint32_t channels = 2;
};

struct ChannelInfo
{
    enum class Kind { Unknown, Sensor, AvOutput, Input, AvInput, Bluetooth, Navigation, Vendor };

    uint32_t id = 0;
    Kind kind = Kind::Unknown;
    int streamType = 0;                    // AvOutput
    int audioType = 0;                     // AvOutput (audio)
    std::vector<AudioConfig> audioConfigs; // AvOutput (audio)
    std::vector<VideoConfig> videoConfigs; // AvOutput (video)
    uint32_t touchWidth = 0;               // Input
    uint32_t touchHeight = 0;
    std::vector<uint32_t> keycodes;        // Input
    std::vector<int> sensorTypes;          // Sensor: what the car can report
    std::string carBluetoothAddress;       // Bluetooth
    std::vector<int> pairingMethods;       // Bluetooth: -1 unavailable, 1 OOB, 2 numeric comparison, 3 passkey, 4 PIN
    int serviceField = 0;                  // which service it is: its field number in the car's list

    std::string describe() const;          // for the log: "sensors (13 10 1)", "bluetooth 00:11:..."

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
    const ChannelInfo *audioChannel(int type) const; // uncompressed
    const ChannelInfo *microphoneChannel() const;    // uncompressed; its audioConfigs may be empty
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

// A steering-wheel or knob button, as an Android keycode.
struct KeyEvent
{
    uint32_t code = 0;
    bool down = false;
};

std::vector<KeyEvent> parseKeyEvents(const uint8_t *data, size_t size); // from an input event
Bytes encodeKeyInputEvent(const KeyEvent &ev); // used by the test head unit

bool parseInputEvent(const uint8_t *data, size_t size, TouchEvent &out, bool &hasTouch);
Bytes encodeTouchInputEvent(const TouchEvent &ev); // used by the test head unit

// Reads a single varint field (status, timestamp, ...) from a small message; returns fallback if absent.
int64_t readVarintField(const uint8_t *data, size_t size, uint32_t field, int64_t fallback);

} // namespace coachman
