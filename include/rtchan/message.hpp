#pragma once

#include <cstdint>
#include <type_traits>

namespace rtchan {

inline constexpr std::uint32_t kFlagOverrun = 1u << 0;

struct Message {
    std::uint64_t seq;
    std::uint64_t t_send_ns;
    std::uint64_t t_expected_ns;
    std::uint64_t t_wake_ns;
    std::uint32_t flags;
    std::uint32_t reserved;
};

static_assert(std::is_trivially_copyable_v<Message>);

}  // namespace rtchan
