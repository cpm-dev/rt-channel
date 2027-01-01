#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "producer_options.hpp"  // detail::parse_number, duration_active

namespace rtchan {

// Monitor command-line options (SPEC 5).
struct MonitorOptions {
    std::string name = "/rtchan_spsc";
    std::string csv;  // empty: no CSV
    std::chrono::seconds attach_timeout{10};
    std::chrono::milliseconds dead_after{50};
    std::chrono::seconds duration{0};  // 0: run until signalled
    bool help = false;
};

inline constexpr std::string_view kMonitorUsage =
    "usage: monitor [options]\n"
    "  --name NAME            shared-memory segment (default /rtchan_spsc)\n"
    "  --csv PATH             write one row per message\n"
    "  --attach-timeout-s N   wait this long for a producer (default 10)\n"
    "  --dead-after-ms N      heartbeat silence that means dead, > 0 (default 50)\n"
    "  --duration-s N         stop N seconds after attaching, 0 for never (default 0)\n"
    "  -h, --help             show this help\n";

// On error returns a one-line message; print kMonitorUsage after it.
inline std::expected<MonitorOptions, std::string> parse_monitor_options(int argc,
                                                                        const char* const* argv) {
    MonitorOptions options;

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
        } else if (option == "--csv") {
            if (value.empty()) return bad("a file path");
            options.csv = value;
        } else if (option == "--attach-timeout-s") {
            const auto seconds = detail::parse_number<std::uint32_t>(value);
            if (!seconds) return bad("a number of seconds");
            options.attach_timeout = std::chrono::seconds{*seconds};
        } else if (option == "--dead-after-ms") {
            const auto ms = detail::parse_number<std::uint32_t>(value);
            if (!ms || *ms == 0) return bad("a positive number of milliseconds");
            options.dead_after = std::chrono::milliseconds{*ms};
        } else if (option == "--duration-s") {
            const auto seconds = detail::parse_number<std::uint32_t>(value);
            if (!seconds) return bad("a number of seconds");
            options.duration = std::chrono::seconds{*seconds};
        } else {
            return std::unexpected("unknown option " + std::string(option));
        }
    }
    return options;
}

}  // namespace rtchan
