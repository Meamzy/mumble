#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <mutex>

namespace screen_share {
using Clock = std::chrono::steady_clock;

class RateBudget {
public:
    RateBudget(std::size_t bytesPerSecond, std::size_t packetsPerSecond, std::chrono::milliseconds burst,
               Clock::time_point now = Clock::now())
        : byteRate(static_cast<double>(bytesPerSecond)), packetRate(static_cast<double>(packetsPerSecond)),
          byteCapacity(byteRate * std::chrono::duration<double>(burst).count()),
          packetCapacity(packetRate * std::chrono::duration<double>(burst).count()),
          bytes(byteCapacity), packets(packetCapacity), updated(now) {}

    bool take(std::size_t amount, std::size_t copies = 1, Clock::time_point now = Clock::now()) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (now > updated) {
            const auto elapsed = std::chrono::duration<double>(now - updated).count();
            bytes = (std::min)(byteCapacity, bytes + elapsed * byteRate);
            packets = (std::min)(packetCapacity, packets + elapsed * packetRate);
            updated = now;
        }
        // Charge both buckets together, including all copies of a fanout packet.
        const auto cost = static_cast<double>(amount) * static_cast<double>(copies);
        if (bytes < cost || packets < static_cast<double>(copies)) return false;
        bytes -= cost;
        packets -= static_cast<double>(copies);
        return true;
    }

private:
    const double byteRate, packetRate, byteCapacity, packetCapacity;
    double bytes, packets;
    Clock::time_point updated;
    std::mutex mutex;
};

constexpr std::size_t MaxMediaPacket = 4096;
// Account for RTP/RTCP plus estimated datagram overhead. Transport handshakes
// and stock Mumble traffic are outside this application budget.
constexpr std::size_t DatagramOverhead = 64;
constexpr unsigned DefaultEgressKbps = 80000;
constexpr unsigned MinimumEgressKbps = 1000;
constexpr unsigned MaximumEgressKbps = 320000;

struct ProcessBudget {
    RateBudget egress;
    RateBudget repair;
    RateBudget offers{0, 12, std::chrono::milliseconds(1500)};

    explicit ProcessBudget(unsigned egressKbps)
        : egress(static_cast<std::size_t>(egressKbps) * 125, (std::max)(egressKbps, DefaultEgressKbps) / 4,
                 std::chrono::milliseconds(500)),
          repair(static_cast<std::size_t>(egressKbps) * 125 / 10, 1500, std::chrono::milliseconds(500)) {}
};
}
