#pragma once

#include <charconv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace rtchan {

// Producer command-line options (SPEC 4.1).
struct ProducerOptions {
    std::string name = "/rtchan_spsc";
    std::chrono::nanoseconds period = std::chrono::milliseconds{1};
    int priority = 80;
    int cpu = 3;                             // -1: do not pin
    std::chrono::seconds duration{0};        // 0: run until signalled
    std::uint64_t inject_overrun_every = 0;  // 0: off
    bool help = false;
};

inline constexpr std::string_view kProducerUsage =
    "usage: producer [options]\n"
    "  --name NAME                   shared-memory segment (default /rtchan_spsc)\n"
    "  --period-us N                 period in microseconds, > 0 (default 1000)\n"
    "  --priority N                  SCHED_FIFO priority, 1-99 (default 80)\n"
    "  --cpu N                       CPU to pin to, -1 for none (default 3)\n"
    "  --duration-s N                stop after N seconds, 0 for never (default 0)\n"
    "  --inject-overrun-every N      overrun every N cycles, 0 for never (default 0)\n"
    "  -h, --help                    show this help\n";

namespace detail {

template <typename T>
std::optional<T> parse_number(std::string_view text) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

}  // namespace detail

// On error returns a one-line message; print kProducerUsage after it.
inline std::expected<ProducerOptions, std::string> parse_producer_options(int argc,
                                                                          const char* const* argv) {
    ProducerOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "-h" || option == "--help") {
            options.help = true;
            return options;
        }

        const std::string_view value = i + 1 < argc ? argv[++i] : "";
        const auto bad = [&](std::string_view expected) {
            return std::unexpected(std::string(option) + " expects " + std::string(expected) +
                                   (value.empty() ? "" : ", got '" + std::string(value) + "'"));
        };

        if (option == "--name") {
            if (value.empty()) return bad("a segment name");
            options.name = value;
        } else if (option == "--period-us") {
            const auto us = detail::parse_number<std::uint32_t>(value);
            if (!us || *us == 0) return bad("a positive number of microseconds");
            options.period = std::chrono::microseconds{*us};
        } else if (option == "--priority") {
            const auto priority = detail::parse_number<int>(value);
            if (!priority || *priority < 1 || *priority > 99) return bad("a priority from 1 to 99");
            options.priority = *priority;
        } else if (option == "--cpu") {
            const auto cpu = detail::parse_number<int>(value);
            if (!cpu || *cpu < -1) return bad("a CPU index, or -1 for none");
            options.cpu = *cpu;
        } else if (option == "--duration-s") {
            const auto seconds = detail::parse_number<std::uint32_t>(value);
            if (!seconds) return bad("a number of seconds");
            options.duration = std::chrono::seconds{*seconds};
        } else if (option == "--inject-overrun-every") {
            const auto every = detail::parse_number<std::uint64_t>(value);
            if (!every) return bad("a cycle count");
            options.inject_overrun_every = *every;
        } else {
            return std::unexpected("unknown option " + std::string(option));
        }
    }
    return options;
}

inline bool duration_active(std::uint64_t start_ns,
                            std::uint64_t now_ns,
                            std::chrono::seconds duration) noexcept {
    if (duration == std::chrono::seconds::zero()) {
        return true;
    }
    if (now_ns < start_ns) {
        return true;
    }
    const auto duration_ns =
        static_cast<std::uint64_t>(duration.count()) * 1'000'000'000ULL;
    return now_ns - start_ns < duration_ns;
}

inline bool inject_overrun_on_cycle(std::uint64_t cycle,
                                    std::uint64_t every) noexcept {
    return every != 0 && cycle != 0 && cycle % every == 0;
}

}  // namespace rtchan
