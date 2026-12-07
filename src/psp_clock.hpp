#pragma once
#include <cstdint>

namespace pspnative {
inline std::uint64_t vblank_index(std::uint64_t microseconds) {return microseconds*9/150150;}
inline std::uint64_t vblank_time(std::uint64_t index) {return (index*150150+8)/9;}
}
