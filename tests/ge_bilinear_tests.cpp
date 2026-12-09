#include "psp_ge.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <iostream>
#include <utility>

// The one-floor bilinear split equals the earlier two-step floor and subtraction for every accepted coordinate where
// its shortcut applies (0.5 <= u <= 2^20), and for every 61st float encoding elsewhere.
int main() {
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
