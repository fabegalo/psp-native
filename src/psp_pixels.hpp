#pragma once
#include <array>
#include <cstdint>

#if defined(_MSC_VER)
#define PSP_NATIVE_FORCEINLINE __forceinline
#else
#define PSP_NATIVE_FORCEINLINE inline __attribute__((always_inline))
#endif

namespace pspnative {
PSP_NATIVE_FORCEINLINE constexpr std::uint32_t rgba_from_pixel(std::uint32_t pixel,unsigned format) {
    auto five=[](unsigned n){return (n<<3)|(n>>2);};
    if(format==0)return five(pixel&31)|((((pixel>>5)&63)*4+((pixel>>9)&3))<<8)|(five((pixel>>11)&31)<<16)|0xff000000;
    if(format==1)return five(pixel&31)|(five((pixel>>5)&31)<<8)|(five((pixel>>10)&31)<<16)|((pixel&0x8000)?0xff000000:0);
    if(format==2)return (pixel&15)*17|(((pixel>>4)&15)*17<<8)|(((pixel>>8)&15)*17<<16)|(((pixel>>12)&15)*17<<24);
    return pixel;
}
// Each bit of a decoded 565 pixel comes from one byte, even where green spans both.
// Split the lookup so all 65,536 inputs fit in two 256-entry tables (2 KiB).
inline constexpr auto rgb565_parts=[]{
    std::array<std::uint32_t,512> parts{};
    for(unsigned i=0;i<256;++i){
        parts[i]=rgba_from_pixel(i,0);
        parts[256+i]=rgba_from_pixel(i<<8,0);
    }
    return parts;
}();
PSP_NATIVE_FORCEINLINE std::uint32_t rgba_from_565_bytes(std::uint8_t lo,std::uint8_t hi){
    return rgb565_parts[lo]|rgb565_parts[256+hi];
}
// Four channels in separate 16-bit lanes. The numerator is a*(16-f)+b*f,
// at most 4080 per channel. Unsigned modular arithmetic keeps that exact
// result even when b-a wraps. Truncate after each axis, including the first.
PSP_NATIVE_FORCEINLINE unsigned bilinear_rgba(unsigned t0,unsigned t1,unsigned t2,unsigned t3,unsigned fx,unsigned fy){
    constexpr std::uint64_t lanes=0x00ff00ff00ff00ffull;
    auto expand=[](std::uint64_t v){return (v|(v<<24))&lanes;};
    auto lerp=[](std::uint64_t a,std::uint64_t b,unsigned f){return (((a<<4)+(b-a)*f)>>4)&lanes;};
    const auto result=lerp(lerp(expand(t0),expand(t1),fx),lerp(expand(t2),expand(t3),fx),fy);
    return unsigned(result|(result>>24));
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
