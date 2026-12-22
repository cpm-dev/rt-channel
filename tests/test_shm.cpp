#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <limits>
#include <string>
#include <system_error>
#include <thread>

#include "rtchan/channel.hpp"
#include "rtchan/shm.hpp"

using rtchan::Role;
using Segment = rtchan::ShmSegment<std::uint64_t, 16>;

class ShmFixture : public ::testing::Test {
   protected:
    // ctest runs each discovered test in its own process, so the pid is unique.
    const std::string name_ = "/rtchan_test_" + std::to_string(::getpid());

    void SetUp() override { ::shm_unlink(name_.c_str()); }
    void TearDown() override { ::shm_unlink(name_.c_str()); }
};

TEST_F(ShmFixture, ProducerInitializesHeaderAndRing) {
    Segment shm(name_, Role::Producer);

    EXPECT_EQ(shm.header().magic, rtchan::kShmMagic);
    EXPECT_EQ(shm.header().version, rtchan::kShmVersion);
    EXPECT_EQ(shm.header().producer_pid, ::getpid());
    EXPECT_EQ(shm.heartbeat().load(), 0u);

    EXPECT_TRUE(shm.ring().try_push(123));
    std::uint64_t value = 0;
    EXPECT_TRUE(shm.ring().try_pop(value));
    EXPECT_EQ(value, 123u);
}

TEST_F(ShmFixture, ChannelCarriesMessagesWithSpecCapacity) {
    static_assert(rtchan::Channel::layout_size() > rtchan::kRingCapacity * sizeof(rtchan::Message));
    rtchan::Channel producer(name_, Role::Producer);
    rtchan::Channel consumer(name_, Role::Consumer);

    rtchan::Message message{};
    for (std::uint64_t seq = 0; seq < rtchan::kRingCapacity; ++seq) {
        message.seq = seq;
        ASSERT_TRUE(producer.ring().try_push(message));
    }
    EXPECT_FALSE(producer.ring().try_push(message)) << "ring must hold exactly 1024";

    ASSERT_TRUE(consumer.ring().try_pop(message));
    EXPECT_EQ(message.seq, 0u);
}

TEST_F(ShmFixture, ProducerReplacesExistingSegment) {
    std::uint64_t old_id = 0;
    {
        Segment first(name_, Role::Producer);
        ASSERT_TRUE(first.ring().try_push(1));
        old_id = first.header().instance_id;
    }

    Segment second(name_, Role::Producer);
    std::uint64_t value = 0;
    EXPECT_NE(second.header().instance_id, old_id);
    EXPECT_FALSE(second.ring().try_pop(value)) << "a new producer must start with an empty ring";
}

TEST_F(ShmFixture, ProducerReplacesSegmentOfDeadProducer) {
    {
        Segment first(name_, Role::Producer);
        first.header().producer_pid = std::numeric_limits<std::int32_t>::max();
    }

    Segment second(name_, Role::Producer);
    EXPECT_EQ(second.header().producer_pid, ::getpid());
}

TEST_F(ShmFixture, ProducerRefusesSegmentOfAnotherLiveProducer) {
    Segment first(name_, Role::Producer);
    first.header().producer_pid = 1;  // init: always alive

    EXPECT_THROW(Segment(name_, Role::Producer), rtchan::ProducerConflict);
}

TEST_F(ShmFixture, ConsumerRejectsMissingSegment) {
    EXPECT_THROW(Segment(name_, Role::Consumer), std::system_error);
}

TEST_F(ShmFixture, ConsumerRejectsInvalidHeader) {
    {
        Segment producer(name_, Role::Producer);
        producer.header().magic = 0;
    }

    EXPECT_THROW(Segment(name_, Role::Consumer), std::runtime_error);
}

// macOS reports a shm object's size rounded up to a whole page. Reproduce
// that on Linux by growing the segment to a page before a consumer attaches.
TEST_F(ShmFixture, ConsumerAcceptsPageRoundedSize) {
    Segment producer(name_, Role::Producer);
    ASSERT_TRUE(producer.ring().try_push(77));

    const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    const auto rounded = (Segment::layout_size() + page - 1) / page * page;
    const int fd = ::shm_open(name_.c_str(), O_RDWR, 0);
    ASSERT_GE(fd, 0);
    const int resized = ::ftruncate(fd, static_cast<off_t>(rounded));
    ::close(fd);
    if (resized != 0) {
        GTEST_SKIP() << "platform does not allow resizing a shm object";
    }

    Segment consumer(name_, Role::Consumer);
    std::uint64_t value = 0;
    EXPECT_TRUE(consumer.ring().try_pop(value));
    EXPECT_EQ(value, 77u);
}

TEST_F(ShmFixture, ConsumerFollowsRestartedProducer) {
    Segment producer(name_, Role::Producer);
    Segment consumer(name_, Role::Consumer);
    EXPECT_FALSE(consumer.refresh_if_replaced());

    Segment restarted(name_, Role::Producer);
    ASSERT_TRUE(restarted.ring().try_push(9));

    EXPECT_TRUE(consumer.refresh_if_replaced());
    EXPECT_EQ(consumer.header().instance_id, restarted.header().instance_id);
    std::uint64_t value = 0;
    EXPECT_TRUE(consumer.ring().try_pop(value));
    EXPECT_EQ(value, 9u);
}

TEST_F(ShmFixture, ForkSharesRingBetweenProcesses) {
    constexpr std::uint64_t kCount = 64;  // four times the ring capacity
    constexpr auto kTimeout = std::chrono::seconds(5);
    Segment producer(name_, Role::Producer);

    const pid_t child = ::fork();
    ASSERT_NE(child, -1);
    if (child == 0) {
        // Consumer: exit 0 only if every value arrives, in order, in time.
        try {
            Segment consumer(name_, Role::Consumer);
            const auto deadline = std::chrono::steady_clock::now() + kTimeout;
            for (std::uint64_t expected = 0; expected < kCount; ++expected) {
                std::uint64_t value = 0;
                while (!consumer.ring().try_pop(value)) {
                    if (std::chrono::steady_clock::now() > deadline) {
                        ::_exit(2);
                    }
                    std::this_thread::yield();
                }
                if (value != expected) {
                    ::_exit(3);
                }
            }
        } catch (...) {
            ::_exit(4);
        }
        ::_exit(0);
    }

    // Bounded by time, not spin count: if the child dies, the ring stays
    // full and an unbounded push loop would hang the test run.
    const auto deadline = std::chrono::steady_clock::now() + kTimeout;
    for (std::uint64_t i = 0; i < kCount; ++i) {
        while (!producer.ring().try_push(i)) {
            if (std::chrono::steady_clock::now() > deadline) {
                ::kill(child, SIGKILL);
                ::waitpid(child, nullptr, 0);
                FAIL() << "consumer stopped popping at value " << i;
            }
            std::this_thread::yield();
        }
    }

    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0) << "2: timeout, 3: out of order, 4: attach failed";
}
