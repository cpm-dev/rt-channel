#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "rtchan/producer.hpp"
#include "rtchan/producer_options.hpp"

namespace producer = rtchan::producer_detail;

TEST(ProducerTest, ComputeMessageCRC) {
    rtchan::Message message{1, 2, 3, 4, 5, 6};
    EXPECT_EQ(producer::compute_message_crc(message), 0x59);
}

TEST(ProducerTest, PrefaultMemoryLeavesContentsUnchanged) {
    std::array<std::uint8_t, 4096> buffer{};
    producer::prefault_memory(buffer.data(), buffer.size());

    for (const std::uint8_t byte : buffer) {
        EXPECT_EQ(byte, 0);
    }
}

TEST(ProducerTest, TimespecConversionRoundTripsNanoseconds) {
    constexpr std::uint64_t nanoseconds = 3'456'789'012ULL;
    EXPECT_EQ(producer::to_ns(producer::to_timespec(nanoseconds)), nanoseconds);
}

TEST(ProducerTest, SleepUntilReturnsForElapsedDeadline) {
    EXPECT_TRUE(producer::sleep_until(producer::now_monotonic_ns()));
}

TEST(ProducerTest, ProducerOptionsUseDefaults) {
    char app[] = "producer";
    char* argv[] = {app};
    const auto parsed = rtchan::parse_producer_options(1, argv);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->period_ns, 1'000'000u);
    EXPECT_EQ(parsed->cpu, 2);
    EXPECT_EQ(parsed->rt_priority, 80);
    EXPECT_EQ(parsed->shm_name, "/rtchan_spsc");
}

TEST(ProducerTest, ProducerOptionsParseOverrides) {
    char app[] = "producer";
    char period_option[] = "--period-ns";
    char period_value[] = "250000";
    char cpu_option[] = "--cpu";
    char cpu_value[] = "3";
    char priority_option[] = "--rt-priority";
    char priority_value[] = "55";
    char shm_option[] = "--shm-name";
    char shm_value[] = "rtchan_test";
    char* argv[] = {app, period_option, period_value, cpu_option, cpu_value,
                    priority_option, priority_value, shm_option, shm_value};

    const auto parsed = rtchan::parse_producer_options(9, argv);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->period_ns, 250'000u);
    EXPECT_EQ(parsed->cpu, 3);
    EXPECT_EQ(parsed->rt_priority, 55);
    EXPECT_EQ(parsed->shm_name, "/rtchan_test");
}

TEST(ProducerTest, ProducerOptionsRejectInvalidCPU) {
    char app[] = "producer";
    char cpu_option[] = "--cpu";
    char cpu_value[] = "-1";
    char* argv[] = {app, cpu_option, cpu_value};
    EXPECT_FALSE(rtchan::parse_producer_options(3, argv));
}

TEST(ProducerTest, ProducerOptionsHelp) {
    char app[] = "producer";
    char help[] = "--help";
    char* argv[] = {app, help};
    const auto parsed = rtchan::parse_producer_options(2, argv);
    ASSERT_TRUE(parsed);
    EXPECT_TRUE(parsed->help);
}
