#pragma once

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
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

inline constexpr std::uint32_t kShmMagic = 0x52544348u;  // "RTCH"
inline constexpr std::uint32_t kShmVersion = 1u;

struct ShmHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::int32_t producer_pid;
};

static_assert(std::is_trivially_copyable_v<ShmHeader>);

template <typename T, std::size_t Capacity>
struct ShmLayout {
    alignas(64) ShmHeader header;
    alignas(64) std::atomic<std::uint64_t> heartbeat;
    alignas(64) SpscRing<T, Capacity> ring;
};

struct ShmRole {
    bool producer;
};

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
public:
    ShmSegmentBase() noexcept = default;
    ShmSegmentBase(const ShmSegmentBase&) = delete;
    ShmSegmentBase& operator=(const ShmSegmentBase&) = delete;

    ShmSegmentBase(ShmSegmentBase&& other) noexcept
        : name_(std::move(other.name_)), mapping_(other.mapping_), size_(other.size_), fd_(other.fd_) {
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

    ~ShmSegmentBase() {
        close();
    }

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
    static std::string normalize_name(const std::string& name) {
        if (name.empty()) {
            throw std::invalid_argument("shared-memory name must not be empty");
        }
        return name.front() == '/' ? name : '/' + name;
    }

    void open_mapping(const std::string& name, std::size_t size, bool producer) {
        close();
        name_ = normalize_name(name);

        fd_ = ::shm_open(name_.c_str(), O_RDWR | O_CREAT, 0660);
        if (fd_ < 0) {
            throw std::runtime_error(std::string("shm_open failed: ") + std::strerror(errno));
        }

        struct stat status {};
        if (::fstat(fd_, &status) != 0) {
            const int saved = errno;
            close();
            throw std::runtime_error(std::string("fstat failed: ") + std::strerror(saved));
        }

        bool needs_create = status.st_size != static_cast<off_t>(size);
        if (!needs_create) {
            void* mapped = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
            if (mapped == MAP_FAILED) {
                const int saved = errno;
                close();
                throw std::runtime_error(std::string("mmap failed: ") + std::strerror(saved));
            }

            const auto* header = static_cast<const ShmHeader*>(mapped);
            needs_create = header->magic != kShmMagic ||
                           header->version != kShmVersion;

            if (!needs_create && producer) {
                needs_create = !producer_is_alive(header->producer_pid);
            }

            if (needs_create) {
                ::munmap(mapped, size);
                mapped = MAP_FAILED;
            } else {
                mapping_ = mapped;
                size_ = size;
                return;
            }
        }

        if (!producer) {
            close();
            throw std::runtime_error("shared-memory segment is stale or missing");
        }

        ::shm_unlink(name_.c_str());
        ::close(fd_);
        fd_ = ::shm_open(name_.c_str(), O_RDWR | O_CREAT | O_EXCL, 0660);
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
        size_ = size;
    }

    std::string name_;
    void* mapping_ = MAP_FAILED;
    std::size_t size_ = 0;
    int fd_ = -1;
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

    ShmSegment(const std::string& name, ShmRole role)
        : ShmSegment(name, role.producer) {}

    ShmSegment(const std::string& name, bool producer,
               std::size_t /*unused capacity*/) {
        open_mapping(name, sizeof(ShmLayout<T, Capacity>), producer);
        initialize_layout(producer);
    }

    static std::size_t layout_size() noexcept {
        return sizeof(ShmLayout<T, Capacity>);
    }

    ShmLayout<T, Capacity>* layout() noexcept {
        return std::launder(static_cast<ShmLayout<T, Capacity>*>(mapping_));
    }

    const ShmLayout<T, Capacity>* layout() const noexcept {
        return std::launder(static_cast<ShmLayout<T, Capacity>*>(mapping_));
    }

    ShmHeader& header() noexcept { return layout()->header; }
    const ShmHeader& header() const noexcept { return layout()->header; }

    std::atomic<std::uint64_t>& heartbeat() noexcept { return layout()->heartbeat; }
    const std::atomic<std::uint64_t>& heartbeat() const noexcept {
        return layout()->heartbeat;
    }

    SpscRing<T, Capacity>& ring() noexcept { return layout()->ring; }
    const SpscRing<T, Capacity>& ring() const noexcept { return layout()->ring; }

private:
    void initialize_layout(bool producer) {
        auto* current = layout();
        if (producer &&
            (current->header.magic != kShmMagic ||
             current->header.version != kShmVersion)) {
            std::memset(current, 0, sizeof(ShmLayout<T, Capacity>));
            ::new (static_cast<void*>(current)) ShmLayout<T, Capacity>{};
            current->header = ShmHeader{kShmMagic, kShmVersion,
                                        static_cast<std::int32_t>(::getpid())};
            current->heartbeat.store(0, std::memory_order_relaxed);
        } else if (!producer &&
                   (current->header.magic != kShmMagic ||
                    current->header.version != kShmVersion)) {
            throw std::runtime_error("shared-memory segment has invalid header");
        }
    }
};

template <typename T, std::size_t Capacity>
using SharedMemorySegment = ShmSegment<T, Capacity>;

using ShmHeaderLayout = ShmHeader;

}  // namespace rtchan
