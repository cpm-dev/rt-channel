#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "rtchan/producer.hpp"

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
