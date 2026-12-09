// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copies bytes between the USB link to the car and the Coachman app's socket,
// one thread per direction. The USB side may be two endpoint files (FunctionFS)
// or one file (the kernel's /dev/usb_accessory); both directions block.
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

class Relay
{
public:
    // carIn: read data from the car; carOut: write data to the car; app: connected socket.
    // The relay does not own carIn/carOut; it owns and closes app.
    // splitPacket: if non-zero, writes to the car never end on a full packet of this size,
    // so the car's bulk read completes without needing a zero-length packet.
    Relay(int carIn, int carOut, int app, std::function<void(const std::string &)> log, size_t splitPacket = 0);
    ~Relay();

    void start();
    // Shuts the app socket down so the app-side thread ends. The car-side thread ends
    // when its read fails, which happens once the car side is closed or disabled.
    void stop();
    bool finished() const { return m_done.load(); }
    size_t bytesFromCar() const { return m_fromCar.load(); }
    size_t bytesToCar() const { return m_toCar.load(); }

private:
    void carToApp();
    void appToCar();
    void end(const std::string &why);

    int m_carIn;
    int m_carOut;
    int m_app;
    size_t m_split;
    std::function<void(const std::string &)> m_log;
    std::thread m_a, m_b;
    std::atomic<bool> m_done{false};
    std::atomic<size_t> m_fromCar{0}, m_toCar{0};
};
