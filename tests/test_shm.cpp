#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>

#include "rtchan/shm.hpp"

class ShmFixture : public ::testing::Test {
   protected:
    std::string name_;

    void SetUp() override {
        name_ = "/rtchan_test_" + std::to_string(::getpid()) + "_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this));
        ::shm_unlink(name_.c_str());
    }

    void TearDown() override { ::shm_unlink(name_.c_str()); }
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
        first.header().producer_pid = std::numeric_limits<std::int32_t>::max();
    }

    rtchan::ShmSegment<std::uint64_t, 16> recreated(name_, true);

    EXPECT_EQ(recreated.header().producer_pid, static_cast<std::int32_t>(::getpid()));
}

TEST_F(ShmFixture, ConsumerRejectsSegmentWithInvalidMagic) {
    {
        rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
        first.header().magic = 0;
    }

    EXPECT_THROW((rtchan::ShmSegment<std::uint64_t, 16>(name_, false)), std::runtime_error);
}

TEST_F(ShmFixture, ConsumerDoesNotCreateMissingSegment) {
    EXPECT_THROW((rtchan::ShmSegment<std::uint64_t, 16>(name_, false)), std::runtime_error);
}

TEST_F(ShmFixture, ProducerRefusesDifferentAliveProducer) {
    rtchan::ShmSegment<std::uint64_t, 16> first(name_, true);
    first.header().producer_pid = 1;

    EXPECT_THROW((rtchan::ShmSegment<std::uint64_t, 16>(name_, true)), std::runtime_error);
}

TEST_F(ShmFixture, ConsumerRefreshesReplacedSegment) {
    rtchan::ShmSegment<std::uint64_t, 16> producer(name_, true);
    rtchan::ShmSegment<std::uint64_t, 16> consumer(name_, false);

    producer.header().magic = 0;
    rtchan::ShmSegment<std::uint64_t, 16> restarted(name_, true);

    EXPECT_TRUE(consumer.refresh_if_replaced());
    EXPECT_EQ(consumer.header().magic, rtchan::kShmMagic);
}

constexpr auto kForkTestTimeout = std::chrono::seconds(5);

TEST_F(ShmFixture, ForkSharesRingBetweenProcesses) {
    rtchan::ShmSegment<std::uint64_t, 16> producer(name_, true);

    int ready_pipe[2]{};
    int result_pipe[2]{};
    ASSERT_EQ(::pipe(ready_pipe), 0);
    ASSERT_EQ(::pipe(result_pipe), 0);

    const pid_t child = ::fork();
    ASSERT_NE(child, -1);

    if (child == 0) {
        ::close(ready_pipe[0]);
        ::close(result_pipe[0]);

        std::uint8_t result = 1;
        try {
            rtchan::ShmSegment<std::uint64_t, 16> consumer(name_, false);
            const std::uint8_t ready = 1;
            if (::write(ready_pipe[1], &ready, 1) != 1) {
                ::_exit(2);
            }

            const auto deadline = std::chrono::steady_clock::now() + kForkTestTimeout;
            for (std::uint64_t expected = 0; expected < 64 && result == 1; ++expected) {
                std::uint64_t value = 0;
                while (!consumer.ring().try_pop(value)) {
                    if (std::chrono::steady_clock::now() > deadline) {
                        result = 0;
                        break;
                    }
                    std::this_thread::yield();
                }
                if (result == 1 && value != expected) {
                    result = 0;
                }
            }
        } catch (...) {
            result = 0;
        }

        ::close(ready_pipe[1]);
        if (::write(result_pipe[1], &result, 1) != 1) {
            ::_exit(3);
        }
        ::close(result_pipe[1]);
        ::_exit(0);
    }

    ::close(ready_pipe[1]);
    ::close(result_pipe[1]);

    std::uint8_t ready = 0;
    ASSERT_EQ(::read(ready_pipe[0], &ready, 1), 1);
    ASSERT_EQ(ready, 1);

    // Bounded by time, not spin count: if the child gives up or dies, the
    // ring stays full and an unbounded push loop would hang the test run.
    const auto deadline = std::chrono::steady_clock::now() + kForkTestTimeout;
    bool pushed_all = true;
    for (std::uint64_t i = 0; i < 64 && pushed_all; ++i) {
        while (!producer.ring().try_push(i)) {
            if (std::chrono::steady_clock::now() > deadline) {
                pushed_all = false;
                break;
            }
            std::this_thread::yield();
        }
    }
    if (!pushed_all) {
        ::kill(child, SIGKILL);
        ::waitpid(child, nullptr, 0);
        FAIL() << "consumer stopped popping before all 64 values were pushed";
    }

    std::uint8_t result = 0;
    ASSERT_EQ(::read(result_pipe[0], &result, 1), 1);

    int status = 0;
    ASSERT_NE(::waitpid(child, &status, 0), -1);
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(result, 1);

    ::close(ready_pipe[0]);
    ::close(result_pipe[0]);
}
// macOS reports a shm object's size rounded up to a whole page. Reproduce
// that on Linux by growing the segment to a page and attaching a consumer.
TEST_F(ShmFixture, ConsumerAcceptsPageRoundedSegmentSize) {
    rtchan::ShmSegment<std::uint64_t, 16> producer(name_, true);
    ASSERT_TRUE(producer.ring().try_push(77));

    const long page = ::sysconf(_SC_PAGESIZE);
    ASSERT_GT(page, 0);
    const auto layout = rtchan::ShmSegment<std::uint64_t, 16>::layout_size();
    const auto rounded = (layout + static_cast<std::size_t>(page) - 1) /
                         static_cast<std::size_t>(page) * static_cast<std::size_t>(page);

    const int fd = ::shm_open(name_.c_str(), O_RDWR, 0);
    ASSERT_GE(fd, 0);
    struct stat status {};
    ASSERT_EQ(::fstat(fd, &status), 0);
    if (static_cast<std::size_t>(status.st_size) != rounded &&
        ::ftruncate(fd, static_cast<off_t>(rounded)) != 0) {
        ::close(fd);
        GTEST_SKIP() << "platform does not allow resizing a shm object";
    }
    ::close(fd);

    rtchan::ShmSegment<std::uint64_t, 16> consumer(name_, false);
    std::uint64_t value = 0;
    EXPECT_TRUE(consumer.ring().try_pop(value));
    EXPECT_EQ(value, 77u);
}

TEST_F(ShmFixture, ConsumerDoesNotRefreshUnchangedSegment) {
    rtchan::ShmSegment<std::uint64_t, 16> producer(name_, true);
    rtchan::ShmSegment<std::uint64_t, 16> consumer(name_, false);

    EXPECT_FALSE(consumer.refresh_if_replaced());
    EXPECT_TRUE(producer.ring().try_push(5));
    std::uint64_t value = 0;
    EXPECT_TRUE(consumer.ring().try_pop(value));
    EXPECT_EQ(value, 5u);
}
