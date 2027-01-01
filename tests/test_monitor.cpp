#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "rtchan/monitor.hpp"
#include "rtchan/monitor_options.hpp"

using rtchan::HealthEvent;
using rtchan::Histogram;
using rtchan::MonitorStats;
using rtchan::ProducerHealth;

namespace {

constexpr std::uint64_t kMs = 1'000'000;

rtchan::Message message(std::uint64_t seq, std::uint64_t jitter_ns = 0, std::uint8_t flags = 0) {
    rtchan::Message m{};
    m.seq = seq;
    m.t_sched_ns = (seq + 1) * kMs;
    m.t_wake_ns = m.t_sched_ns + jitter_ns;
    m.t_send_ns = m.t_wake_ns + 100;
    m.flags = flags;
    m.crc = rtchan::producer_detail::compute_message_crc(m);
    return m;
}

}  // namespace

TEST(Histogram, EmptyReadsZero) {
    const Histogram h;
    EXPECT_EQ(h.percentile(50), 0u);
    EXPECT_EQ(h.max(), 0u);
}

TEST(Histogram, SmallValuesAreExactNearestRank) {
    Histogram h;
    for (std::uint64_t v = 1; v <= 100; ++v) h.record(v);
    EXPECT_EQ(h.percentile(50), 50u);
    EXPECT_EQ(h.percentile(99), 99u);
    EXPECT_EQ(h.percentile(99.9), 100u);
}

TEST(Histogram, PercentilesNeverReadLowAndAtMostOnePart128High) {
    std::mt19937_64 random(1);  // fixed seed: same values every run
    std::vector<std::uint64_t> values(20'000);
    Histogram h;
    for (auto& v : values) {
        v = random() >> (random() % 64);  // every magnitude up to 2^64
        h.record(v);
    }
    std::sort(values.begin(), values.end());

    for (const double p : {1.0, 50.0, 99.0, 99.9, 100.0}) {
        const auto rank =
            static_cast<std::size_t>(std::ceil(p / 100.0 * static_cast<double>(values.size())));
        const std::uint64_t exact = values[rank - 1];
        EXPECT_GE(h.percentile(p), exact) << p;
        EXPECT_LE(h.percentile(p) - exact, exact / 128) << p;
    }
    EXPECT_EQ(h.max(), values.back());
}

TEST(MonitorStats, CountsGapsAsLostCycles) {
    MonitorStats stats;
    for (const std::uint64_t seq : {5u, 6u, 10u}) {  // first message sets the baseline
        EXPECT_TRUE(stats.record(message(seq), message(seq).t_send_ns + 50));
    }
    EXPECT_EQ(stats.messages(), 3u);
    EXPECT_EQ(stats.lost(), 3u);
    EXPECT_EQ(stats.latency().max(), 50u);
}

TEST(MonitorStats, CorruptMessageIsExcludedAndCountsAsLost) {
    MonitorStats stats;
    stats.record(message(0), 2 * kMs);
    auto bad = message(1, 999);
    bad.seq = 1'000'000;
    EXPECT_FALSE(stats.record(bad, 3 * kMs));
    stats.record(message(2), 4 * kMs);

    EXPECT_EQ(stats.corrupt(), 1u);
    EXPECT_EQ(stats.messages(), 2u);
    EXPECT_EQ(stats.lost(), 1u) << "the corrupt seq must not reach the gap count";
    EXPECT_EQ(stats.jitter().count(), 2u);
}

TEST(MonitorStats, OverrunKeepsItsFullLateness) {
    MonitorStats stats;
    stats.record(message(10, 5 * kMs / 2, rtchan::kFlagOverrun), 20 * kMs);
    stats.record(message(13), 21 * kMs);
    EXPECT_EQ(stats.overruns(), 1u);
    EXPECT_EQ(stats.lost(), 2u);
    EXPECT_EQ(stats.jitter().max(), 5 * kMs / 2);
}

TEST(MonitorStats, RestartedSequenceIsNotAGap) {
    MonitorStats stats;
    stats.record(message(500), 502 * kMs);
    stats.forget_sequence();
    stats.record(message(3), 503 * kMs);
    stats.record(message(4), 504 * kMs);
    EXPECT_EQ(stats.lost(), 0u);
}

TEST(ProducerHealth, DiesOnceAfterTheTimeout) {
    ProducerHealth health(7, 0, 50 * kMs);
    EXPECT_EQ(health.update(50 * kMs - 1, 7), HealthEvent::None);
    EXPECT_EQ(health.update(50 * kMs, 7), HealthEvent::Died);
    EXPECT_EQ(health.update(60 * kMs, 7), HealthEvent::None);
    EXPECT_TRUE(health.dead());
    EXPECT_EQ(health.deaths(), 1u);
}

TEST(ProducerHealth, PausedMonitorDoesNotDeclareALiveProducerDead) {
    ProducerHealth health(7, 0, 50 * kMs);
    EXPECT_EQ(health.update(5'000 * kMs, 5'007), HealthEvent::None);
    EXPECT_FALSE(health.dead());
}

TEST(ProducerHealth, NewSegmentRecoversOnlyWhenItsHeartbeatMoves) {
    ProducerHealth health(700, 0, 50 * kMs);
    ASSERT_EQ(health.update(50 * kMs, 700), HealthEvent::Died);
    health.follow(3);
    EXPECT_EQ(health.update(51 * kMs, 3), HealthEvent::None);
    EXPECT_TRUE(health.dead());
    EXPECT_EQ(health.update(52 * kMs, 4), HealthEvent::Recovered);
    EXPECT_FALSE(health.dead());
    EXPECT_EQ(health.update(102 * kMs, 4), HealthEvent::Died) << "timeout restarts on recovery";
}

TEST(ProducerHealth, StalledProducerRecoversOnTheSameSegment) {
    ProducerHealth health(7, 0, 50 * kMs);
    ASSERT_EQ(health.update(50 * kMs, 7), HealthEvent::Died);
    EXPECT_EQ(health.update(80 * kMs, 8), HealthEvent::Recovered);
}

TEST(MonitorOptions, DefaultsMatchSpecAndEveryOptionParses) {
    const std::array defaults{"monitor"};
    const auto d = rtchan::parse_monitor_options(1, defaults.data());
    ASSERT_TRUE(d);
    EXPECT_EQ(d->attach_timeout, std::chrono::seconds{10});
    EXPECT_EQ(d->dead_after, std::chrono::milliseconds{50});
    EXPECT_EQ(d->duration, std::chrono::seconds{0});
    EXPECT_TRUE(d->csv.empty());

    const std::array all{
        "monitor", "--name",          "/x", "--csv",        "a.csv", "--attach-timeout-s",
        "2",       "--dead-after-ms", "20", "--duration-s", "9"};
    const auto o = rtchan::parse_monitor_options(static_cast<int>(all.size()), all.data());
    ASSERT_TRUE(o) << o.error();
    EXPECT_EQ(o->name, "/x");
    EXPECT_EQ(o->csv, "a.csv");
    EXPECT_EQ(o->attach_timeout, std::chrono::seconds{2});
    EXPECT_EQ(o->dead_after, std::chrono::milliseconds{20});
    EXPECT_EQ(o->duration, std::chrono::seconds{9});
}

TEST(MonitorOptions, RejectsInvalidInput) {
    for (const auto& args :
         {std::array{"monitor", "--dead-after-ms", "0"},
          std::array{"monitor", "--duration-s", "-1"}, std::array{"monitor", "--csv", ""},
          std::array{"monitor", "--bogus", "1"}}) {
        EXPECT_FALSE(rtchan::parse_monitor_options(3, args.data())) << args[1];
    }
}
