#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <csignal>
#include <cstring>
#include <exception>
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

namespace {

constexpr char kShmName[] = "/rtchan_spsc";
constexpr std::uint64_t kPeriodNs = 1'000'000;
constexpr int kTargetCpu = 2;
constexpr int kRtPriority = 80;
constexpr std::size_t kRingCapacity = 1024;

volatile sig_atomic_t g_stop_requested = 0;

struct ProducerCounters {
    std::uint64_t sent = 0;
    std::uint64_t dropped = 0;
    std::uint64_t overruns = 0;
};

void request_stop(int) noexcept { g_stop_requested = 1; }

void install_signal_handlers() {
    struct sigaction action {};
    action.sa_handler = request_stop;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    if (::sigaction(SIGINT, &action, nullptr) != 0 ||
        ::sigaction(SIGTERM, &action, nullptr) != 0) {
        throw std::runtime_error(std::string("sigaction failed: ") + std::strerror(errno));
    }
}

[[nodiscard]] std::uint64_t to_ns(const timespec& ts) noexcept {
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

[[nodiscard]] timespec to_timespec(std::uint64_t ns) noexcept {
    return timespec{
        .tv_sec = static_cast<time_t>(ns / 1'000'000'000ULL),
        .tv_nsec = static_cast<long>(ns % 1'000'000'000ULL),
    };
}

[[nodiscard]] std::uint64_t now_monotonic_ns() noexcept {
    timespec ts{};
    (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
    return to_ns(ts);
}

bool sleep_until(std::uint64_t deadline_ns) noexcept {
#ifdef __linux__
    const timespec deadline = to_timespec(deadline_ns);
    int result = 0;
    do {
        result = ::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr);
    } while (result == EINTR && g_stop_requested == 0);
    return result == 0;
#else
    while (g_stop_requested == 0) {
        const std::uint64_t now = now_monotonic_ns();
        if (now >= deadline_ns) {
            return true;
        }
        const timespec remaining = to_timespec(deadline_ns - now);
        if (::nanosleep(&remaining, nullptr) == 0 || errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
#endif
}

bool harden_realtime_thread(int cpu_core, int priority) {
#ifdef __linux__
    if (::mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        std::cerr << "[WARN] mlockall failed: " << std::strerror(errno) << '\n';
        return false;
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_core, &cpuset);
    const int affinity_error = ::pthread_setaffinity_np(
        ::pthread_self(), sizeof(cpuset), &cpuset);
    if (affinity_error != 0) {
        std::cerr << "[WARN] pthread_setaffinity_np failed: "
                  << std::strerror(affinity_error) << '\n';
        return false;
    }

    sched_param param{};
    param.sched_priority = priority;
    if (::sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
        std::cerr << "[WARN] sched_setscheduler(SCHED_FIFO) failed: "
                  << std::strerror(errno) << '\n';
        return false;
    }
    return true;
#else
    (void)cpu_core;
    (void)priority;
    std::cerr << "[WARN] Real-time hardening is only available on Linux.\n";
    return false;
#endif
}

void prefault_memory(void* address, std::size_t size) noexcept {
    //pre-fault the memory by touching each page to avoid page faults during real-time operation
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

[[nodiscard]] std::uint8_t compute_message_crc(const rtchan::Message& message) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&message);
    return rtchan::crc8_sae_j1850(
        std::span<const std::uint8_t>(bytes, offsetof(rtchan::Message, crc)));
}

}  // namespace

int main() {
    try {
        install_signal_handlers();
        rtchan::ShmSegment<rtchan::Message, kRingCapacity> shm(kShmName, true);
        auto* const layout = shm.layout();
        prefault_memory(layout, sizeof(*layout));

        if (!harden_realtime_thread(kTargetCpu, kRtPriority)) {
            std::cerr << "[WARN] Running in degraded (non-RT) mode.\n";
        }

        std::uint64_t scheduled_ns = now_monotonic_ns() + kPeriodNs;
        std::uint64_t sequence = 0;
        ProducerCounters stats{};

        std::cout << "Producer active (1 kHz). Ctrl+C to stop.\n";
        while (g_stop_requested == 0) {
            if (!sleep_until(scheduled_ns) || g_stop_requested != 0) {
                break;
            }

            const std::uint64_t wake_ns = now_monotonic_ns();
            const bool overrun = wake_ns >= scheduled_ns + kPeriodNs;
            if (overrun) {
                const std::uint64_t missed = (wake_ns - scheduled_ns) / kPeriodNs;
                stats.overruns += missed;
                scheduled_ns += missed * kPeriodNs;
            }

            rtchan::Message message{};
            message.seq = sequence++;
            message.t_sched_ns = scheduled_ns;
            message.t_wake_ns = wake_ns;
            message.flags = overrun ? rtchan::kFlagOverrun : std::uint8_t{0};
            message.t_send_ns = now_monotonic_ns();
            message.crc = compute_message_crc(message);

            if (shm.ring().try_push(message)) {
                ++stats.sent;
            } else {
                ++stats.dropped;
            }
            shm.heartbeat().fetch_add(1, std::memory_order_release);
            scheduled_ns += kPeriodNs;
        }

        std::cout << "\n--- Producer Summary ---\n"
                  << "Sent:     " << stats.sent << '\n'
                  << "Dropped:  " << stats.dropped << '\n'
                  << "Overruns: " << stats.overruns << '\n';
        shm.unlink();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[ERROR] " << error.what() << '\n';
        return 1;
    }
}

