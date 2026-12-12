#include "atrac_decoder.h"
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

void require(bool value) {if(!value)throw std::runtime_error("ATRAC DLL contract regression");}
int main() {
    try {
        require(!psp_atrac_create(2,2,1024,nullptr,0));
        require(!psp_atrac_create(1,3,1024,nullptr,0));
        require(!psp_atrac_create(0,2,192,nullptr,14));
        void* codec=psp_atrac_create(1,2,1024,nullptr,0);require(codec);
        std::array<std::uint8_t,1024> frame{};std::array<float,2048> left{},right{};int count=123;
        require(psp_atrac_decode(codec,frame.data(),1023,left.data(),right.data(),2048,&count)<0 && count==0);
        require(psp_atrac_decode(codec,frame.data(),1024,left.data(),right.data(),2047,&count)<0 && count==0);
        psp_atrac_flush(codec);psp_atrac_destroy(codec);psp_atrac_destroy(nullptr);
        std::cout<<"Replaceable ATRAC DLL ABI and invalid-input boundaries passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
