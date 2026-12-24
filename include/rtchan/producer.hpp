#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <csignal>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <time.h>
#include <unistd.h>

#include "crc8.hpp"
#include "message.hpp"
#include "shm.hpp"

#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#endif

namespace rtchan::producer_detail {



struct ProducerCounters {
    std::uint64_t sent = 0;
    std::uint64_t dropped = 0;
    std::uint64_t overruns = 0;
};

inline void request_stop(int) noexcept { g_stop_requested = 1; }

inline void install_signal_handlers() {
    struct sigaction action {};
    action.sa_handler = request_stop;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    if (::sigaction(SIGINT, &action, nullptr) != 0 ||
        ::sigaction(SIGTERM, &action, nullptr) != 0) {
        throw std::runtime_error(std::string("sigaction failed: ") + std::strerror(errno));
    }
}



[[nodiscard]] inline timespec to_timespec(std::uint64_t ns) noexcept {
    return timespec{
        .tv_sec = static_cast<time_t>(ns / 1'000'000'000ULL),
        .tv_nsec = static_cast<long>(ns % 1'000'000'000ULL),
    };
}



inline void prefault_memory(void* address, std::size_t size) noexcept {
    const long page_size_raw = ::sysconf(_SC_PAGESIZE);
    const std::size_t page_size = page_size_raw > 0
                                      ? static_cast<std::size_t>(page_size_raw)
                                      : 4096;
    auto* bytes = static_cast<volatile std::uint8_t*>(address);
    for (std::size_t offset = 0; offset < size; offset += page_size) {
        const std::uint8_t value = bytes[offset];
        bytes[offset] = value;
    }
}

[[nodiscard]] inline std::uint8_t compute_message_crc(
    const Message& message) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&message);
    return crc8_sae_j1850(
        std::span<const std::uint8_t>(bytes, offsetof(Message, crc)));
}

}  // namespace rtchan::producer_detail
