#pragma once

// Pure, portable monitor logic (SPEC 5.2, 5.3). Process code (attaching,
// polling, signals, output) lives in src/monitor.cpp.

#include <cstdint>
#include <optional>

#include "histogram.hpp"
#include "message.hpp"
#include "producer.hpp"

namespace rtchan {

// What the monitor learns from the messages themselves (SPEC 5.2).
class MonitorStats {
   public:
    // Returns whether the message's CRC was correct.
    bool record(const Message& message, std::uint64_t recv_ns) noexcept {
        if (producer_detail::compute_message_crc(message) != message.crc) {
            // No field can be trusted, seq included. The next good message then
            // shows a gap, so a corrupt cycle also counts as lost.
            ++corrupt_;
            return false;
        }

        ++messages_;
        if (last_seq_ && message.seq > *last_seq_) {
            lost_ += message.seq - *last_seq_ - 1;
        }
        last_seq_ = message.seq;
        if ((message.flags & kFlagOverrun) != 0) {
            ++overruns_;
        }
        jitter_.record(message.t_wake_ns - message.t_sched_ns);
        latency_.record(recv_ns - message.t_send_ns);
        return true;
    }

    // A restarted producer counts from 0 again: don't compare across segments.
    void forget_sequence() noexcept { last_seq_.reset(); }

    [[nodiscard]] std::uint64_t messages() const noexcept { return messages_; }
    [[nodiscard]] std::uint64_t lost() const noexcept { return lost_; }
    [[nodiscard]] std::uint64_t overruns() const noexcept { return overruns_; }
    [[nodiscard]] std::uint64_t corrupt() const noexcept { return corrupt_; }
    [[nodiscard]] const Histogram& jitter() const noexcept { return jitter_; }
    [[nodiscard]] const Histogram& latency() const noexcept { return latency_; }

   private:
    std::optional<std::uint64_t> last_seq_;
    std::uint64_t messages_ = 0;
    std::uint64_t lost_ = 0;
    std::uint64_t overruns_ = 0;
    std::uint64_t corrupt_ = 0;
    Histogram jitter_;
    Histogram latency_;
};

enum class HealthEvent : std::uint8_t { None, Died, Recovered };

// Decides from the heartbeat alone whether the producer is alive (SPEC 5.3).
// A full ring stops messages but not the heartbeat, so a slow monitor is never
// mistaken for a dead producer.
class ProducerHealth {
   public:
    ProducerHealth(std::uint64_t heartbeat, std::uint64_t now_ns,
                   std::uint64_t dead_after_ns) noexcept
        : heartbeat_(heartbeat), changed_ns_(now_ns), dead_after_ns_(dead_after_ns) {}

    // Read `now_ns` BEFORE `heartbeat`. The other way round, a monitor paused
    // between the two reads would pair an old heartbeat with a late time and
    // report a live producer as dead.
    HealthEvent update(std::uint64_t now_ns, std::uint64_t heartbeat) noexcept {
        if (heartbeat != heartbeat_) {
            heartbeat_ = heartbeat;
            changed_ns_ = now_ns;
            if (dead_) {
                dead_ = false;
                return HealthEvent::Recovered;
            }
            return HealthEvent::None;
        }
        if (!dead_ && now_ns - changed_ns_ >= dead_after_ns_) {
            dead_ = true;
            ++deaths_;
            return HealthEvent::Died;
        }
        return HealthEvent::None;
    }

    // The monitor moved to a new segment. Still dead until this heartbeat moves.
    void follow(std::uint64_t heartbeat) noexcept { heartbeat_ = heartbeat; }

    [[nodiscard]] bool dead() const noexcept { return dead_; }
    [[nodiscard]] std::uint64_t deaths() const noexcept { return deaths_; }
    [[nodiscard]] std::uint64_t last_change_ns() const noexcept { return changed_ns_; }

   private:
    std::uint64_t heartbeat_;
    std::uint64_t changed_ns_;
    std::uint64_t dead_after_ns_;
    std::uint64_t deaths_ = 0;
    bool dead_ = false;
};

}  // namespace rtchan
