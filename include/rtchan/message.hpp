#pragma once

#include <cstdint>
#include <type_traits>

namespace rtchan {

inline constexpr std::uint8_t kFlagOverrun = 0x01;

// Timestamps are CLOCK_MONOTONIC nanoseconds, in the order they happen:
// scheduled release, actual wakeup, push into the ring.
struct Message {
    std::uint64_t seq;
    std::uint64_t t_sched_ns;
    std::uint64_t t_wake_ns;
    std::uint64_t t_send_ns;
    std::uint8_t flags;
    std::uint8_t crc;
    std::uint8_t reserved[6]{};  // explicit padding: no indeterminate bytes in shared memory
};

static_assert(std::is_trivially_copyable_v<Message>);
static_assert(sizeof(Message) == 40, "Message layout is part of the shared-memory ABI");

}  // namespace rtchan
