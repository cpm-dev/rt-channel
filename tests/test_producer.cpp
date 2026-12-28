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
