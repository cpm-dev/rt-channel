#pragma once

#include <cstdint>
#include <type_traits>

namespace rtchan {

inline constexpr std::uint8_t kFlagOverrun = 0x01;

struct Message {
    std::uint64_t seq;
    std::uint64_t t_sched_ns;
    std::uint64_t t_wake_ns;
    std::uint64_t t_send_ns;
    std::uint8_t flags;
    std::uint8_t crc;
};

static_assert(std::is_trivially_copyable_v<Message>);

}  // namespace rtchan
