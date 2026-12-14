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
// Limited-range YCbCr to 8-bit R|G<<8|B<<16: the BT.601 integer matrix of the avcodec CSC
// (avcodec+0x4a40) or, for BT.709 streams decoded by the sceMpeg service, the BT.709 one.
PSP_NATIVE_FORCEINLINE std::uint32_t rgb_from_ycbcr(int y,int cb,int cr,bool bt709=false) {
    const int c=298*(y-16),d=cb-128,e=cr-128;
    auto clip=[](int value){return static_cast<std::uint32_t>(value<0?0:value>255?255:value);};
    const auto r=clip((c+(bt709?459:409)*e+128)>>8),g=clip((c-(bt709?55:100)*d-(bt709?136:208)*e+128)>>8),b=clip((c+(bt709?541:516)*d+128)>>8);
    return r|(g<<8)|(b<<16);
}
// R|G<<8|B<<16 in a GE pixel format (0 5650, 1 5551, 2 4444, 3 8888) with the given alpha bits.
PSP_NATIVE_FORCEINLINE std::uint32_t pixel_from_rgb(std::uint32_t rgb,unsigned format,bool opaque) {
    const unsigned r=rgb&255,g=(rgb>>8)&255,b=(rgb>>16)&255;
    if(format==3)return rgb|(opaque?0xff000000u:0);
    if(format==0)return (r>>3)|((g>>2)<<5)|((b>>3)<<11);
    if(format==1)return (r>>3)|((g>>3)<<5)|((b>>3)<<10)|(opaque?0x8000u:0);
    return (r>>4)|((g>>4)<<4)|((b>>4)<<8)|(opaque?0xf000u:0);
}
}
