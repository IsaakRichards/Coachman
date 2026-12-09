// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Relay.h"

#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

namespace {
constexpr size_t kChunk = 16384; // a multiple of every bulk max-packet size

bool writeAll(int fd, const char *p, size_t n)
{
    while (n) {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += w;
        n -= size_t(w);
    }
    return true;
}
} // namespace

Relay::Relay(int carIn, int carOut, int app, std::function<void(const std::string &)> log, size_t splitPacket)
    : m_carIn(carIn), m_carOut(carOut), m_app(app), m_split(splitPacket), m_log(std::move(log))
{
}

Relay::~Relay()
{
    stop();
    if (m_a.joinable())
        m_a.join();
    if (m_b.joinable())
        m_b.join();
    ::close(m_app);
}

void Relay::start()
{
    m_a = std::thread(&Relay::carToApp, this);
    m_b = std::thread(&Relay::appToCar, this);
}

void Relay::stop()
{
    ::shutdown(m_app, SHUT_RDWR);
}

void Relay::end(const std::string &why)
{
    if (!m_done.exchange(true) && m_log)
        m_log(why);
    ::shutdown(m_app, SHUT_RDWR); // wakes the other direction if it waits on the app
}

void Relay::carToApp()
{
    char buf[kChunk];
    for (;;) {
        const ssize_t n = ::read(m_carIn, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            end(n == 0 ? "car closed the link" : std::string("car link: ") + std::strerror(errno));
            return;
        }
        m_fromCar += size_t(n);
        if (!writeAll(m_app, buf, size_t(n))) {
            end("app went away");
            return;
        }
    }
}

void Relay::appToCar()
{
    char buf[kChunk];
    for (;;) {
        const ssize_t n = ::read(m_app, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            end("app closed the link");
            return;
        }
        size_t len = size_t(n);
        bool ok;
        if (m_split && len > 1 && len % m_split == 0)
            ok = writeAll(m_carOut, buf, len - 1) && writeAll(m_carOut, buf + len - 1, 1);
        else
            ok = writeAll(m_carOut, buf, len);
        if (!ok) {
            end(std::string("writing to the car: ") + std::strerror(errno));
            return;
        }
        m_toCar += size_t(n);
    }
}
