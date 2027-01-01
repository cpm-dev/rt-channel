#include <gtest/gtest.h>

#include <cstdint>

#include "rtchan/producer.hpp"

namespace producer = rtchan::producer_detail;

TEST(ProducerTest, ComputeMessageCRC) {
    rtchan::Message message{1, 2, 3, 4, 5, 6};
    EXPECT_EQ(producer::compute_message_crc(message), 0x59);
}

TEST(ProducerTest, TimespecConversionRoundTripsNanoseconds) {
    constexpr std::uint64_t nanoseconds = 3'456'789'012ULL;
    EXPECT_EQ(producer::to_ns(producer::to_timespec(nanoseconds)), nanoseconds);
}

TEST(ProducerTest, LateReleaseKeepsItsTimestampAndSkipsMissedCyclesAfterward) {
    constexpr std::uint64_t period_ns = 1'000'000;
    const auto release =
        producer::release_update(10, 10 * period_ns, 12'500'000, period_ns);

    EXPECT_EQ(release.missed, 2u);
    EXPECT_EQ(release.message_seq, 10u);
    EXPECT_EQ(release.message_sched_ns, 10'000'000u);
    EXPECT_EQ(release.next_seq, 13u);
    EXPECT_EQ(release.next_sched_ns, 13'000'000u);
}

TEST(ProducerTest, OnTimeReleaseAdvancesByOne) {
    constexpr std::uint64_t period_ns = 1'000'000;
    const auto release =
        producer::release_update(10, 10 * period_ns, 10'500'000, period_ns);

    EXPECT_EQ(release.missed, 0u);
    EXPECT_EQ(release.message_seq, 10u);
    EXPECT_EQ(release.message_sched_ns, 10'000'000u);
    EXPECT_EQ(release.next_seq, 11u);
    EXPECT_EQ(release.next_sched_ns, 11'000'000u);
}
