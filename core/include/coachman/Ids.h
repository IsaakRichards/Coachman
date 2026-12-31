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
constexpr uint16_t ChannelCloseNotification = 0x0009;
constexpr uint16_t PingRequest = 0x000b;
constexpr uint16_t PingResponse = 0x000c;
constexpr uint16_t NavigationFocusRequest = 0x000d;
constexpr uint16_t NavigationFocusResponse = 0x000e;
constexpr uint16_t ShutdownRequest = 0x000f;
constexpr uint16_t ShutdownResponse = 0x0010;
constexpr uint16_t VoiceSessionRequest = 0x0011;
constexpr uint16_t AudioFocusRequest = 0x0012;
constexpr uint16_t AudioFocusResponse = 0x0013;
constexpr uint16_t CallAvailability = 0x0018;
constexpr uint16_t ServiceDiscoveryUpdate = 0x001a;
constexpr uint16_t UnexpectedMessage = 0x00ff; // "I did not expect what you just sent"
constexpr uint16_t FramingError = 0xffff;      // "I cannot read your frames any more"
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
constexpr uint16_t UpdateUiConfigRequest = 0x8009;
constexpr uint16_t AudioUnderflow = 0x800b; // the car ran out of sound to play

constexpr int kCodecPcm = 1;  // MediaCodecType in SetupRequest
constexpr int kCodecH264 = 3;
} // namespace AvMsg

// Who may play sound in the car: AudioFocusRequest's type and AudioFocusResponse's state.
namespace AudioFocus {
constexpr int Gain = 1;
constexpr int GainTransient = 2; // for a while; others stop
constexpr int GainMayDuck = 3; // for a moment; others go on, quieter
constexpr int Release = 4;

constexpr int StateGain = 1;
constexpr int StateGainTransient = 2;
constexpr int StateLoss = 3;
constexpr int StateLossCanDuck = 4;
constexpr int StateLossTransient = 5;
constexpr int StateGainMediaOnly = 6;
constexpr int StateGuidanceOnly = 7;
} // namespace AudioFocus

namespace InputMsg {
constexpr uint16_t InputEvent = 0x8001;
constexpr uint16_t BindingRequest = 0x8002;
constexpr uint16_t BindingResponse = 0x8003;
} // namespace InputMsg

// The car's sensors (driving status, night mode, ...).
namespace SensorMsg {
constexpr uint16_t Request = 0x8001;  // {1: type, 2: min update period}
constexpr uint16_t Response = 0x8002; // {1: status}
constexpr uint16_t Batch = 0x8003;
constexpr uint16_t Error = 0x8004;
constexpr int kDrivingStatus = 13;
constexpr int kNightMode = 10;
} // namespace SensorMsg

// The car's Bluetooth service: the phone says which phone it is, so the car can pair or
// connect hands-free. Some cars show the phone only once they know which one it is.
namespace BluetoothMsg {
constexpr uint16_t PairingRequest = 0x8001;  // {1: phone address, 2: pairing method}
constexpr uint16_t PairingResponse = 0x8002; // {1: status, 2: already paired}
constexpr uint16_t AuthData = 0x8003;        // {1: passkey or PIN the car shows}
constexpr int kNumericComparison = 2;
constexpr int kPin = 4;
} // namespace BluetoothMsg

// Wireless bootstrap over Bluetooth RFCOMM (before the TCP session starts).
namespace WifiMsg {
constexpr uint16_t StartRequest = 1;   // HU -> phone: ip_address, port
constexpr uint16_t InfoRequest = 2;    // phone -> HU
constexpr uint16_t InfoResponse = 3;   // HU -> phone: ssid, key, bssid, security_mode, ap_type
constexpr uint16_t VersionRequest = 4;
constexpr uint16_t VersionResponse = 5;
constexpr uint16_t ConnectStatus = 6;  // phone -> HU
constexpr uint16_t StartResponse = 7;  // answer to StartRequest: ip_address, port, status
constexpr uint16_t PingRequest = 8;
constexpr uint16_t PingResponse = 9;
constexpr uint16_t ConnectionRejection = 10; // HU -> phone: reason
} // namespace WifiMsg

// RFCOMM service UUID used for the wireless Android Auto bootstrap.
constexpr const char *kWirelessUuid = "4de17a00-52cb-11e6-bdf4-0800200c9a66";
// TCP port head units commonly listen on for wireless projection.
constexpr uint16_t kWirelessDefaultPort = 5288;

} // namespace coachman
