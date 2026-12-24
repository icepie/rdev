#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>

namespace tv {
class Loopback {
public:
    using PacketCallback = std::function<void(const uint8_t* opusData, size_t len, uint32_t rtpTs48k)>;

    ~Loopback() { stop(); }
    bool start(PacketCallback onPacket);
    void stop();
    bool running() const { return running_.load(std::memory_order_relaxed); }

private:
    std::jthread thread_;
    std::atomic_bool running_{false};
};
} // namespace tv
