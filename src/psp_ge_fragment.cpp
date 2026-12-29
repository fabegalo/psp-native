#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>
#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

namespace pspnative {
namespace {
// Bit (3*function+relation) passes for relation less/equal/greater: never, always, ==, !=, <, <=, >, >=.
PSP_NATIVE_FORCEINLINE bool compare(unsigned function,unsigned a,unsigned b) {
    constexpr unsigned passes=0u|7u<<3|2u<<6|5u<<9|1u<<12|3u<<15|4u<<18|6u<<21;
    return (passes>>(3*(function&7)+(a<b?0:a==b?1:2)))&1;
}
// Kinds 0/1 use the other operand's channel: destination for the source factor, source color for the destination factor.
PSP_NATIVE_FORCEINLINE int blend_factor(unsigned kind,unsigned other,unsigned source_alpha,unsigned destination_alpha,unsigned fixed) {
    switch(kind){case 0:return int(other);case 1:return 255-int(other);
    case 2:return int(source_alpha);case 3:return 255-int(source_alpha);case 4:return int(destination_alpha);case 5:return 255-int(destination_alpha);
    case 6:return int(2*source_alpha);case 7:return 255-int(2*source_alpha);case 8:return int(2*destination_alpha);case 9:return 255-int(2*destination_alpha);
    default:return int(fixed);}
}
// Dither matrix entries are signed four-bit values. The tables hold their positive and negative parts in each RGB byte.
PSP_NATIVE_FORCEINLINE constexpr int signed_dither(unsigned entry){return entry&8?int(entry)-16:int(entry);}
constexpr auto dither_raise=[]{std::array<unsigned,16> t{};for(unsigned i=0;i<16;++i)t[i]=signed_dither(i)>0?unsigned(signed_dither(i))*0x010101u:0;return t;}();
constexpr auto dither_lower=[]{std::array<unsigned,16> t{};for(unsigned i=0;i<16;++i)t[i]=signed_dither(i)<0?unsigned(-signed_dither(i))*0x010101u:0;return t;}();
PSP_NATIVE_FORCEINLINE unsigned pack(unsigned color,unsigned format) {
    if(format==3)return color;
    const auto r=color&255,g=(color>>8)&255,b=(color>>16)&255,a=color>>24;
    if(format==0)return (r>>3)|((g>>2)<<5)|((b>>3)<<11);
    if(format==1)return (r>>3)|((g>>3)<<5)|((b>>3)<<10)|((a>>7)<<15);
    return (r>>4)|((g>>4)<<4)|((b>>4)<<8)|((a>>4)<<12);
}
}
GeServices::FragmentState GeServices::read_fragment_state() const {
    FragmentState s;
    s.format=registers_[0xd2]&3;s.width=registers_[0x9d]&0x7ff;s.depth_width=registers_[0x9f]&0x7ff;s.bytes=s.format==3?4:2;
    s.color_base=framebuffer(registers_[0x9c],registers_[0x9d]);s.depth_base=depthbuffer(registers_[0x9e],registers_[0x9f],s.format);
    // prepare_raster_memory sizes both views from the scissor/region bounds that limit every rasterized pixel.
    s.color=color_memory_.bytes;s.depth=depth_memory_.bytes;
    s.color_test=registers_[0x27]&1;s.alpha_test=registers_[0x22]&1;s.stencil_test=registers_[0x24]&1;s.depth_test=registers_[0x23]&1;
    s.depth_write=!(registers_[0xe7]&1);s.blend=registers_[0x21]&1;s.dither=(registers_[0x20]&1)&&s.format!=3;s.logic=registers_[0x28]&1;
    s.color_mask=registers_[0xda]&0xffffff;s.color_ref=registers_[0xd9]&s.color_mask;s.color_fn=registers_[0xd8]&3;s.alpha_test_register=registers_[0xdb];
    s.stencil_bits=s.format==3?8:s.format==2?4:s.format==1?1:0;s.stencil_shift=s.format==3?24:s.format==2?12:s.format==1?15:16;
    s.stencil_max=(1u<<s.stencil_bits)-1;s.stencil_test_register=registers_[0xdc];
    s.stencil_ref=((s.stencil_test_register>>8)&255)>>(8-s.stencil_bits);s.stencil_mask=((s.stencil_test_register>>16)&255)>>(8-s.stencil_bits);
    s.stencil_protected=(registers_[0xe9]&255)>>(8-s.stencil_bits);s.stencil_ops=registers_[0xdd];
    s.depth_fn=registers_[0xde];s.fog_color=registers_[0xcf];s.blend_register=registers_[0xdf];s.fixed_source=registers_[0xe0];s.fixed_destination=registers_[0xe1];
    s.logic_op=registers_[0xe6]&15;s.write_mask=pack(registers_[0xe8]&0xffffff,s.format)|(s.stencil_max<<s.stencil_shift);
    // RGB bits are nonzero exactly when rgba_from_pixel yields a nonzero RGB value.
    s.rgb_bits=s.format==3?0xffffff:s.format==2?0x0fff:s.format==1?0x7fff:0xffff;
    if(const auto clear=registers_[0xd3];clear&1){
        s.alpha_test=s.color_test=s.stencil_test=s.blend=s.dither=s.logic=false;
        s.depth_test=s.depth_write=(clear&0x400)!=0;s.depth_fn=1;
        s.write_mask=((clear&0x100)?0:s.rgb_bits)|((clear&0x200)?0:s.stencil_max<<s.stencil_shift);
    }
    for(unsigned y=0;y<4;++y)s.dither_rows[y]=registers_[0xe2+y];
    // Depth through a translated mirror (prepare_raster_memory keeps the view inside one 2 MiB image): its translation
    // width cannot change while lists execute (translation_mutex_), so the eDRAM byte of each depth word is computed here.
    if(!s.depth&&depth_memory_.size&&direct_memory_){
        s.edram=kernel_.memory.raw_pointer(0x44000000u,0x200000u);s.translation=kernel_.memory.vram_translation_width();
    }
    // A fragment that fails the depth test leaves no trace when neither the depth nor the stencil failure changes the stencil.
    s.hides=s.depth_test&&s.depth_fn!=1&&s.width&&s.depth_width&&(!s.stencil_test||(!(s.stencil_ops&0x700)&&(!(s.stencil_ops&7)||(s.stencil_test_register&7)==1)));
#ifdef PSP_NATIVE_VULKAN
    if(compute_)s.hides=false;  // the compute shader counts every colored input
#endif
    const auto valid=[](unsigned op){return (op&7)<=5;};
    const bool stencil_ops=!s.stencil_test||(valid(s.stencil_ops)&&valid(s.stencil_ops>>8)&&valid(s.stencil_ops>>16));
    s.fast=s.color&&s.width&&!s.logic&&(!s.blend||((s.blend_register>>8)&7)<=5)&&stencil_ops
        &&(!s.depth_test||(s.depth_width&&(s.depth||s.edram)));
    return s;
}
// Whether the depth test rejects this pixel. The caller has checked `hides`; a nonfinite z is left to the fragment's own error.
bool GeServices::hidden(const FragmentState& s,int x,int y,float z)const{
    if(!finite(z))return false;
    const auto offset=(y*s.depth_width+x)*2;std::uint16_t stored;
    if(s.depth)std::memcpy(&stored,s.depth+offset,2);
    else if(s.edram)std::memcpy(&stored,s.edram+edram_offset(s.depth_base+offset,s.translation),2);
    else stored=kernel_.memory.device_load16(s.depth_base+offset);
    return !compare(s.depth_fn,static_cast<unsigned>(std::min(std::max(z,0.0f),65535.0f)),stored);
}
GeServices::Fragment GeServices::fragment_function(const FragmentState& s){
    if(!s.fast)return &GeServices::fragment;
    switch(s.format){case 0:return fragment_variant<0>(s);case 1:return fragment_variant<1>(s);case 2:return fragment_variant<2>(s);default:return fragment_variant<3>(s);}
}
template<unsigned Format>
GeServices::Fragment GeServices::fragment_variant(const FragmentState& s){
    if(s.blend)return s.depth_test?&GeServices::fragment_live<Format,true,true>:&GeServices::fragment_live<Format,true,false>;
    return s.depth_test?&GeServices::fragment_live<Format,false,true>:&GeServices::fragment_live<Format,false,false>;
}
template<unsigned Format,bool Blend,bool DepthTest>
void GeServices::fragment_live(const FragmentState& s,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog){
    ++counts.inputs;if(color&0xffffff)++counts.colored_inputs;
    if(s.color_test){
        const auto a=color&s.color_mask;
        if(s.color_fn==0||(s.color_fn==2&&a!=s.color_ref)||(s.color_fn==3&&a==s.color_ref))return;
    }
    const auto alpha=color>>24,alpha_test=s.alpha_test_register;
    if(s.alpha_test&&!compare(alpha_test,alpha&((alpha_test>>16)&255),(alpha_test>>8)&((alpha_test>>16)&255)))return;
    if(!finite(z))throw psprecomp::Error("Invalid GE fragment framebuffer/depth");
    const auto pixel=y*s.width+x;
    using Word=std::conditional_t<Format==3,std::uint32_t,std::uint16_t>;
    std::uint8_t* const live=s.color+std::size_t(pixel)*sizeof(Word);
    const auto store=[live](unsigned value){const auto word=Word(value);std::memcpy(live,&word,sizeof word);};
    Word stored_color;std::memcpy(&stored_color,live,sizeof stored_color);const unsigned old=stored_color;
    // The stencil lives in the alpha bits: 5650 has none, 5551 one, 4444 four and 8888 eight.
    constexpr unsigned stencil_bits=Format==3?8:Format==2?4:Format==1?1:0,stencil_shift=Format==3?24:Format==2?12:Format==1?15:16;
    constexpr unsigned stencil_max=(1u<<stencil_bits)-1,color_bits=~(stencil_max<<stencil_shift);
    const unsigned stencil=(old>>stencil_shift)&stencil_max,protect=s.stencil_protected;
    const auto updated=[=,&s](unsigned operation){
        unsigned next=stencil;
        switch(operation&7){case 0:break;case 1:next=0;break;case 2:next=s.stencil_ref;break;case 3:next=stencil^stencil_max;break;case 4:next=std::min(stencil+1,stencil_max);break;default:next=stencil?stencil-1:0;break;}
        return ((next&~protect)|(stencil&protect))&stencil_max;
    };
    if(s.stencil_test&&!compare(s.stencil_test_register,s.stencil_ref&s.stencil_mask,stencil&s.stencil_mask)){
        store((old&color_bits)|(updated(s.stencil_ops)<<stencil_shift));return;
    }
    const auto depth=static_cast<unsigned>(std::min(std::max(z,0.0f),65535.0f));
    std::uint8_t* depth_live=nullptr;
    if constexpr(DepthTest){
        const auto depth_pixel=y*s.depth_width+x;
        depth_live=s.depth?s.depth+std::size_t(depth_pixel)*2:s.edram+edram_offset(s.depth_base+depth_pixel*2,s.translation);
        std::uint16_t stored;std::memcpy(&stored,depth_live,2);
        if(!compare(s.depth_fn,depth,stored)){
            if(s.stencil_test)store((old&color_bits)|(updated(s.stencil_ops>>8)<<stencil_shift));
            return;
        }
    }
    if(fog<255){
        unsigned mixed=color&0xff000000;
        for(unsigned shift=0;shift<24;shift+=8)mixed|=((((color>>shift)&255)*fog+((s.fog_color>>shift)&255)*(255-fog))/255)<<shift;
        color=mixed;
    }
    unsigned output=color;
    if constexpr(Blend){
        const auto destination=rgba_from_pixel(old,Format);
        const auto blend=s.blend_register,operation=(blend>>8)&7,destination_alpha=destination>>24;
#if defined(_M_X64) || defined(__x86_64__)
        // fragment()'s per-channel terms in 32-bit lanes: (2c+1) has a zero high half, so madd multiplies the low
        // halves as signed 16-bit values ((2f+1) lies in [-1019,1021]) exactly; >>10 is the same arithmetic shift.
        const auto zero=_mm_setzero_si128();
        auto widen=[&](unsigned value){return _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(value)),zero),zero);};
        const auto source=widen(color),target=widen(destination);
        auto factor=[&](unsigned kind,__m128i other,unsigned fixed)->__m128i{
            switch(kind){case 0:return other;case 1:return _mm_sub_epi32(_mm_set1_epi32(255),other);
            case 2:return _mm_set1_epi32(int(alpha));case 3:return _mm_set1_epi32(255-int(alpha));case 4:return _mm_set1_epi32(int(destination_alpha));case 5:return _mm_set1_epi32(255-int(destination_alpha));
            case 6:return _mm_set1_epi32(int(2*alpha));case 7:return _mm_set1_epi32(255-int(2*alpha));case 8:return _mm_set1_epi32(int(2*destination_alpha));case 9:return _mm_set1_epi32(255-int(2*destination_alpha));
            default:return widen(fixed);}
        };
        const auto one=_mm_set1_epi32(1);
        auto term=[&](__m128i c,__m128i f){return _mm_srai_epi32(_mm_madd_epi16(_mm_add_epi32(_mm_add_epi32(c,c),one),_mm_add_epi32(_mm_add_epi32(f,f),one)),10);};
        const auto weighted_s=term(source,factor(blend&15,target,s.fixed_source)),weighted_d=term(target,factor((blend>>4)&15,source,s.fixed_destination));
        __m128i value;
        switch(operation){case 0:value=_mm_add_epi32(weighted_s,weighted_d);break;case 1:value=_mm_sub_epi32(weighted_s,weighted_d);break;case 2:value=_mm_sub_epi32(weighted_d,weighted_s);break;
        case 3:value=_mm_min_epi16(source,target);break;case 4:value=_mm_max_epi16(source,target);break;default:value=_mm_sub_epi16(_mm_max_epi16(source,target),_mm_min_epi16(source,target));break;}
        const auto words=_mm_packs_epi32(value,zero);
        output=(unsigned(_mm_cvtsi128_si32(_mm_packus_epi16(words,zero)))&0xffffffu)|(alpha<<24);
#else
        auto term=[](int c,int f){return ((2*c+1)*(2*f+1))>>10;};
        output=alpha<<24;
        for(unsigned shift=0;shift<24;shift+=8){
            const int source=(color>>shift)&255,target=(destination>>shift)&255;
            const auto sf=blend_factor(blend&15,target,alpha,destination_alpha,(s.fixed_source>>shift)&255);
            const auto df=blend_factor((blend>>4)&15,source,alpha,destination_alpha,(s.fixed_destination>>shift)&255);
            const int weighted_s=term(source,sf),weighted_d=term(target,df);
            const int value=operation==0?(weighted_s+weighted_d):operation==1?(weighted_s-weighted_d):operation==2?(weighted_d-weighted_s):operation==3?std::min(source,target):operation==4?std::max(source,target):std::abs(source-target);
            output|=static_cast<unsigned>(std::min(std::max(value,0),255))<<shift;
        }
#endif
    }
    if constexpr(Format!=3)if(s.dither){
        const unsigned offset=(s.dither_rows[y&3]>>((x&3)*4))&15;
#if defined(_M_X64) || defined(__x86_64__)
        // One of the two offsets is zero, so the saturating steps clamp exactly as fragment()'s signed addition.
        output=unsigned(_mm_cvtsi128_si32(_mm_subs_epu8(_mm_adds_epu8(_mm_cvtsi32_si128(int(output)),_mm_cvtsi32_si128(int(dither_raise[offset]))),_mm_cvtsi32_si128(int(dither_lower[offset])))));
#else
        unsigned adjusted=output&0xff000000;for(unsigned shift=0;shift<24;shift+=8)adjusted|=unsigned(std::min(std::max(int((output>>shift)&255)+signed_dither(offset),0),255))<<shift;output=adjusted;
#endif
    }
    unsigned packed=pack(output,Format);
    packed=(packed&~s.write_mask)|(old&s.write_mask);
    if(s.stencil_test)packed=(packed&color_bits)|(updated(s.stencil_ops>>16)<<stencil_shift);
    store(packed);
    if constexpr(DepthTest){if(s.depth_write){const auto half=std::uint16_t(depth);std::memcpy(depth_live,&half,2);}}
    ++counts.pixels;if(packed&s.rgb_bits)++counts.colored_pixels;
}
void GeServices::fragment(const FragmentState& s,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog) {
    ++counts.inputs;if(color&0xffffff)++counts.colored_inputs;
    if(s.color_test) {
        const auto a=color&s.color_mask;
        if(s.color_fn==0||(s.color_fn==2&&a!=s.color_ref)||(s.color_fn==3&&a==s.color_ref))return;
    }
    const auto alpha=color>>24,alpha_test=s.alpha_test_register;
    if(s.alpha_test&&!compare(alpha_test,alpha&((alpha_test>>16)&255),(alpha_test>>8)&((alpha_test>>16)&255)))return;
    const unsigned format=s.format,width=s.width;
    if(!width||!finite(z))throw psprecomp::Error("Invalid GE fragment framebuffer/depth");
    const auto pixel=y*width+x;
    std::uint8_t* const live=s.color?s.color+std::size_t(pixel)*s.bytes:nullptr;
    const auto address=s.color_base+pixel*s.bytes;
    // Little-endian host views (asserted with the texel loads): one load/store per pixel instead of per byte.
    auto load=[&]{if(format==3){std::uint32_t word;std::memcpy(&word,live,4);return unsigned(word);}std::uint16_t half;std::memcpy(&half,live,2);return unsigned(half);};
    const unsigned old=live?load():(format==3?read32(address):read16(address));
    const unsigned stencil_shift=s.stencil_shift,stencil_max=s.stencil_max,stencil=(old>>stencil_shift)&stencil_max;
    auto write=[&](unsigned value){
        if(live){if(format==3){const std::uint32_t word=value;std::memcpy(live,&word,4);}else{const auto half=std::uint16_t(value);std::memcpy(live,&half,2);}}
        else if(format==3)write32(address,value);else write16(address,value);
    };
    auto updated_stencil=[&](unsigned operation){
        unsigned next=stencil;
        switch(operation&7){case 0:break;case 1:next=0;break;case 2:next=s.stencil_ref;break;case 3:next=stencil^stencil_max;break;case 4:next=std::min(stencil+1,stencil_max);break;case 5:next=stencil?stencil-1:0;break;default:unsupported("Unsupported GE stencil operation");}
        return ((next&~s.stencil_protected)|(stencil&s.stencil_protected))&stencil_max;
    };
    if(s.stencil_test&&!compare(s.stencil_test_register,s.stencil_ref&s.stencil_mask,stencil&s.stencil_mask)) {
        const auto next=updated_stencil(s.stencil_ops&7);write((old&~(stencil_max<<stencil_shift))|(next<<stencil_shift));return;
    }
    unsigned depth_address=0,depth=static_cast<unsigned>(std::min(std::max(z,0.0f),65535.0f));  // z is finite here
    std::uint8_t* depth_live=nullptr;
    if(s.depth_test) {
        if(!s.depth_width)throw psprecomp::Error("GE depth test has no depth stride");
        const auto depth_pixel=y*s.depth_width+x;depth_address=s.depth_base+depth_pixel*2;
        if(s.depth)depth_live=s.depth+std::size_t(depth_pixel)*2;
        std::uint16_t stored_depth;if(depth_live)std::memcpy(&stored_depth,depth_live,2);const unsigned stored=depth_live?stored_depth:kernel_.memory.device_load16(depth_address);
        if(!compare(s.depth_fn,depth,stored)) {
            if(s.stencil_test){const auto next=updated_stencil((s.stencil_ops>>8)&7);write((old&~(stencil_max<<stencil_shift))|(next<<stencil_shift));}return;
        }
    }
    if(fog<255){
        unsigned mixed=color&0xff000000;
        for(unsigned shift=0;shift<24;shift+=8)mixed|=((((color>>shift)&255)*fog+((s.fog_color>>shift)&255)*(255-fog))/255)<<shift;
        color=mixed;
    }
    unsigned output=color;
    if(s.blend) {
        const auto destination=rgba_from_pixel(old,format),blend=s.blend_register,operation=(blend>>8)&7;
        if(operation>5)unsupported("Unsupported GE blend equation");
        output=alpha<<24;
        // PSP GE multiplies each term independently with a half-unit bias.
        auto term=[](int c,int f){return ((2*c+1)*(2*f+1))>>10;};
        for(unsigned shift=0;shift<24;shift+=8) {
            const int source=(color>>shift)&255,target=(destination>>shift)&255;
            const auto sf=blend_factor(blend&15,(destination>>shift)&255,alpha,destination>>24,(s.fixed_source>>shift)&255);
            const auto df=blend_factor((blend>>4)&15,(color>>shift)&255,alpha,destination>>24,(s.fixed_destination>>shift)&255);
            const int weighted_s=term(source,sf),weighted_d=term(target,df);
            int value=operation==0?(weighted_s+weighted_d):operation==1?(weighted_s-weighted_d):operation==2?(weighted_d-weighted_s):operation==3?std::min(source,target):operation==4?std::max(source,target):std::abs(source-target);
            output|=static_cast<unsigned>(std::min(std::max(value,0),255))<<shift;
        }
    }
    if(s.dither) {
        const int dither=signed_dither((s.dither_rows[y&3]>>((x&3)*4))&15);
        unsigned adjusted=output&0xff000000;for(unsigned shift=0;shift<24;shift+=8)adjusted|=unsigned(std::min(std::max(int((output>>shift)&255)+dither,0),255))<<shift;output=adjusted;
    }
    unsigned packed=pack(output,format);
    if(s.logic) {
        switch(s.logic_op){case 0:packed=0;break;case 1:packed&=old;break;case 2:packed&=~old;break;case 3:break;case 4:packed=~packed&old;break;case 5:packed=old;break;case 6:packed^=old;break;case 7:packed|=old;break;case 8:packed=~(packed|old);break;case 9:packed=~(packed^old);break;case 10:packed=~old;break;case 11:packed|=~old;break;case 12:packed=~packed;break;case 13:packed=~packed|old;break;case 14:packed=~(packed&old);break;case 15:packed=UINT32_MAX;break;}
    }
    const auto stencil_field=stencil_max<<stencil_shift;
    packed=(packed&~s.write_mask)|(old&s.write_mask);
    if(s.stencil_test)packed=(packed&~stencil_field)|(updated_stencil((s.stencil_ops>>16)&7)<<stencil_shift);
    write(packed);
    if(s.depth_test&&s.depth_write){if(depth_live){const auto half=std::uint16_t(depth);std::memcpy(depth_live,&half,2);}else kernel_.memory.device_store16(depth_address,std::uint16_t(depth));}
    ++counts.pixels;if(packed&s.rgb_bits)++counts.colored_pixels;
}
#if defined(_M_X64) || defined(__x86_64__)
namespace {
enum : unsigned {no_texels,index8_texels,index4_texels,rgba_texels,rgb565_texels};
// Blend registers with their own loop; other_blend reads the factors of any register triangle_spans accepts.
enum : unsigned {no_blend,alpha_blend=0x32,alpha_add=0xa2,other_blend=0x100};
}
#define PSP_NATIVE_SPANS_NAME spans
#define PSP_NATIVE_SPANS_SPACE four_pixels
#define PSP_NATIVE_SPANS_AVX2 0
#include "psp_ge_spans.hpp"
#undef PSP_NATIVE_SPANS_NAME
#undef PSP_NATIVE_SPANS_SPACE
#undef PSP_NATIVE_SPANS_AVX2
// Compilers with per-function targets also build the loop for AVX2; the processor chooses once at run time.
#if defined(__clang__) || defined(__GNUC__)
#define PSP_NATIVE_SPANS_NAME spans_avx2
#define PSP_NATIVE_SPANS_SPACE four_pixels_avx2
#define PSP_NATIVE_SPANS_AVX2 1
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,popcnt"))),apply_to=function)
#include "psp_ge_spans.hpp"
#pragma clang attribute pop
#else
#pragma GCC push_options
#pragma GCC target("avx2,popcnt")
#include "psp_ge_spans.hpp"
#pragma GCC pop_options
#endif
namespace {
// CPUID leaf 7 reports AVX2; leaf 1 and XCR0 tell whether the system keeps the 256-bit registers.
bool avx2_available(){
    static const bool available=[]{
        const auto cpuid=[](unsigned leaf){std::array<unsigned,4> r{};__asm__ volatile("cpuid":"=a"(r[0]),"=b"(r[1]),"=c"(r[2]),"=d"(r[3]):"a"(leaf),"c"(0));return r;};
        if(cpuid(0)[0]<7||(~cpuid(1)[2]&(1u<<27|1u<<28|1u<<23)))return false;
        unsigned low,high;__asm__ volatile("xgetbv":"=a"(low),"=d"(high):"c"(0));
        return (low&6)==6&&(cpuid(7)[1]&(1u<<5));
    }();
    return available;
}
}
#endif
template<unsigned Texels>GeServices::TriangleSpans GeServices::blended_spans(const FragmentState& s){
    const unsigned blend=s.blend_register&0xff;
#if defined(__clang__) || defined(__GNUC__)
    if(avx2_available())return !s.blend?&spans_avx2<Texels,no_blend>:blend==alpha_blend?&spans_avx2<Texels,alpha_blend>:blend==alpha_add?&spans_avx2<Texels,alpha_add>:&spans_avx2<Texels,other_blend>;
#endif
    return !s.blend?&spans<Texels,no_blend>:blend==alpha_blend?&spans<Texels,alpha_blend>:blend==alpha_add?&spans<Texels,alpha_add>:&spans<Texels,other_blend>;
}
GeServices::TriangleSpans GeServices::triangle_spans(const FragmentState& s,const TextureState& t,bool textured){
    // Doubled alpha factors and the other blend operations need more than the loop's unsigned 16-bit terms.
    const auto doubled=[](unsigned kind){return kind>=6&&kind<=9;};
    if(!s.fast||s.format!=3||s.color_test||s.alpha_test||(s.blend&&((s.blend_register&0x700)||doubled(s.blend_register&15)||doubled((s.blend_register>>4)&15))))return nullptr;
    if(!textured)return blended_spans<no_texels>(s);
    if(t.invalid||!t.direct||!(t.function==0||(t.function==3&&t.scale==1))||(t.swizzle&&(t.row_bytes<16||(t.row_bytes&15))))return nullptr;
    const bool whole_palette=(t.mode&0x1ffffc)==0xff00&&t.palette_size>=256;
    switch(t.format){
    case 0:return blended_spans<rgb565_texels>(s);
    case 3:return blended_spans<rgba_texels>(s);
    case 4:return whole_palette?blended_spans<index4_texels>(s):nullptr;
    case 5:return whole_palette?blended_spans<index8_texels>(s):nullptr;
    default:return nullptr;
    }
}
#endif
}
