#include "psp_ge.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <iostream>
#include <utility>

// The one-floor bilinear split equals the earlier two-step floor and subtraction for every accepted coordinate where
// its shortcut applies (0.5 <= u <= 2^20), and for every 61st float encoding elsewhere.
int main() {
    for(unsigned v=0;v<65536;++v){
        if(pspnative::rgba_from_565_bytes(std::uint8_t(v),std::uint8_t(v>>8))!=pspnative::rgba_from_pixel(v,0)){
            std::cerr<<"565 byte decode differs at "<<v<<'\n';return 1;
        }
    }
    // Compare mixed rising and falling channels at every pair of four-bit fractions.
    auto scalar=[](unsigned a,unsigned b,unsigned c,unsigned d,unsigned x,unsigned y){
        auto lerp=[](unsigned l,unsigned r,unsigned f){return (l*(16-f)+r*f)/16;};
        unsigned result=0;
        for(unsigned shift=0;shift<32;shift+=8){
            auto channel=[shift](unsigned color){return (color>>shift)&255;};
            result|=lerp(lerp(channel(a),channel(b),x),lerp(channel(c),channel(d),x),y)<<shift;
        }
        return result;
    };
    for(unsigned i=0;i<256;++i){
        const unsigned a=i*0x01010101u,b=a^0xff00ff00u,c=a^0x00ff00ffu,d=i*0x9e3779b9u;
        for(unsigned x=0;x<16;++x)for(unsigned y=0;y<16;++y){
            if(pspnative::bilinear_rgba(a,b,c,d,x,y)!=scalar(a,b,c,d,x,y)){
                std::cerr<<"Bilinear channels differ at "<<i<<' '<<x<<' '<<y<<'\n';return 1;
            }
        }
    }
    auto reference=[](float u){const int x=pspnative::floor_int(u-0.5f);return std::pair<int,unsigned>{x,unsigned(std::min(std::max(pspnative::floor_int((u-0.5f-x)*16),0),15))};};
    std::uint64_t checked=0;
    auto matches=[&](std::uint32_t bits){
        const float u=std::bit_cast<float>(bits);
        if(!pspnative::finite(u)||!(u>=-1048576.0f&&u<=1048576.0f))return true;
        ++checked;return pspnative::bilinear_split(u)==reference(u);
    };
    for(auto bits=std::bit_cast<std::uint32_t>(0.5f);bits<=std::bit_cast<std::uint32_t>(1048576.0f);++bits)
        if(!matches(bits)){std::cerr<<"Bilinear split differs at "<<std::hex<<bits<<'\n';return 1;}
    for(std::uint64_t bits=0;bits<=0xffffffffull;bits+=61)
        if(!matches(std::uint32_t(bits))){std::cerr<<"Bilinear split differs at "<<std::hex<<bits<<'\n';return 1;}
    std::cout<<"Bilinear texel and fraction bits match the two-step split for "<<checked<<" coordinates\n";return 0;
}
