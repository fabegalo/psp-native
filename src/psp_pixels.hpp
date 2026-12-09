#pragma once
#include <cstdint>

#if defined(_MSC_VER)
#define PSP_NATIVE_FORCEINLINE __forceinline
#else
#define PSP_NATIVE_FORCEINLINE inline __attribute__((always_inline))
#endif

namespace pspnative {
PSP_NATIVE_FORCEINLINE std::uint32_t rgba_from_pixel(std::uint32_t pixel,unsigned format) {
    auto five=[](unsigned n){return (n<<3)|(n>>2);};
    if(format==0)return five(pixel&31)|((((pixel>>5)&63)*4+((pixel>>9)&3))<<8)|(five((pixel>>11)&31)<<16)|0xff000000;
    if(format==1)return five(pixel&31)|(five((pixel>>5)&31)<<8)|(five((pixel>>10)&31)<<16)|((pixel&0x8000)?0xff000000:0);
    if(format==2)return (pixel&15)*17|(((pixel>>4)&15)*17<<8)|(((pixel>>8)&15)*17<<16)|(((pixel>>12)&15)*17<<24);
    return pixel;
}
}
