// Linux-only process code: CMakeLists builds this target only on Linux.
#include "rtchan/monitor.hpp"

#include <time.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "rtchan/channel.hpp"
#include "rtchan/monitor_options.hpp"

namespace {

using namespace std::chrono_literals;

constexpr auto kPollInterval = 1ms;
constexpr auto kAttachRetry = 100ms;
constexpr std::uint64_t kRefreshIntervalNs = 100'000'000;

volatile std::sig_atomic_t g_stop_requested = 0;

void request_stop(int) noexcept { g_stop_requested = 1; }

void install_signal_handlers() {
    struct sigaction action {};
    action.sa_handler = request_stop;
    sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) != 0 || ::sigaction(SIGTERM, &action, nullptr) != 0) {
        throw std::runtime_error(std::string("sigaction failed: ") + std::strerror(errno));
    }
}

std::uint64_t now_monotonic_ns() noexcept {
    timespec ts{};
    (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
    return rtchan::producer_detail::to_ns(ts);
}

// Events carry CLOCK_MONOTONIC time, the same clock as the message timestamps.
void log_event(std::uint64_t now_ns, const std::string& text) {
    std::cerr << '[' << now_ns << "] " << text << std::endl;
}

// Retries every failure, not only a missing segment: a producer that is just
// starting has one with no size or no header yet. nullptr: timed out or stopped.
std::unique_ptr<rtchan::Channel> attach(const rtchan::MonitorOptions& options) {
    const auto deadline = std::chrono::steady_clock::now() + options.attach_timeout;
    while (g_stop_requested == 0) {
        try {
            return std::make_unique<rtchan::Channel>(options.name, rtchan::Role::Consumer);
        } catch (const std::exception& error) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::cerr << "[ERROR] no producer on " << options.name << ": " << error.what()
                          << '\n';
                return nullptr;
            }
        }
        std::this_thread::sleep_for(kAttachRetry);
    }
    return nullptr;
}

void print_histogram(const char* name, const rtchan::Histogram& histogram) {
    const auto us = [](std::uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
    std::cout << name << " us: p50=" << us(histogram.percentile(50))
              << " p99=" << us(histogram.percentile(99))
              << " p99.9=" << us(histogram.percentile(99.9)) << " max=" << us(histogram.max())
              << '\n';
}

int run(const rtchan::MonitorOptions& options) {
    std::ofstream csv;
    if (!options.csv.empty()) {
        csv.open(options.csv);
        if (!csv) {
            throw std::runtime_error("cannot write " + options.csv);
        }
        csv << "seq,t_sched_ns,t_wake_ns,t_send_ns,t_recv_ns,flags,crc_ok\n";
    }

    const auto shm = attach(options);
    if (!shm) {
        return g_stop_requested != 0 ? 0 : 3;
    }

    const std::uint64_t start_ns = now_monotonic_ns();
    log_event(start_ns, "attached to " + options.name);

    rtchan::MonitorStats stats;
    rtchan::ProducerHealth health(
        shm->heartbeat().load(std::memory_order_acquire), start_ns,
        static_cast<std::uint64_t>(std::chrono::nanoseconds{options.dead_after}.count()));
    std::uint64_t next_refresh_ns = 0;

    const auto drain = [&] {
        rtchan::Message message{};
        while (shm->ring().try_pop(message)) {
            const std::uint64_t recv_ns = now_monotonic_ns();
            const bool crc_ok = stats.record(message, recv_ns);
            if (csv.is_open()) {
                csv << message.seq << ',' << message.t_sched_ns << ',' << message.t_wake_ns << ','
                    << message.t_send_ns << ',' << recv_ns << ','
                    << static_cast<unsigned>(message.flags) << ',' << (crc_ok ? 1 : 0) << '\n';
            }
        }
    };

    while (g_stop_requested == 0 &&
           rtchan::duration_active(start_ns, now_monotonic_ns(), options.duration)) {
        drain();

        const std::uint64_t now_ns = now_monotonic_ns();  // before the heartbeat: see update()
        switch (health.update(now_ns, shm->heartbeat().load(std::memory_order_acquire))) {
            case rtchan::HealthEvent::Died:
                log_event(now_ns, "producer dead: no heartbeat for " +
                                      std::to_string((now_ns - health.last_change_ns()) / 1000) +
                                      " us");
                next_refresh_ns = now_ns;
                break;
            case rtchan::HealthEvent::Recovered:
                log_event(now_ns, "producer recovered");
                break;
            case rtchan::HealthEvent::None:
                break;
        }

        // The old ring is already drained, so nothing is lost by switching.
        if (health.dead() && now_ns >= next_refresh_ns) {
            next_refresh_ns = now_ns + kRefreshIntervalNs;
            if (shm->refresh_if_replaced()) {
                stats.forget_sequence();
                health.follow(shm->heartbeat().load(std::memory_order_acquire));
            }
        }

        std::this_thread::sleep_for(kPollInterval);
    }
    drain();

    std::cout << std::fixed << std::setprecision(3) << "messages: " << stats.messages() << '\n'
              << "lost: " << stats.lost() << '\n'
              << "overruns: " << stats.overruns() << '\n'
              << "corrupt: " << stats.corrupt() << '\n'
              << "dead events: " << health.deaths() << '\n';
    print_histogram("jitter", stats.jitter());
    print_histogram("latency", stats.latency());

    if (csv.is_open()) {
        csv.close();
        if (!csv) {
            throw std::runtime_error("writing " + options.csv + " failed; the file is incomplete");
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    const auto options = rtchan::parse_monitor_options(argc, argv);
    if (!options) {
        std::cerr << "[ERROR] " << options.error() << '\n' << rtchan::kMonitorUsage;
        return 64;
    }
    if (options->help) {
        std::cout << rtchan::kMonitorUsage;
        return 0;
    }

    try {
        install_signal_handlers();
        return run(*options);
    } catch (const std::exception& error) {
        std::cerr << "[ERROR] " << error.what() << '\n';
        return 1;
    }
}
