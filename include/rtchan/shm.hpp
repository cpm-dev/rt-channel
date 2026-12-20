#pragma once

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "spsc_ring.hpp"

namespace rtchan {

inline constexpr std::uint32_t kShmMagic = 0x52544348u;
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

inline std::uint32_t magic_load(const ShmHeader& header) noexcept {
    return std::atomic_ref<std::uint32_t>(const_cast<std::uint32_t&>(header.magic))
        .load(std::memory_order_acquire);
}

inline void magic_store(ShmHeader& header, std::uint32_t value) noexcept {
    std::atomic_ref<std::uint32_t>(header.magic).store(value, std::memory_order_release);
}

inline bool producer_is_alive(std::int32_t pid) noexcept {
    if (pid <= 0) {
        return false;
    }
    if (::kill(static_cast<pid_t>(pid), 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

class ShmSegmentBase {
   protected:
    std::string name_;
    void* mapping_ = MAP_FAILED;
    std::size_t size_ = 0;
    int fd_ = -1;

   public:
    ShmSegmentBase() noexcept = default;
    ShmSegmentBase(const ShmSegmentBase&) = delete;
    ShmSegmentBase& operator=(const ShmSegmentBase&) = delete;

    ShmSegmentBase(ShmSegmentBase&& other) noexcept
        : name_(std::move(other.name_)),
          mapping_(other.mapping_),
          size_(other.size_),
          fd_(other.fd_) {
        other.mapping_ = MAP_FAILED;
        other.size_ = 0;
        other.fd_ = -1;
    }

    ShmSegmentBase& operator=(ShmSegmentBase&& other) noexcept {
        if (this != &other) {
            close();
            name_ = std::move(other.name_);
            mapping_ = other.mapping_;
            size_ = other.size_;
            fd_ = other.fd_;
            other.mapping_ = MAP_FAILED;
            other.size_ = 0;
            other.fd_ = -1;
        }
        return *this;
    }

    ~ShmSegmentBase() { close(); }

    void close() noexcept {
        if (mapping_ != MAP_FAILED && mapping_ != nullptr) {
            ::munmap(mapping_, size_);
        }
        if (fd_ >= 0) {
            ::close(fd_);
        }
        mapping_ = MAP_FAILED;
        size_ = 0;
        fd_ = -1;
    }

    void unlink() noexcept {
        if (!name_.empty()) {
            ::shm_unlink(name_.c_str());
        }
    }

   protected:
    // Linux reports a shm object's exact ftruncate() size; macOS rounds it
    // up to a whole page (16 KiB on Apple Silicon). Accept either.
    static bool size_matches(off_t actual, std::size_t expected) noexcept {
        if (actual < 0) {
            return false;
        }
        const auto got = static_cast<std::size_t>(actual);
        const long page_raw = ::sysconf(_SC_PAGESIZE);
        const std::size_t page = page_raw > 0 ? static_cast<std::size_t>(page_raw) : 4096;
        const std::size_t rounded = (expected + page - 1) / page * page;
        return got == expected || got == rounded;
    }

    static std::string normalize_name(const std::string& name) {
        if (name.empty()) {
            throw std::invalid_argument("shared-memory name must not be empty");
        }
        return name.front() == '/' ? name : '/' + name;
    }

    void open_mapping(const std::string& name, std::size_t size, bool producer) {
        close();
        name_ = normalize_name(name);

        const int flags = producer ? (O_RDWR | O_CREAT) : O_RDWR;
        fd_ = ::shm_open(name_.c_str(), flags, 0660);
        if (fd_ < 0) {
            if (!producer && errno == ENOENT) {
                throw std::runtime_error("shared-memory segment does not exist");
            }
            throw std::runtime_error(std::string("shm_open failed: ") + std::strerror(errno));
        }

        struct stat status {};
        if (::fstat(fd_, &status) != 0) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("fstat failed: ") + std::strerror(saved));
        }

        if (!size_matches(status.st_size, size)) {
            if (!producer) {
                close();
                throw std::runtime_error("shared-memory segment has wrong size");
            }
            recreate_mapping(size);
            return;
        }

        void* mapped = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (mapped == MAP_FAILED) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("mmap failed: ") + std::strerror(saved));
        }

        const auto* header = static_cast<const ShmHeader*>(mapped);
        const std::uint32_t magic = magic_load(*header);
        const bool valid = magic == kShmMagic && header->version == kShmVersion;

        if (producer) {
            if (valid) {
                const std::int32_t pid = header->producer_pid;
                if (producer_is_alive(pid) && pid != static_cast<std::int32_t>(::getpid())) {
                    ::munmap(mapped, size);
                    ::close(fd_);
                    fd_ = -1;
                    mapping_ = MAP_FAILED;
                    throw std::runtime_error("another producer owns the shared-memory segment");
                }
                if (!producer_is_alive(pid)) {
                    ::munmap(mapped, size);
                    recreate_mapping(size);
                    return;
                }
            } else {
                ::munmap(mapped, size);
                recreate_mapping(size);
                return;
            }

            mapping_ = mapped;
            size_ = size;
            return;
        }

        if (!valid) {
            ::munmap(mapped, size);
            close();
            throw std::runtime_error("shared-memory segment has invalid header");
        }

        mapping_ = mapped;
        size_ = size;
    }

    void recreate_mapping(std::size_t size) {
        const std::string segment_name = name_;
        if (mapping_ != MAP_FAILED && mapping_ != nullptr) {
            ::munmap(mapping_, size_);
            mapping_ = MAP_FAILED;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }

        ::shm_unlink(segment_name.c_str());
        fd_ = ::shm_open(segment_name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0660);
        if (fd_ < 0) {
            throw std::runtime_error(std::string("cannot recreate shared-memory segment: ") +
                                     std::strerror(errno));
        }
        if (::ftruncate(fd_, static_cast<off_t>(size)) != 0) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("ftruncate failed: ") + std::strerror(saved));
        }

        mapping_ = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (mapping_ == MAP_FAILED) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("mmap failed: ") + std::strerror(saved));
        }

        struct stat status {};
        if (::fstat(fd_, &status) != 0) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("fstat failed: ") + std::strerror(saved));
        }
        size_ = size;
    }

    bool refresh_if_replaced(std::size_t size) {
        if (name_.empty()) {
            return false;
        }

        const int new_fd = ::shm_open(name_.c_str(), O_RDWR, 0660);
        if (new_fd < 0) {
            return false;
        }

        struct stat status {};
        if (::fstat(new_fd, &status) != 0 || !size_matches(status.st_size, size)) {
            ::close(new_fd);
            return false;
        }

        void* new_mapping = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, new_fd, 0);
        if (new_mapping == MAP_FAILED) {
            ::close(new_fd);
            return false;
        }

        const auto* header = static_cast<const ShmHeader*>(new_mapping);
        const auto* current = static_cast<const ShmHeader*>(mapping_);
        if (magic_load(*header) != kShmMagic || header->version != kShmVersion ||
            (mapping_ != MAP_FAILED && mapping_ != nullptr &&
             header->instance_id == current->instance_id)) {
            ::munmap(new_mapping, size);
            ::close(new_fd);
            return false;
        }

        if (mapping_ != MAP_FAILED && mapping_ != nullptr) {
            ::munmap(mapping_, size_);
        }
        if (fd_ >= 0) {
            ::close(fd_);
        }

        mapping_ = new_mapping;
        fd_ = new_fd;
        size_ = size;
        return true;
    }
};

template <typename T, std::size_t Capacity>
class ShmSegment : public ShmSegmentBase {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");

   public:
    ShmSegment(const std::string& name, bool producer = true) {
        open_mapping(name, sizeof(ShmLayout<T, Capacity>), producer);
        initialize_layout(producer);
    }

    static std::size_t layout_size() noexcept { return sizeof(ShmLayout<T, Capacity>); }

    ShmLayout<T, Capacity>* layout() noexcept {
        return std::launder(static_cast<ShmLayout<T, Capacity>*>(mapping_));
    }

    const ShmLayout<T, Capacity>* layout() const noexcept {
        return std::launder(static_cast<ShmLayout<T, Capacity>*>(mapping_));
    }

    ShmHeader& header() noexcept { return layout()->header; }
    const ShmHeader& header() const noexcept { return layout()->header; }

    std::atomic<std::uint64_t>& heartbeat() noexcept { return layout()->heartbeat; }
    const std::atomic<std::uint64_t>& heartbeat() const noexcept { return layout()->heartbeat; }

    SpscRing<T, Capacity>& ring() noexcept { return layout()->ring; }
    const SpscRing<T, Capacity>& ring() const noexcept { return layout()->ring; }

    bool refresh_if_replaced() { return ShmSegmentBase::refresh_if_replaced(layout_size()); }

   private:
    static std::uint64_t new_instance_id() noexcept {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const auto ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
        return ns ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(::getpid())) << 40);
    }

    void initialize_layout(bool producer) {
        auto* current = layout();
        const std::uint32_t magic = magic_load(current->header);
        if (producer && (magic != kShmMagic || current->header.version != kShmVersion)) {
            ::new (static_cast<void*>(current)) ShmLayout<T, Capacity>{};
            current = layout();
            current->header.version = kShmVersion;
            current->header.producer_pid = static_cast<std::int32_t>(::getpid());
            current->header.instance_id = new_instance_id();
            current->heartbeat.store(0, std::memory_order_relaxed);
            magic_store(current->header, kShmMagic);
        } else if (!producer && (magic != kShmMagic || current->header.version != kShmVersion)) {
            throw std::runtime_error("shared-memory segment has invalid header");
        }
    }
};

}  // namespace rtchan
