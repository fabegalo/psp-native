#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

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
    case 6:return int(2*source_alpha);case 7:return std::max(0,255-int(2*source_alpha));case 8:return int(2*destination_alpha);case 9:return std::max(0,255-int(2*destination_alpha));
    default:return int(fixed);}
}
PSP_NATIVE_FORCEINLINE unsigned pack(unsigned color,unsigned format) {
    if(format==3)return color;
    const auto r=color&255,g=(color>>8)&255,b=(color>>16)&255,a=color>>24;
    if(format==0)return (r>>3)|((g>>2)<<5)|((b>>3)<<11);
    if(format==1)return (r>>3)|((g>>3)<<5)|((b>>3)<<10)|((a>>7)<<15);
    return (r>>4)|((g>>4)<<4)|((b>>4)<<8)|((a>>4)<<12);
}
}
GeServices::FragmentState GeServices::fragment_state() const {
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
    for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x){int dither=(registers_[0xe2+y]>>(x*4))&15;if(dither&8)dither-=16;s.dither_offsets[y*4+x]=dither;}
    return s;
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
    if(s.stencil_test&&!compare(s.stencil_test_register,stencil&s.stencil_mask,s.stencil_ref&s.stencil_mask)) {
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
        if((blend&0x7ff)==0x32){
            // Complementary factors keep each weighted sum <= 65025.
            // Red and blue therefore fit in independent 16-bit lanes.
            constexpr unsigned rb=0xff00ff;
            const unsigned sum=(color&rb)*alpha+(destination&rb)*(255-alpha);
            const unsigned green=((color>>8)&255)*alpha+((destination>>8)&255)*(255-alpha);
            output|=((sum&0xffff)/255)|((green/255)<<8)|(((sum>>16)/255)<<16);
        }else for(unsigned shift=0;shift<24;shift+=8) {
            const int source=(color>>shift)&255,target=(destination>>shift)&255;
            const auto sf=blend_factor(blend&15,(destination>>shift)&255,alpha,destination>>24,(s.fixed_source>>shift)&255);
            const auto df=blend_factor((blend>>4)&15,(color>>shift)&255,alpha,destination>>24,(s.fixed_destination>>shift)&255);
            const int weighted_s=source*sf,weighted_d=target*df;
            int value=operation==0?(weighted_s+weighted_d)/255:operation==1?(weighted_s-weighted_d)/255:operation==2?(weighted_d-weighted_s)/255:operation==3?std::min(source,target):operation==4?std::max(source,target):std::abs(source-target);
            output|=static_cast<unsigned>(std::min(std::max(value,0),255))<<shift;
        }
    }
    if(s.dither) {
        const int dither=s.dither_offsets[(y&3)*4+(x&3)];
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
}
