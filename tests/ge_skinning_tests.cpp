#include "psp_ge.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <random>

// Vectorized skinning keeps the scalar GE formula's bits: every row repeats the same multiplies, adds and 24-bit
// truncations in the same order, so finite results match exactly and overflowing ones stay nonfinite.
int main() {
    auto reference=[](const float* bones,const float* weights,unsigned count,const std::array<float,3>& position,const std::array<float,3>& normal,
        std::array<float,3>& skinned_position,std::array<float,3>& skinned_normal){
        auto f24=[](float value){const auto bits=std::bit_cast<std::uint32_t>(value);return std::bit_cast<float>((bits&0x7f800000u)?bits&0xffffff00u:bits&0x80000000u);};
        skinned_position={};skinned_normal={};
        for(unsigned bone=0;bone<count;++bone)for(unsigned row=0;row<3;++row) {
            const auto start=bone*12+row;
            skinned_position[row]=f24(skinned_position[row]+f24(weights[bone]*bones[start+9]));
            for(unsigned col=0;col<3;++col){const auto matrix=f24(weights[bone]*bones[start+col*3]);skinned_position[row]=f24(skinned_position[row]+f24(position[col]*matrix));skinned_normal[row]=f24(skinned_normal[row]+f24(normal[col]*matrix));}
        }
    };
    // Mostly moderate magnitudes, plus signed zeros, denormals and values large enough to overflow.
    std::mt19937 random(20261209);
    auto value=[&]{
        const auto kind=random()%16;const std::uint32_t sign=(random()&1u)<<31;
        if(kind==0)return std::bit_cast<float>(sign);
        // mt19937's result_type is 64-bit on LP64 hosts; bit_cast needs exactly 32 bits.
        if(kind==1)return std::bit_cast<float>(static_cast<std::uint32_t>(sign|(random()&0x7fffffu)));
        const std::uint32_t exponent=kind==2?200+random()%54:110+random()%36;
        return std::bit_cast<float>(static_cast<std::uint32_t>(sign|(exponent<<23)|(random()&0x7fffffu)));
    };
    auto same=[](float expected,float actual){return pspnative::finite(expected)?std::bit_cast<std::uint32_t>(expected)==std::bit_cast<std::uint32_t>(actual):!pspnative::finite(actual);};
    unsigned finite_cases=0;constexpr unsigned cases=1000000;
    for(unsigned test=0;test<cases;++test) {
        std::array<float,96> bones;std::array<float,8> weights;for(auto& b:bones)b=value();for(auto& w:weights)w=value();
        const std::array<float,3> position{value(),value(),value()},normal{value(),value(),value()};const unsigned count=1+test%8;
        std::array<float,3> expected_position,expected_normal,actual_position,actual_normal;
        reference(bones.data(),weights.data(),count,position,normal,expected_position,expected_normal);
        pspnative::skin(bones.data(),weights.data(),count,position,normal,actual_position,actual_normal);
        bool all_finite=true;
        for(unsigned c=0;c<3;++c) {
            if(!same(expected_position[c],actual_position[c])||!same(expected_normal[c],actual_normal[c])){std::cerr<<"Skinning differs in case "<<test<<'\n';return 1;}
            all_finite&=pspnative::finite(expected_position[c])&&pspnative::finite(expected_normal[c]);
        }
        finite_cases+=all_finite;
    }
    std::cout<<"Skinning matches the scalar GE formula bit for bit; "<<finite_cases<<" of "<<cases<<" cases stay finite\n";return 0;
}
