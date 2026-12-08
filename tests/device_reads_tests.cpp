#include "psp_device_reads.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

void require(bool value){if(!value)throw std::runtime_error("Physical GE read mismatch");}
int main(){try{
    psprecomp::GuestMemory memory;
    memory.enable_data_cache();
    pspnative::DeviceReads checked(memory,false),direct(memory,true);
    std::vector<std::uint8_t> data(memory.size());
    std::uint32_t random=1;for(auto& byte:data){random=random*1664525u+1013904223u;byte=std::uint8_t(random>>24);}
    memory.device_copy_in(0x08000000,data);
    memory.device_copy_in(0x04000000,std::span(data).first(memory.vram_size()));
    memory.device_copy_in(0x00010000,std::span(data).first(16384));
    auto compare=[&](unsigned address){
        require(checked.load8(address)==direct.load8(address));
        require(checked.load16(address)==direct.load16(address));
        require(checked.load32(address)==direct.load32(address));
    };
    for(unsigned alias:{0u,0x40000000u,0x80000000u,0xa0000000u}){
        for(unsigned offset=0;offset+4<memory.size();offset+=997)compare((0x08000000+offset)|alias);
        for(unsigned offset=0;offset+4<16384;offset+=31)compare((0x00010000+offset)|alias);
        for(unsigned mirror=0;mirror<4;++mirror){
            const auto base=0x04000000+mirror*memory.vram_size();
            for(unsigned offset=0;offset+4<memory.vram_size();offset+=991)compare((base+offset)|alias);
            if(mirror<3)for(unsigned tail=1;tail<=8;++tail)compare((base+memory.vram_size()-tail)|alias);
        }
    }
    constexpr unsigned cached=0x08802000;
    const auto original=direct.load32(cached);memory.store32(cached,original^0xffffffffu);
    require(direct.load32(cached)==original);
    memory.dcache_range(cached,4,true,false);require(direct.load32(cached)==(original^0xffffffffu));
    memory.device_store32(cached,0x12345678);require(direct.load32(cached)==0x12345678);
    memory.protect_executable(cached,64);require(direct.load32(cached)==0x12345678);
    bool guarded=false;try{memory.device_store32(cached,0);}catch(const std::exception&){guarded=true;}require(guarded);
    for(unsigned address:{0u,0x00013fffu,0x047fffffu,0x09fffffeu,0xffffffffu}){
        bool old_error=false,new_error=false;
        try{(void)checked.load32(address);}catch(const std::exception&){old_error=true;}
        try{(void)direct.load32(address);}catch(const std::exception&){new_error=true;}
        require(old_error&&new_error);
    }
    std::cout<<"Physical reads match across unaligned RAM/EDRAM/scratchpad aliases, mirror boundaries, cache writeback, live device writes and protected code\n";
    return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
