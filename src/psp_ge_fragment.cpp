#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <cmath>

namespace pspnative {
namespace {
bool compare(unsigned function,unsigned a,unsigned b) {
    switch(function&7){case 0:return false;case 1:return true;case 2:return a==b;case 3:return a!=b;case 4:return a<b;case 5:return a<=b;case 6:return a>b;default:return a>=b;}
}
unsigned pack(unsigned color,unsigned format) {
    if(format==3)return color;
    const auto r=color&255,g=(color>>8)&255,b=(color>>16)&255,a=color>>24;
    if(format==0)return (r>>3)|((g>>2)<<5)|((b>>3)<<11);
    if(format==1)return (r>>3)|((g>>3)<<5)|((b>>3)<<10)|((a>>7)<<15);
    return (r>>4)|((g>>4)<<4)|((b>>4)<<8)|((a>>4)<<12);
}
}
void GeServices::fragment(int x,int y,float z,unsigned color,unsigned fog) {
    ++fragment_inputs;if(color&0xffffff)++colored_inputs;
    if(registers_[0x27]&1) {
        const auto mask=registers_[0xda]&0xffffff,a=color&mask,b=registers_[0xd9]&mask,fn=registers_[0xd8]&3;
        if(fn==0||(fn==2&&a!=b)||(fn==3&&a==b))return;
    }
    const auto alpha=color>>24,alpha_test=registers_[0xdb];
    if((registers_[0x22]&1)&&!compare(alpha_test,alpha&((alpha_test>>16)&255),(alpha_test>>8)&((alpha_test>>16)&255)))return;
    const unsigned format=registers_[0xd2]&3,width=registers_[0x9d]&0x7ff;
    if(!width||!std::isfinite(z))throw psprecomp::Error("Invalid GE fragment framebuffer/depth");
    const auto address=framebuffer(registers_[0x9c],registers_[0x9d])+(y*width+x)*(format==3?4:2);
    const auto old=format==3?kernel_.memory.device_load32(address):kernel_.memory.device_load16(address);
    const unsigned stencil_bits=format==3?8:format==2?4:format==1?1:0;
    const unsigned stencil_shift=format==3?24:format==2?12:format==1?15:16;
    const unsigned stencil_max=(1u<<stencil_bits)-1,stencil=(old>>stencil_shift)&stencil_max;
    const auto stencil_test=registers_[0xdc];
    const auto stencil_ref=((stencil_test>>8)&255)>>(8-stencil_bits),stencil_mask=((stencil_test>>16)&255)>>(8-stencil_bits);
    auto write=[&](unsigned value){if(format==3)kernel_.memory.device_store32(address,value);else kernel_.memory.device_store16(address,value);};
    auto updated_stencil=[&](unsigned operation){
        unsigned next=stencil;
        switch(operation&7){case 0:break;case 1:next=0;break;case 2:next=stencil_ref;break;case 3:next=stencil^stencil_max;break;case 4:next=std::min(stencil+1,stencil_max);break;case 5:next=stencil?stencil-1:0;break;default:unsupported("Unsupported GE stencil operation");}
        const auto protected_bits=(registers_[0xe9]&255)>>(8-stencil_bits);
        return ((next&~protected_bits)|(stencil&protected_bits))&stencil_max;
    };
    const bool stencil_enabled=registers_[0x24]&1;
    if(stencil_enabled&&!compare(stencil_test,stencil&stencil_mask,stencil_ref&stencil_mask)) {
        const auto next=updated_stencil(registers_[0xdd]&7);write((old&~(stencil_max<<stencil_shift))|(next<<stencil_shift));return;
    }
    unsigned depth_address=0,depth=static_cast<unsigned>(std::clamp(z,0.0f,65535.0f));
    const bool depth_enabled=registers_[0x23]&1;
    if(depth_enabled) {
        const auto depth_width=registers_[0x9f]&0x7ff;if(!depth_width)throw psprecomp::Error("GE depth test has no depth stride");
        depth_address=framebuffer(registers_[0x9e],registers_[0x9f])+(y*depth_width+x)*2;
        if(!compare(registers_[0xde],depth,kernel_.memory.device_load16(depth_address))) {
            if(stencil_enabled){const auto next=updated_stencil((registers_[0xdd]>>8)&7);write((old&~(stencil_max<<stencil_shift))|(next<<stencil_shift));}return;
        }
    }
    if(fog<255){
        unsigned mixed=color&0xff000000;
        for(unsigned shift=0;shift<24;shift+=8)mixed|=((((color>>shift)&255)*fog+((registers_[0xcf]>>shift)&255)*(255-fog))/255)<<shift;
        color=mixed;
    }
    unsigned output=color;
    if(registers_[0x21]&1) {
        const auto destination=rgba_from_pixel(old,format),blend=registers_[0xdf],operation=(blend>>8)&7;
        if(operation>5)unsupported("Unsupported GE blend equation");
        auto factor=[&](unsigned kind,unsigned channel,bool source){
            const unsigned source_alpha=alpha,destination_alpha=destination>>24;
            switch(kind){case 0:return int(((source?destination:color)>>channel)&255);case 1:return 255-int(((source?destination:color)>>channel)&255);
            case 2:return int(source_alpha);case 3:return 255-int(source_alpha);case 4:return int(destination_alpha);case 5:return 255-int(destination_alpha);
            case 6:return int(2*source_alpha);case 7:return std::max(0,255-int(2*source_alpha));case 8:return int(2*destination_alpha);case 9:return std::max(0,255-int(2*destination_alpha));
            default:return int((registers_[source?0xe0:0xe1]>>channel)&255);}
        };
        output=alpha<<24;
        for(unsigned shift=0;shift<24;shift+=8) {
            const int s=(color>>shift)&255,d=(destination>>shift)&255;
            const auto sf=factor(blend&15,shift,true),df=factor((blend>>4)&15,shift,false);
            const int weighted_s=s*sf,weighted_d=d*df;
            int value=operation==0?(weighted_s+weighted_d)/255:operation==1?(weighted_s-weighted_d)/255:operation==2?(weighted_d-weighted_s)/255:operation==3?std::min(s,d):operation==4?std::max(s,d):std::abs(s-d);
            output|=static_cast<unsigned>(std::clamp(value,0,255))<<shift;
        }
    }
    if((registers_[0x20]&1)&&format!=3) {
        int dither=(registers_[0xe2+(y&3)]>>((x&3)*4))&15;if(dither&8)dither-=16;
        unsigned adjusted=output&0xff000000;for(unsigned shift=0;shift<24;shift+=8)adjusted|=unsigned(std::clamp(int((output>>shift)&255)+dither,0,255))<<shift;output=adjusted;
    }
    unsigned packed=pack(output,format);
    if(registers_[0x28]&1) {
        switch(registers_[0xe6]&15){case 0:packed=0;break;case 1:packed&=old;break;case 2:packed&=~old;break;case 3:break;case 4:packed=~packed&old;break;case 5:packed=old;break;case 6:packed^=old;break;case 7:packed|=old;break;case 8:packed=~(packed|old);break;case 9:packed=~(packed^old);break;case 10:packed=~old;break;case 11:packed|=~old;break;case 12:packed=~packed;break;case 13:packed=~packed|old;break;case 14:packed=~(packed&old);break;case 15:packed=UINT32_MAX;break;}
    }
    const auto stencil_field=stencil_max<<stencil_shift;
    const auto mask=pack(registers_[0xe8]&0xffffff,format)|stencil_field;
    packed=(packed&~mask)|(old&mask);
    if(stencil_enabled)packed=(packed&~stencil_field)|(updated_stencil((registers_[0xdd]>>16)&7)<<stencil_shift);
    write(packed);
    if(depth_enabled&&!(registers_[0xe7]&1))kernel_.memory.device_store16(depth_address,depth);
    ++pixels;if(rgba_from_pixel(packed,format)&0xffffff)++colored_pixels;
}
}
