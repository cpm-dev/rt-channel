// Linux-only process code: CMakeLists builds this target only on Linux.
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <time.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

#include "rtchan/channel.hpp"
#include "rtchan/producer.hpp"
#include "rtchan/producer_options.hpp"

namespace {

using namespace rtchan::producer_detail;

volatile std::sig_atomic_t g_stop_requested = 0;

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

[[nodiscard]] std::uint64_t now_monotonic_ns() noexcept {
    timespec ts{};
    (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
    return to_ns(ts);
}

bool sleep_until(std::uint64_t deadline_ns) noexcept {
    const timespec deadline = to_timespec(deadline_ns);
    int result = 0;
    do {
        result = ::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr);
    } while (result == EINTR && g_stop_requested == 0);
    return result == 0;
}

// After mlockall: fault in stack pages the loop may grow into, so MCL_FUTURE
// locks them now instead of faulting during the loop
void prefault_stack() noexcept {
    volatile std::array<std::byte, 64 * 1024> stack{};
    (void)stack;
}

// Attempts every step even when an earlier one fails, so one run reports
// every problem. Returns true only if all requested steps succeeded.
bool harden_realtime_thread(int cpu_core, int priority) {
    bool ok = true;

    if (::mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        std::cerr << "[ERROR] mlockall failed: " << std::strerror(errno) << '\n';
        ok = false;
    }

    if (cpu_core >= 0) {  // -1 means "don't pin": a choice, not a failure
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(static_cast<std::size_t>(cpu_core), &cpuset);
        // Returns the error number; does not set errno.
        if (const int error = ::pthread_setaffinity_np(::pthread_self(), sizeof(cpuset), &cpuset);
            error != 0) {
            std::cerr << "[ERROR] pinning to CPU " << cpu_core
                      << " failed: " << std::strerror(error) << '\n';
            ok = false;
        }
    }

    const sched_param param{.sched_priority = priority};
    if (::sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
        std::cerr << "[ERROR] SCHED_FIFO at priority " << priority
                  << " failed: " << std::strerror(errno) << '\n';
        ok = false;
    }

    return ok;
}

}  // namespace

int main(int argc, char* argv[]) {
    const auto parsed = rtchan::parse_producer_options(argc, argv);
    if (!parsed) {
        std::cerr << "[ERROR] " << parsed.error() << '\n' << rtchan::kProducerUsage;
        return 64;
    }

    const rtchan::ProducerOptions& options = *parsed;
    if (options.help) {
        std::cout << rtchan::kProducerUsage;
        return 0;
    }

    try {
        install_signal_handlers();
        // Fail closed (SPEC 4.1): numbers from a run without full RT setup look
        // valid and aren't. RT setup comes before the segment exists, so a
        // refused run leaves nothing behind; MCL_FUTURE locks the segment
        // when it is mapped.
        if (!harden_realtime_thread(options.cpu, options.priority)) {
            std::cerr << "[ERROR] real-time setup failed; refusing to run\n";
            return 3;
        }
        rtchan::Channel shm(options.name, rtchan::Role::Producer);
        prefault_stack();  // the one region MCL_CURRENT doesn't cover ahead of time
        const auto period_ns = static_cast<std::uint64_t>(options.period.count());
        const std::uint64_t start_ns = now_monotonic_ns();
        const auto duration_ns =
            static_cast<std::uint64_t>(options.duration.count()) * 1'000'000'000ULL;
        std::uint64_t scheduled_ns = start_ns + period_ns;
        std::uint64_t sequence = 0;
        std::uint64_t cycles = 0;
        ProducerCounters stats{};

        std::cout << "Producer active (period=" << period_ns << " ns). Ctrl+C to stop.\n";
        while (g_stop_requested == 0 &&
               rtchan::duration_active(start_ns, now_monotonic_ns(), options.duration)) {
            if (!sleep_until(scheduled_ns) || g_stop_requested != 0) {
                break;
            }

            ++cycles;
            if (rtchan::inject_overrun_on_cycle(cycles, options.inject_overrun_every)) {
                const std::uint64_t next_release_ns = scheduled_ns + period_ns;
                while (now_monotonic_ns() < next_release_ns) {
                }
            }

            const std::uint64_t wake_ns = now_monotonic_ns();
            const bool overrun = wake_ns >= scheduled_ns + period_ns;
            if (overrun) {
                const std::uint64_t missed = (wake_ns - scheduled_ns) / period_ns;
                stats.overruns += missed;
                sequence += missed;
                scheduled_ns += missed * period_ns;
            }

            rtchan::Message message{};
            message.seq = sequence++;
            message.t_sched_ns = scheduled_ns;
            message.t_wake_ns = wake_ns;
            message.flags = overrun ? rtchan::kFlagOverrun : std::uint8_t{0};
            message.t_send_ns = now_monotonic_ns();
            message.crc = compute_message_crc(message);

            //Backpressure: if the ring is full, drop the message and continue.
            if (shm.ring().try_push(message)) {
                ++stats.sent;
            } else {
                ++stats.dropped;
            }
            shm.heartbeat().fetch_add(1, std::memory_order_release);
            scheduled_ns += period_ns;
        }

        std::cout << "\n--- Producer Summary ---\n"
                  << "Sent:     " << stats.sent << '\n'
                  << "Dropped:  " << stats.dropped << '\n'
                  << "Overruns: " << stats.overruns << '\n';
        shm.unlink();
        return 0;
    } catch (const rtchan::ProducerConflict& conflict) {
        std::cerr << "[ERROR] " << conflict.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "[ERROR] " << error.what() << '\n';
        return 1;
    }
}

