#include "rtchan/channel.hpp"
#include "rtchan/producer.hpp"
#include "rtchan/producer_options.hpp"

inline volatile sig_atomic_t g_stop_requested = 0;

[[nodiscard]] inline std::uint64_t now_monotonic_ns() noexcept {
    timespec ts{};
    (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
    return to_ns(ts);
}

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

inline void request_stop(int) noexcept { g_stop_requested = 1; }

inline bool sleep_until(std::uint64_t deadline_ns) noexcept {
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

inline bool harden_realtime_thread(int cpu_core, int priority) {
#ifdef __linux__
    if (::mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        std::cerr << "[WARN] mlockall failed: " << std::strerror(errno) << '\n';
        return false;
    }
    if (cpu_core < 0) {
    return false;
    }
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(static_cast<std::size_t>(cpu_core), &cpuset);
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


int main(int argc, char* argv[]) {
    using namespace rtchan::producer_detail;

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
        rtchan::Channel shm(options.name, rtchan::Role::Producer);
        auto* const layout = shm.layout();
        prefault_memory(layout, sizeof(*layout));

        if (!harden_realtime_thread(options.cpu, options.priority)) {
            std::cerr << "[WARN] Running in degraded (non-RT) mode.\n";
        }

        const auto period_ns = static_cast<std::uint64_t>(options.period.count());
        std::uint64_t scheduled_ns = now_monotonic_ns() + period_ns;
        std::uint64_t sequence = 0;
        ProducerCounters stats{};

        std::cout << "Producer active (period=" << period_ns << " ns). Ctrl+C to stop.\n";
        while (g_stop_requested == 0) {
            if (!sleep_until(scheduled_ns) || g_stop_requested != 0) {
                break;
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

