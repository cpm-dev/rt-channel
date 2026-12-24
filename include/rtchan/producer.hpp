#pragma once

// Pure, portable producer helpers. Process code (signals, sleeping, RT setup)
// lives in src/producer.cpp.

#include <time.h>
#include <unistd.h>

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

inline void prefault_memory(void* address, std::size_t size) noexcept {
    const long page_size_raw = ::sysconf(_SC_PAGESIZE);
    const std::size_t page_size =
        page_size_raw > 0 ? static_cast<std::size_t>(page_size_raw) : 4096;
    auto* bytes = static_cast<volatile std::uint8_t*>(address);
    for (std::size_t offset = 0; offset < size; offset += page_size) {
        const std::uint8_t value = bytes[offset];
        bytes[offset] = value;
    }
}

[[nodiscard]] inline std::uint8_t compute_message_crc(const Message& message) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&message);
    return crc8_sae_j1850(std::span<const std::uint8_t>(bytes, offsetof(Message, crc)));
}

}  // namespace rtchan::producer_detail
