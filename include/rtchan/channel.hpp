#pragma once

#include <cstddef>

#include "message.hpp"
#include "shm.hpp"

namespace rtchan {

// The one channel type both processes open (SPEC 3). The producer and the
// monitor must agree on it exactly, or the monitor's size check fails.
inline constexpr std::size_t kRingCapacity = 1024;
using Channel = ShmSegment<Message, kRingCapacity>;

}  // namespace rtchan
