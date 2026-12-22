#pragma once

#include <charconv>
#include <cstdint>
#include <expected>
#include <ostream>
#include <string>
#include <string_view>

namespace rtchan {

struct ProducerOptions {
    std::uint64_t period_ns = 1'000'000;
    int cpu = 2;
    int rt_priority = 80;
    std::string shm_name = "/rtchan_spsc";
    bool help = false;
};

struct ProducerOptionsError {
    std::string message;
};

namespace detail {

inline std::expected<std::uint64_t, ProducerOptionsError>
parse_u64(std::string_view text) {
    std::uint64_t value = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::unexpected(ProducerOptionsError{"invalid positive integer: " + std::string(text)});
    }
    if (value == 0) {
        return std::unexpected(ProducerOptionsError{"value must be greater than zero: " + std::string(text)});
    }
    return value;
}

inline std::expected<int, ProducerOptionsError>
parse_i32(std::string_view text) {
    int value = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::unexpected(ProducerOptionsError{"invalid integer: " + std::string(text)});
    }
    return value;
}

inline std::string_view usage() {
    return "Usage: producer [--period-ns N] [--cpu N] [--rt-priority N] [--shm-name NAME]";
}

}  // namespace detail

inline std::expected<ProducerOptions, ProducerOptionsError>
parse_producer_options(int argc, char* const argv[]) {
    ProducerOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);

        if (argument == "-h" || argument == "--help") {
            options.help = true;
            return options;
        }

        if (argument == "--period-ns" || argument == "--cpu" ||
            argument == "--rt-priority" || argument == "--shm-name") {
            if (i + 1 >= argc) {
                return std::unexpected(ProducerOptionsError{
                    "missing value for " + std::string(argument)});
            }

            const std::string_view value(argv[++i]);
            if (argument == "--period-ns") {
                auto parsed = detail::parse_u64(value);
                if (!parsed) {
                    return std::unexpected(parsed.error());
                }
                options.period_ns = *parsed;
            } else if (argument == "--cpu") {
                auto parsed = detail::parse_i32(value);
                if (!parsed) {
                    return std::unexpected(parsed.error());
                }
                if (*parsed < 0) {
                    return std::unexpected(ProducerOptionsError{"CPU index must be non-negative"});
                }
                options.cpu = *parsed;
            } else if (argument == "--rt-priority") {
                auto parsed = detail::parse_i32(value);
                if (!parsed) {
                    return std::unexpected(parsed.error());
                }
                if (*parsed < 1 || *parsed > 99) {
                    return std::unexpected(ProducerOptionsError{"RT priority must be between 1 and 99"});
                }
                options.rt_priority = *parsed;
            } else {
                if (value.empty()) {
                    return std::unexpected(ProducerOptionsError{"SHM name must not be empty"});
                }
                options.shm_name = value.front() == '/'
                                       ? std::string(value)
                                       : "/" + std::string(value);
            }
        } else {
            return std::unexpected(ProducerOptionsError{
                "unknown option: " + std::string(argument) + "\n" +
                std::string(detail::usage())});
        }
    }

    return options;
}

inline void print_producer_usage(std::ostream& output) {
    output << detail::usage() << '\n'
           << "  --period-ns N       CLOCK_MONOTONIC deadline period in nanoseconds\n"
           << "  --cpu N             CPU index for affinity\n"
           << "  --rt-priority N     SCHED_FIFO priority (1--99)\n"
           << "  --shm-name NAME     POSIX shared-memory name\n";
}

}  // namespace rtchan
