// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wired Android Auto runs over the Android Open Accessory (AOA) protocol:
// the car is the USB host and the phone the USB device.
//
//  1. The car finds the phone and (unless it already shows Google's accessory
//     IDs 18D1:2D00/2D01) sends vendor control requests on endpoint 0:
//       GET_PROTOCOL (51, device-to-host, 2 bytes: protocol version)
//       SEND_STRING  (52, host-to-device, wIndex = which string) x6
//       START        (53, host-to-device)
//  2. The phone drops off the bus and comes back as 18D1:2D00 with one
//     interface holding a bulk IN and a bulk OUT endpoint.
//  3. The Android Auto byte stream (see Frame.h) flows over those endpoints,
//     starting with the car's VERSION_REQUEST.
//
// This file holds the parts that do not need a USB stack: the control-request
// logic, the FunctionFS descriptor blobs for the phone, and descriptor parsing
// for the PC-side test tool.
#pragma once

#include "coachman/Bytes.h"

#include <array>
#include <string>

namespace coachman {
namespace aoa {

constexpr uint16_t kGoogleVendorId = 0x18D1;
constexpr uint16_t kAccessoryProductId = 0x2D00;
constexpr uint16_t kAccessoryAdbProductId = 0x2D01;

constexpr uint8_t kReqGetProtocol = 51;
constexpr uint8_t kReqSendString = 52;
constexpr uint8_t kReqStart = 53;
constexpr uint8_t kRequestTypeVendor = 0x40;
constexpr uint8_t kDirIn = 0x80;
constexpr uint16_t kProtocolVersion = 2;

enum StringIndex { Manufacturer = 0, Model = 1, Description = 2, Version = 3, Uri = 4, Serial = 5, StringCount = 6 };

inline bool isAccessory(uint16_t vid, uint16_t pid)
{
    return vid == kGoogleVendorId && (pid == kAccessoryProductId || pid == kAccessoryAdbProductId);
}

// struct usb_ctrlrequest, host byte order
struct ControlRequest
{
    uint8_t requestType = 0;
    uint8_t request = 0;
    uint16_t value = 0;
    uint16_t index = 0;
    uint16_t length = 0;

    bool isIn() const { return requestType & kDirIn; }
    bool isVendor() const { return (requestType & 0x60) == kRequestTypeVendor; }
};

// Phone side: answers the car's accessory requests.
class RequestHandler
{
public:
    enum class Action {
        Reply,     // IN request: send reply bytes (may be empty)
        ReadData,  // OUT request: read `length` data bytes, then call onData()
        Ack,       // OUT request without data: accept
        Stall,     // not ours: stall endpoint 0
    };

    Action onSetup(const ControlRequest &req, Bytes &reply);
    void onData(const ControlRequest &req, const uint8_t *data, size_t size);

    bool startRequested() const { return m_start; }
    void clearStart() { m_start = false; }
    const std::string &string(int idx) const { return m_strings[size_t(idx)]; }
    std::string describe() const; // "Android / Android Auto / 2.0.1" for the log

private:
    std::array<std::string, StringCount> m_strings;
    bool m_start = false;
};

// FunctionFS blobs for one vendor-specific interface with a bulk IN (ep1)
// and a bulk OUT (ep2) endpoint, at full, high and super speed.
// allControlRequests sets FUNCTIONFS_ALL_CTRL_RECIP so device-level vendor
// requests (the AOA ones) reach us.
Bytes functionFsDescriptors(bool allControlRequests);
Bytes functionFsStrings(const std::string &interfaceName);

// Host side: finds the first interface's bulk endpoints in a raw configuration
// descriptor (as read from usbfs). Returns false if none.
struct BulkEndpoints
{
    uint8_t interfaceNumber = 0;
    uint8_t in = 0;
    uint8_t out = 0;
    uint16_t maxPacket = 512;
};
bool findBulkEndpoints(const uint8_t *config, size_t size, BulkEndpoints &out);

} // namespace aoa
} // namespace coachman
