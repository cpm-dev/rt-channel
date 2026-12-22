#pragma once

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>

#include "spsc_ring.hpp"

namespace rtchan {

inline constexpr std::uint32_t kShmMagic = 0x52544348u;  // "RTCH"
inline constexpr std::uint32_t kShmVersion = 2u;

struct ShmHeader {
    std::uint32_t version;
    std::int32_t producer_pid;
    // Unique per segment creation. A consumer compares it to tell a segment
    // a restarted producer recreated from the one it has mapped; inode
    // numbers can't do that portably (macOS leaves st_ino unset for shm).
    std::uint64_t instance_id;
    std::uint32_t magic;  // written last, with release: publishes the header
};

static_assert(std::is_trivially_copyable_v<ShmHeader>);

template <typename T, std::size_t Capacity>
struct ShmLayout {
    alignas(64) ShmHeader header;
    alignas(64) std::atomic<std::uint64_t> heartbeat;
    alignas(64) SpscRing<T, Capacity> ring;
};

enum class Role : std::uint8_t { Producer, Consumer };

// Thrown when a producer finds the segment owned by another live producer.
struct ProducerConflict : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// kill(pid, 0) can be fooled by PID reuse and does not see across PID
// namespaces. Good enough for two processes on one host.
inline bool producer_is_alive(std::int32_t pid) noexcept {
    return pid > 0 && (::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM);
}

// A POSIX shared-memory segment holding a header, a heartbeat and an SPSC
// ring. A producer always creates a fresh segment; a consumer only attaches
// to one a producer has published.
template <typename T, std::size_t Capacity>
class ShmSegment {
    using Layout = ShmLayout<T, Capacity>;

   public:
    ShmSegment(std::string_view name, Role role) : name_(normalize(name)) {
        if (role == Role::Producer) {
            create();
        } else {
            attach();
        }
    }

    ShmSegment(const ShmSegment&) = delete;
    ShmSegment& operator=(const ShmSegment&) = delete;

    ~ShmSegment() { release(mapping_, fd_); }

    static constexpr std::size_t layout_size() noexcept { return sizeof(Layout); }

    Layout* layout() noexcept { return std::launder(static_cast<Layout*>(mapping_)); }
    ShmHeader& header() noexcept { return layout()->header; }
    std::atomic<std::uint64_t>& heartbeat() noexcept { return layout()->heartbeat; }
    SpscRing<T, Capacity>& ring() noexcept { return layout()->ring; }

    void unlink() noexcept { ::shm_unlink(name_.c_str()); }

    // Consumer side: if a restarted producer has replaced the segment under
    // the same name, switch to the new one. Returns true if it switched.
    bool refresh_if_replaced() noexcept {
        const int fd = ::shm_open(name_.c_str(), O_RDWR, 0);
        if (fd < 0) {
            return false;
        }
        void* mapping = map_if_sized(fd);
        if (mapping == nullptr || !valid(header_of(mapping)) ||
            header_of(mapping).instance_id == header().instance_id) {
            release(mapping, fd);
            return false;
        }
        release(mapping_, fd_);
        mapping_ = mapping;
        fd_ = fd;
        return true;
    }

   private:
    static std::string normalize(std::string_view name) {
        if (name.empty()) {
            throw std::invalid_argument("shared-memory name must not be empty");
        }
        return name.front() == '/' ? std::string(name) : '/' + std::string(name);
    }

    static const ShmHeader& header_of(const void* mapping) noexcept {
        return *static_cast<const ShmHeader*>(mapping);
    }

    static std::uint32_t load_magic(const ShmHeader& header) noexcept {
        return std::atomic_ref(const_cast<std::uint32_t&>(header.magic))
            .load(std::memory_order_acquire);
    }

    static bool valid(const ShmHeader& header) noexcept {
        return load_magic(header) == kShmMagic && header.version == kShmVersion;
    }

    // Linux reports a shm object's exact ftruncate() size; macOS rounds it
    // up to a whole page (16 KiB on Apple Silicon). Accept either.
    static bool size_matches(off_t actual) noexcept {
        const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
        const auto got = static_cast<std::size_t>(actual);
        return got == layout_size() || got == (layout_size() + page - 1) / page * page;
    }

    // Maps fd if its size matches the layout; nullptr otherwise.
    static void* map_if_sized(int fd) noexcept {
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !size_matches(st.st_size)) {
            return nullptr;
        }
        void* mapping = ::mmap(nullptr, layout_size(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        return mapping == MAP_FAILED ? nullptr : mapping;
    }

    static void release(void* mapping, int fd) noexcept {
        if (mapping != nullptr) {
            ::munmap(mapping, layout_size());
        }
        if (fd >= 0) {
            ::close(fd);
        }
    }

    // The destructor does not run when the constructor throws, so every
    // failure path releases what it holds first.
    [[noreturn]] void fail_errno(const char* what) {
        const int error = errno;
        release(mapping_, fd_);
        throw std::system_error(error, std::generic_category(), what);
    }

    [[noreturn]] void fail(const char* what) {
        release(mapping_, fd_);
        throw std::runtime_error(what);
    }

    void create() {
        // Refuse a segment another live producer has published.
        if (const int fd = ::shm_open(name_.c_str(), O_RDWR, 0); fd >= 0) {
            void* mapping = map_if_sized(fd);
            const bool owned = mapping != nullptr && valid(header_of(mapping)) &&
                               header_of(mapping).producer_pid != ::getpid() &&
                               producer_is_alive(header_of(mapping).producer_pid);
            release(mapping, fd);
            if (owned) {
                throw ProducerConflict("another producer owns " + name_);
            }
        }

        // Unlink-then-exclusive-create: consumers still mapping the old
        // segment keep it alive and can move over with refresh_if_replaced().
        ::shm_unlink(name_.c_str());
        fd_ = ::shm_open(name_.c_str(), O_RDWR | O_CREAT | O_EXCL, 0660);
        if (fd_ < 0) {
            fail_errno("shm_open");
        }
        if (::ftruncate(fd_, static_cast<off_t>(layout_size())) != 0) {
            fail_errno("ftruncate");
        }
        void* mapping = ::mmap(nullptr, layout_size(), PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (mapping == MAP_FAILED) {
            fail_errno("mmap");
        }
        mapping_ = mapping;

        Layout* layout = ::new (mapping_) Layout{};
        layout->header.version = kShmVersion;
        layout->header.producer_pid = ::getpid();
        layout->header.instance_id = new_instance_id();
        std::atomic_ref(layout->header.magic).store(kShmMagic, std::memory_order_release);
    }

    void attach() {
        fd_ = ::shm_open(name_.c_str(), O_RDWR, 0);
        if (fd_ < 0) {
            fail_errno("shm_open");
        }
        mapping_ = map_if_sized(fd_);
        if (mapping_ == nullptr) {
            fail("shared-memory segment has the wrong size or cannot be mapped");
        }
        if (!valid(header())) {
            fail("shared-memory segment has an invalid header");
        }
    }

    static std::uint64_t new_instance_id() noexcept {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
        return static_cast<std::uint64_t>(ns) ^ (static_cast<std::uint64_t>(::getpid()) << 40);
    }

    std::string name_;
    void* mapping_ = nullptr;
    int fd_ = -1;
};

}  // namespace rtchan
