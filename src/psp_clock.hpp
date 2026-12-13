#pragma once
#include <cstdint>

namespace pspnative {
inline constexpr unsigned pixel_clock_mhz=9,frame_clocks=525*286;
inline std::uint64_t vblank_index(std::uint64_t microseconds) {return microseconds*pixel_clock_mhz/frame_clocks;}
inline std::uint64_t vblank_time(std::uint64_t index) {return (index*frame_clocks+pixel_clock_mhz-1)/pixel_clock_mhz;}
}
