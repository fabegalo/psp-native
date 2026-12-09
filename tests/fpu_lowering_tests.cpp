#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>

// PSPRecomp patch 0016 lowers MUL.S by testing the product and NaN tests by self-comparison;
// both must select exactly what the classification calls did.
static float operand_tests(float fs,float ft){return (std::isinf(fs)&&ft==0.0f)||(std::isinf(ft)&&fs==0.0f)?std::bit_cast<float>(0x7FC00000u):fs*ft;}
static float product_test(float fs,float ft){const float product=fs*ft;return product!=product&&fs==fs&&ft==ft?std::bit_cast<float>(0x7FC00000u):product;}
int main(){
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
