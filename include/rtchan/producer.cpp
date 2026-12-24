#include "rtchan/channel.hpp"
#include "rtchan/producer.hpp"
#include "rtchan/producer_options.hpp"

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

