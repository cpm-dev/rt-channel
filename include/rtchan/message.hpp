#pragma once

#include <cstddef>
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
// The CRC covers the raw bytes [0, offsetof(crc)): seq through flags, with no padding inside.
static_assert(offsetof(Message, crc) == 33, "CRC byte range must stay padding-free");

}  // namespace rtchan
