// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Message IDs of the Android Auto projection protocol, as documented by the
// open-source aasdk project (GPL-3.0) and the aa-proxy-rs project.
#pragma once

#include <cstdint>

namespace coachman {

// Channel 0 always carries control messages.
constexpr uint8_t kControlChannel = 0;

namespace ControlMsg {
constexpr uint16_t VersionRequest = 0x0001;
constexpr uint16_t VersionResponse = 0x0002;
constexpr uint16_t SslHandshake = 0x0003;
constexpr uint16_t AuthComplete = 0x0004;
constexpr uint16_t ServiceDiscoveryRequest = 0x0005;
constexpr uint16_t ServiceDiscoveryResponse = 0x0006;
constexpr uint16_t ChannelOpenRequest = 0x0007;
constexpr uint16_t ChannelOpenResponse = 0x0008;
constexpr uint16_t PingRequest = 0x000b;
constexpr uint16_t PingResponse = 0x000c;
constexpr uint16_t NavigationFocusRequest = 0x000d;
constexpr uint16_t NavigationFocusResponse = 0x000e;
constexpr uint16_t ShutdownRequest = 0x000f;
constexpr uint16_t ShutdownResponse = 0x0010;
constexpr uint16_t VoiceSessionRequest = 0x0011;
constexpr uint16_t AudioFocusRequest = 0x0012;
constexpr uint16_t AudioFocusResponse = 0x0013;
} // namespace ControlMsg

// Messages on audio/video output channels.
namespace AvMsg {
constexpr uint16_t MediaWithTimestamp = 0x0000; // id + u64 timestamp (µs) + data
constexpr uint16_t Media = 0x0001;              // id + data; used for codec config (SPS/PPS)
constexpr uint16_t SetupRequest = 0x8000;
constexpr uint16_t StartIndication = 0x8001;
constexpr uint16_t StopIndication = 0x8002;
constexpr uint16_t SetupResponse = 0x8003;
constexpr uint16_t MediaAck = 0x8004;
constexpr uint16_t InputOpenRequest = 0x8005;
constexpr uint16_t InputOpenResponse = 0x8006;
constexpr uint16_t VideoFocusRequest = 0x8007;
constexpr uint16_t VideoFocusIndication = 0x8008;
} // namespace AvMsg

namespace InputMsg {
constexpr uint16_t InputEvent = 0x8001;
constexpr uint16_t BindingRequest = 0x8002;
constexpr uint16_t BindingResponse = 0x8003;
} // namespace InputMsg

// Wireless bootstrap over Bluetooth RFCOMM (before the TCP session starts).
namespace WifiMsg {
constexpr uint16_t StartRequest = 1;   // HU -> phone: ip_address, port
constexpr uint16_t InfoRequest = 2;    // phone -> HU
constexpr uint16_t InfoResponse = 3;   // HU -> phone: ssid, key, bssid, security_mode, ap_type
constexpr uint16_t VersionRequest = 4;
constexpr uint16_t VersionResponse = 5;
constexpr uint16_t ConnectStatus = 6;  // phone -> HU
constexpr uint16_t StartResponse = 7;  // phone -> HU: ip_address, port, status
constexpr uint16_t PingRequest = 8;
constexpr uint16_t PingResponse = 9;
} // namespace WifiMsg

// RFCOMM service UUID used for the wireless Android Auto bootstrap.
constexpr const char *kWirelessUuid = "4de17a00-52cb-11e6-bdf4-0800200c9a66";
// TCP port head units commonly listen on for wireless projection.
constexpr uint16_t kWirelessDefaultPort = 5288;

} // namespace coachman
