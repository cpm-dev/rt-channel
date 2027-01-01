#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rtchan {

// Fixed-size histogram of nanosecond values: constant memory however long the
// monitor runs. Values below 256 have a bucket each. Above that, every power of
// two is split into 128 buckets, so a percentile reads at most 1/128 (0.8 %)
// high. The maximum is exact.
class Histogram {
   public:
    void record(std::uint64_t value) noexcept {
        ++buckets_[index(value)];
        ++count_;
        max_ = std::max(max_, value);
    }

    [[nodiscard]] std::uint64_t count() const noexcept { return count_; }
    [[nodiscard]] std::uint64_t max() const noexcept { return max_; }

    // Nearest rank: the smallest recorded value (to bucket precision) that at
    // least `percent` % of the values don't exceed. 0 if nothing was recorded.
    [[nodiscard]] std::uint64_t percentile(double percent) const noexcept {
        const auto wanted =
            static_cast<std::uint64_t>(std::ceil(percent / 100.0 * static_cast<double>(count_)));
        const std::uint64_t rank = std::clamp<std::uint64_t>(wanted, 1, std::max(count_, wanted));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < buckets_.size(); ++i) {
            seen += buckets_[i];
            if (seen >= rank) {
                return std::min(upper_bound(i), max_);
            }
        }
        return max_;
    }

   private:
    static constexpr unsigned kSubBits = 7;  // 2^7 = 128 buckets per power of two
    static constexpr std::size_t kSub = std::size_t{1} << kSubBits;

    // Keep the top 8 bits of the value; `shift` is how many low bits that drops.
    static constexpr std::size_t index(std::uint64_t value) noexcept {
        if (value < 2 * kSub) {
            return static_cast<std::size_t>(value);
        }
        const auto shift = static_cast<unsigned>(std::bit_width(value)) - (kSubBits + 1);
        return shift * kSub + static_cast<std::size_t>(value >> shift);
    }

    // Largest value that lands in bucket i.
    static constexpr std::uint64_t upper_bound(std::size_t i) noexcept {
        if (i < 2 * kSub) {
            return i;
        }
        const std::size_t shift = i / kSub - 1;
        const std::uint64_t top = i - shift * kSub;
        return (top << shift) + ((std::uint64_t{1} << shift) - 1);
    }

    std::array<std::uint64_t, (64 - kSubBits + 1) * kSub> buckets_{};
    std::uint64_t count_ = 0;
    std::uint64_t max_ = 0;
};

}  // namespace rtchan
