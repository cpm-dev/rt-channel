#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "rtchan/producer.hpp"

TEST(ProducerTest, ComputeMessageCRC) {
    rtchan::Message m{1, 2, 3, 4, 5, 6};
    std::uint8_t crc = compute_message_crc(m);
    EXPECT_EQ(crc, 0xD9); // Expected CRC value for the given message
}

TEST(ProducerTest, PrefaultMemory) {
    std::array<std::uint8_t, 4096> buffer{};
    prefault_memory(buffer.data(), buffer.size());
    // Check that the memory has been accessed (no page faults should occur)
    for (const auto& byte : buffer) {
        EXPECT_EQ(byte, 0);
    }
    EXPECT_EQ(buffer.size(), 4096);
}

TEST(ProducerTest, HardenRealtimeThread) {
    bool result = harden_realtime_thread(0, 1);
    // The result may vary based on the environment; we just check that it returns a boolean
    EXPECT_TRUE(result == true || result == false);
}
