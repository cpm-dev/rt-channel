#include "rtchan/producer.hpp"

int main() {
    using namespace rtchan::producer_detail;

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

