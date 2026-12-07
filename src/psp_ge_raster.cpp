#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>

namespace pspnative {
unsigned GeServices::texture(float u,float v,bool linear) const {
    const auto size=registers_[0xb8];
    const unsigned width=1u<<(size&15),height=1u<<((size>>8)&15),stride=registers_[0xa8]&0x7ff;
    const auto format=registers_[0xc3]&15;
    if(width>512||height>512||!stride||format>7||(registers_[0xc2]&0xff0000))unsupported("Unsupported GE texture dimensions/format/mips");
    const auto base=(registers_[0xa0]&0xfffff0)|((registers_[0xa8]&0xff0000)<<8);
    auto texel=[&](int x,int y){
        auto wrap=[](int coordinate,unsigned extent,bool clamp){return clamp?std::clamp(coordinate,0,int(extent)-1):int(unsigned(coordinate)&(extent-1));};
        x=wrap(x,width,registers_[0xc7]&1);y=wrap(y,height,registers_[0xc7]&0x100);
        const unsigned bits=format<=2?16:format==3?32:format==4?4:format==5?8:format==6?16:32;
        const unsigned row_bytes=(stride*bits+7)/8,byte_x=x*bits/8;
        unsigned offset=y*row_bytes+byte_x;
        if(registers_[0xc2]&1) {
            if(row_bytes<16||(row_bytes&15))unsupported("Unsupported GE swizzled texture row layout");
            offset=(y/8)*(row_bytes/16)*128+(byte_x/16)*128+(y&7)*16+(byte_x&15);
        }
        const auto address=base+offset;
        auto value=bits==32?kernel_.memory.device_load32(address):bits==16?kernel_.memory.device_load16(address):kernel_.memory.device_load8(address);
        if(format<4)return rgba_from_pixel(value,format);
        if(bits==4)value=(value>>((x&1)*4))&15;
        const auto mode=registers_[0xc5];const unsigned palette_format=mode&3;
        const unsigned index=((value>>((mode>>2)&31))&((mode>>8)&255))|(((mode>>16)&31)<<4);
        const unsigned palette_offset=index*(palette_format==3?4:2),bytes=palette_format==3?4:2;
        if(palette_offset+bytes>palette_.size())unsupported("GE CLUT index exceeds loaded palette storage");
        unsigned color=0;for(unsigned i=0;i<bytes;++i)color|=unsigned(palette_[palette_offset+i])<<(8*i);
        return rgba_from_pixel(color,palette_format);
    };
    if(!std::isfinite(u)||!std::isfinite(v)||std::abs(u)>1048576||std::abs(v)>1048576)throw psprecomp::Error("GE texture coordinate exceeds supported fixed-point range");
    if(!linear)return texel(int(std::floor(u)),int(std::floor(v)));
    // GE bilinear interpolation uses four fractional bits, with texel centers at half coordinates.
    const int x=int(std::floor(u-0.5f)),y=int(std::floor(v-0.5f));
    const unsigned fx=std::clamp(int(std::floor((u-0.5f-x)*16)),0,15),fy=std::clamp(int(std::floor((v-0.5f-y)*16)),0,15);
    const unsigned taps[4]={texel(x,y),texel(x+1,y),texel(x,y+1),texel(x+1,y+1)};
    unsigned result=0;
    for(unsigned shift=0;shift<32;shift+=8) {
        const auto top=(((taps[0]>>shift)&255)*(16-fx)+((taps[1]>>shift)&255)*fx)>>4;
        const auto bottom=(((taps[2]>>shift)&255)*(16-fx)+((taps[3]>>shift)&255)*fx)>>4;
        result|=((top*(16-fy)+bottom*fy)>>4)<<shift;
    }
    return result;
}
unsigned GeServices::shade(unsigned color,float u,float v,bool linear) const {
    if(!(registers_[0x1e]&1))return color;
    const auto tex=texture(u,v,linear),function=registers_[0xc9]&7;
    if(function>4)unsupported("Unsupported GE texture function");
    unsigned output=0;const bool rgba=registers_[0xc9]&0x100;
    for(unsigned shift=0;shift<32;shift+=8) {
        const unsigned p=(color>>shift)&255,t=(tex>>shift)&255;
        unsigned component=p;
        if(shift==24) {
            if(rgba&&function!=1)component=function==3?t:((p+1)*t)>>8;
        } else {
            const unsigned scale=(registers_[0xc9]&0x10000)?2:1;
            if(function==0)component=((p+1)*t*scale)>>8;
            else if(function==1)component=rgba?((p*(255-(tex>>24))+t*(tex>>24)+255)*scale)>>8:t*scale;
            else if(function==2)component=((p*(255-t)+((registers_[0xca]>>shift)&255)*t+255)*scale)>>8;
            else if(function==3)component=t*scale;
            else component=(p+t)*scale;
        }
        output|=std::min(component,255u)<<shift;
    }
    return output;
}
void GeServices::rectangles(unsigned count) {
    const bool textured=registers_[0x1e]&1;
    const unsigned width=registers_[0x9d]&0x7ff,format=registers_[0xd2]&3;
    if(!width)throw psprecomp::Error("GE rectangle has no framebuffer stride");
    const auto base=framebuffer(registers_[0x9c],registers_[0x9d]);
    for(unsigned i=0;i<count;i+=2) {
        unsigned stride{};const auto a=vertex(vertex_address_,stride),b=vertex(vertex_address_+stride,stride);vertex_address_+=2*stride;
        if(!pixels)std::cout<<"GE first rectangle: color="<<psprecomp::hex32(b.color)<<" uv="<<a.u<<','<<a.v<<" -> "<<b.u<<','<<b.v<<" xy="<<a.x<<','<<a.y<<" -> "<<b.x<<','<<b.y<<'\n';
        if(a.x==b.x||a.y==b.y)continue;
        if(std::abs(a.x)>65536||std::abs(a.y)>65536||std::abs(b.x)>65536||std::abs(b.y)>65536)throw psprecomp::Error("GE rectangle position exceeds supported fixed-point range");
        const auto clip1=registers_[0xd4],clip2=registers_[0xd5],region1=registers_[0x15],region2=registers_[0x16];
        const int x0=std::max({0,int(std::ceil(std::min(a.x,b.x)-0.5f)),int(clip1&1023),int(region1&1023)});
        const int y0=std::max({0,int(std::ceil(std::min(a.y,b.y)-0.5f)),int((clip1>>10)&1023),int((region1>>10)&1023)});
        const int x1=std::min({int(width),int(std::ceil(std::max(a.x,b.x)-0.5f)),int((clip2&1023)+1),int((region2&1023)+1)});
        const int y1=std::min({1024,int(std::ceil(std::max(a.y,b.y)-0.5f)),int(((clip2>>10)&1023)+1),int(((region2>>10)&1023)+1)});
        const bool minifying=std::abs((b.u-a.u)/(b.x-a.x))>1||std::abs((b.v-a.v)/(b.y-a.y))>1;
        const auto filter=(registers_[0xc6]>>(minifying?0:8))&7;
        if(textured&&filter>1)throw psprecomp::Error("GE mipmapped rectangle filtering requires implementation");
        for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x) {
            unsigned color=b.color;
            if(textured)color=shade(color,a.u+(x+0.5f-a.x)*(b.u-a.u)/(b.x-a.x),a.v+(y+0.5f-a.y)*(b.v-a.v)/(b.y-a.y),filter==1);
            fragment(x,y,b.z,color);
        }
    }
}
}
