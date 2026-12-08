#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <string>

#include <gtest/gtest.h>

#include "rtchan/shm.hpp"

class ShmFixture : public ::testing::Test {
protected:
    std::string name_;

    void SetUp() override {
        name_ = "/rtchan_test_" + std::to_string(::getpid());
        ::shm_unlink(name_.c_str());
    }

    void TearDown() override {
        ::shm_unlink(name_.c_str());
    }
};

TEST_F(ShmFixture, ProducerInitializesHeaderHeartbeatAndRing) {
    rtchan::ShmSegment<std::uint64_t, 16> shm(name_);

    EXPECT_EQ(shm.header().magic, rtchan::kShmMagic);
    EXPECT_EQ(shm.header().version, rtchan::kShmVersion);
    EXPECT_EQ(shm.header().producer_pid, static_cast<std::int32_t>(::getpid()));

    shm.heartbeat().store(42, std::memory_order_relaxed);
    EXPECT_EQ(shm.heartbeat().load(std::memory_order_relaxed), 42u);

    EXPECT_TRUE(shm.ring().try_push(123));
    std::uint64_t value = 0;
    EXPECT_TRUE(shm.ring().try_pop(value));
    EXPECT_EQ(value, 123u);
}

TEST_F(ShmFixture, ProducerRecreatesSegmentWithInvalidMagic) {
    {
        rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
        first.header().magic = 0;
    }

    rtchan::ShmSegment<std::uint64_t, 16> recreated(name_, true);

    EXPECT_EQ(recreated.header().magic, rtchan::kShmMagic);
    EXPECT_EQ(recreated.header().version, rtchan::kShmVersion);
}

TEST_F(ShmFixture, ProducerRecreatesSegmentWithInvalidVersion) {
    {
        rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
        first.header().version = rtchan::kShmVersion + 1;
    }

    rtchan::ShmSegment<std::uint64_t, 16> recreated(name_, true);

    EXPECT_EQ(recreated.header().version, rtchan::kShmVersion);
}

TEST_F(ShmFixture, ProducerRecreatesSegmentForDeadProducer) {
    {
        rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
        first.header().producer_pid =
            std::numeric_limits<std::int32_t>::max();
    }

    rtchan::ShmSegment<std::uint64_t, 16> recreated(name_, true);

    EXPECT_EQ(recreated.header().producer_pid,
              static_cast<std::int32_t>(::getpid()));
}
TEST_F(ShmFixture, ConsumerRejectsSegmentWithInvalidMagic) {
    {
        rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
        first.header().magic = 0;
    }

    EXPECT_THROW(
        (rtchan::ShmSegment<std::uint64_t, 16>(name_, false)),
        std::runtime_error);
}