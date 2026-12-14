#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/decoder.hpp"

// PSPRecomp patch 0016 lowers MUL.S by testing the product and NaN tests by self-comparison;
// both must select exactly what the classification calls did.
static float operand_tests(float fs,float ft){return (std::isinf(fs)&&ft==0.0f)||(std::isinf(ft)&&fs==0.0f)?std::bit_cast<float>(0x7FC00000u):fs*ft;}
static float product_test(float fs,float ft){const float product=fs*ft;return product!=product&&fs==fs&&ft==ft?std::bit_cast<float>(0x7FC00000u):product;}
int main(){
    psprecomp::AllegrexContext cpu{};
    using K=psprecomp::OpcodeKind;
    using psprecomp::decode_allegrex;
    if(decode_allegrex(0x010b001c).kind!=K::Madd||decode_allegrex(0x010b001d).kind!=K::Maddu||
       decode_allegrex(0x010b002e).kind!=K::Msub||decode_allegrex(0x010b002f).kind!=K::Msubu||
       decode_allegrex(0x010b081c).kind!=K::Unsupported)return 1;
    cpu.accumulate_product(UINT32_MAX,2,false,false);
    if(cpu.hi!=UINT32_MAX||cpu.lo!=UINT32_MAX-1)return 1;
    cpu.accumulate_product(UINT32_MAX,2,false,true);
    if(cpu.hi||cpu.lo)return 1;
    cpu.accumulate_product(UINT32_MAX,UINT32_MAX,true,false);
    if(cpu.hi!=UINT32_MAX-1||cpu.lo!=1)return 1;
    cpu.accumulate_product(UINT32_MAX,UINT32_MAX,true,true);
    if(cpu.hi||cpu.lo)return 1;
    cpu.eat_vfpu_prefixes();
    const float special[]{-0.0f,std::bit_cast<float>(0x807fffffu),
                          std::bit_cast<float>(0xffc00001u),std::bit_cast<float>(0x7f800001u)};
    float result[4]{};
    cpu.write_vfpu_vector(special,0,4);
    cpu.execute_vfpu_vsgn(0,0,4);
    cpu.read_vfpu_vector(result,0,4);
    if(std::bit_cast<unsigned>(result[0])||std::bit_cast<unsigned>(result[1])||
       result[2]!=-1||result[3]!=1){std::cerr<<"VSGN special values differ\n";return 1;}
    const float values_in[]{2,-2,0,9};
    cpu.write_vfpu_vector(values_in,0,4);
    cpu.vfpu_ctrl[0]|=1u<<17; // Negate the second source.
    cpu.vfpu_ctrl[1]|=1u<<8;  // Compare the first source with 3.
    cpu.vfpu_ctrl[2]=1u<<11; // Preserve the final lane.
    cpu.execute_vfpu_vsgn(0,0,4);
    cpu.read_vfpu_vector(result,0,4);
    if(result[0]!=-1||result[1]!=1||result[2]!=0||result[3]!=9||
       cpu.vfpu_ctrl[0]!=0xe4||cpu.vfpu_ctrl[1]!=0xe4||cpu.vfpu_ctrl[2]){
        std::cerr<<"VSGN prefix handling differs\n";return 1;
    }
    const std::uint32_t values[]{0x00000000u,0x80000000u,0x00000001u,0x807FFFFFu,0x3F800000u,0xBF800000u,0x1F800000u,0x5F800000u,
        0x7F7FFFFFu,0xFF7FFFFFu,0x7F800000u,0xFF800000u,0x7FC00000u,0xFFC00000u,0x7F800001u,0x7FC12345u,0xFFA00000u};
    for(const auto a:values){
        const volatile float value=std::bit_cast<float>(a);
        if(std::isnan(value)!=(value!=value)){std::cerr<<"NaN self-comparison differs for "<<std::hex<<a<<'\n';return 1;}
        for(const auto b:values){
            const auto expected=std::bit_cast<std::uint32_t>(operand_tests(std::bit_cast<float>(a),std::bit_cast<float>(b)));
            const auto actual=std::bit_cast<std::uint32_t>(product_test(std::bit_cast<float>(a),std::bit_cast<float>(b)));
            if(expected!=actual){std::cerr<<"MUL.S lowering differs for "<<std::hex<<a<<" * "<<b<<'\n';return 1;}
        }
    }
    std::cout<<"MUL.S product and NaN self-comparison tests match classification for zeros, subnormals, extremes, infinities and NaNs\n";return 0;
}
