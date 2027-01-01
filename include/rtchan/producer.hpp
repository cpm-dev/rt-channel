#pragma once

// Pure, portable producer helpers. Process code (signals, sleeping, RT setup)
// lives in src/producer.cpp.

#include <time.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "crc8.hpp"
#include "message.hpp"

namespace rtchan::producer_detail {

struct ProducerCounters {
    std::uint64_t sent = 0;
    std::uint64_t dropped = 0;
    std::uint64_t overruns = 0;
};

[[nodiscard]] inline std::uint64_t to_ns(const timespec& ts) noexcept {
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

[[nodiscard]] inline timespec to_timespec(std::uint64_t ns) noexcept {
    return timespec{
        .tv_sec = static_cast<time_t>(ns / 1'000'000'000ULL),
        .tv_nsec = static_cast<long>(ns % 1'000'000'000ULL),
    };
}

[[nodiscard]] inline std::uint8_t compute_message_crc(const Message& message) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&message);
    return crc8_sae_j1850(std::span<const std::uint8_t>(bytes, offsetof(Message, crc)));
}

struct ReleaseUpdate {
    std::uint64_t missed;
    std::uint64_t message_seq;
    std::uint64_t message_sched_ns;
    std::uint64_t next_seq;
    std::uint64_t next_sched_ns;
};

[[nodiscard]] inline ReleaseUpdate release_update(std::uint64_t sequence,
                                                  std::uint64_t scheduled_ns,
                                                  std::uint64_t wake_ns,
                                                  std::uint64_t period_ns) noexcept {
    const std::uint64_t missed = wake_ns >= scheduled_ns + period_ns
                                     ? (wake_ns - scheduled_ns) / period_ns
                                     : 0;
    const std::uint64_t advance = missed + 1;
    return ReleaseUpdate{missed, sequence, scheduled_ns,
                         sequence + advance, scheduled_ns + advance * period_ns};
}

}  // namespace rtchan::producer_detail
