#include "psprecomp/guest_memory.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <utility>

void require(bool value) {if(!value)throw std::runtime_error("PSP data-cache visibility regression");}
int main() {
    try {
        psprecomp::GuestMemory memory;constexpr unsigned address=0x08810000;
        memory.store32(address,1);memory.enable_data_cache();auto fast=memory.aot_fast_view();
        fast.aot_store32(address,2);require(memory.load32(address|0x80000000)==2);
        require(memory.device_load32(address)==1&&memory.load32(address|0x40000000)==1);
        memory.cache_operation(0x1a,address);require(memory.device_load32(address)==2);
        memory.device_store32(address,3);require(memory.load32(address)==2);
        memory.cache_operation(0x19,address);require(memory.load32(address)==3);
        memory.aot_store32(address,4);memory.device_store32(address,5);
        memory.cache_operation(0x1b,address);require(memory.device_load32(address)==4&&memory.load32(address)==4);
        memory.aot_store8(address+63,0xab);fast.aot_store16(address+64,0x1234);memory.store32(address+126,0xdeadbeef);
        memory.dcache_range(address,192,true,true);
        require(memory.device_load8(address+63)==0xab&&memory.device_load16(address+64)==0x1234&&memory.device_load32(address+126)==0xdeadbeef);
        memory.store8(address,7);memory.aot_copy_lz_match(address+1,address,130);
        require(memory.load8(address+130)==7&&memory.device_load8(address+130)!=7);
        memory.dcache_all(true,true);require(memory.device_load8(address+130)==7);
        std::array<std::uint8_t,128> input{};input.fill(42);memory.copy_in(address+17,input);
        std::array<std::uint8_t,128> output{};memory.copy_out(address+17,output);require(output==input);
        memory.zero(address+31,80);memory.dcache_all(true,true);
        for(unsigned i=0;i<128;++i)require(memory.device_load8(address+17+i)==(i>=14&&i<94?0:42));
        require(!memory.raw_pointer(address,4)&&!std::as_const(memory).raw_pointer(address,4)&&memory.raw_pointer(address|0x40000000,4));
        memory.protect_executable(address+256,64);bool rejected=false;
        try{fast.aot_store32(address+256,123);}catch(const std::exception&){rejected=true;}require(rejected);
        rejected=false;try{memory.device_store32(address+256,123);}catch(const std::exception&){rejected=true;}require(rejected);
        rejected=false;try{memory.cache_operation(0x1f,address);}catch(const std::exception&){rejected=true;}require(rejected);
        require(memory.cache_statistics().writebacks>0&&memory.cache_statistics().invalidations>0);
        std::array<std::uint8_t,16> quad{};for(unsigned i=0;i<quad.size();++i)quad[i]=static_cast<std::uint8_t>(i);
        require(memory.load32(address+512)==0);memory.device_copy_in((address+512)|0x40000000,quad);
        require(memory.device_load32(address+512)==0x03020100&&memory.load32(address+512)==0);
        memory.cache_operation(0x19,address+512);require(memory.load32(address+512)==0x03020100);
        memory.store32(address+512,0xdeadbeef);memory.memory_barrier();require(memory.device_load32(address+512)==0x03020100);
        rejected=false;try{memory.device_copy_in(address+248,quad);}catch(const std::exception&){rejected=true;}require(rejected&&memory.device_load32(address+248)==0);
        // GE/display word and row copies preserve EDRAM mirroring and cache isolation.
        const std::array<std::uint8_t,4> edge{0x12,0x34,0x56,0x78};
        memory.device_copy_in(0x041ffffe,edge);std::array<std::uint8_t,4> mirrored{};
        memory.device_copy_out(0x445ffffe,mirrored);require(mirrored==edge);
        require(memory.device_load16(0x04000000)==0x7856&&memory.device_load16(0x041ffffe)==0x3412);
        // Compare wide reads with bytes across cache lines, aliases and physical mirrors.
        for(unsigned base:{0x08820000u,0x041fffc0u,0x00010000u}){
            for(unsigned i=0;i<128;++i)memory.device_store8(base+i,std::uint8_t(i*37));
            for(unsigned alias:{0u,0x40000000u,0x80000000u,0xa0000000u})for(unsigned offset=0;offset<124;++offset){
                const auto at=(base+offset)|alias;
                const auto word=unsigned(memory.load8(at))|(unsigned(memory.load8(at+1))<<8)|(unsigned(memory.load8(at+2))<<16)|(unsigned(memory.load8(at+3))<<24);
                require(memory.load16(at)==(word&65535)&&memory.load32(at)==word);
            }
        }
        for(unsigned at:{0x09fffffeu,0x00013ffeu,0x04fffffeu}){
            rejected=false;try{(void)memory.load32(at);}catch(const std::exception&){rejected=true;}require(rejected);
        }
        // In-place cached stores keep cache_write's line state and statistics; misses still range-check.
        memory.dcache_all(true,true);const auto before=memory.cache_statistics();
        memory.store32(address+2048,0xa1b2c3d4);memory.store16(address+2052,0x5566);memory.store8(address+2054,0x77);
        const auto after=memory.cache_statistics();require(after.misses==before.misses+1&&after.hits==before.hits+2);
        require(memory.load32(address+2048)==0xa1b2c3d4&&memory.load32(address+2052)==0x00775566&&memory.device_load32(address+2048)==0);
        memory.dcache_all(true,false);require(memory.device_load32(address+2048)==0xa1b2c3d4&&memory.device_load32(address+2052)==0x00775566);
        for(unsigned at:{0x0a000000u,0x8a000040u}){
            rejected=false;try{memory.store32(at,1);}catch(const std::exception&){rejected=true;}require(rejected);
            rejected=false;try{(void)memory.load8(at);}catch(const std::exception&){rejected=true;}require(rejected);
        }
        memory.store32(address+1024,0x12345678);const auto begin=std::chrono::steady_clock::now();std::uint64_t sum=0;
        for(unsigned i=0;i<1'000'000;++i)sum+=memory.load32(address+1024);
        require(sum==std::uint64_t{0x12345678}*1'000'000);
        std::cout<<"Cached word probe ns="<<std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count()<<'\n';
        std::cout<<"Cached/uncached aliases, physical DMA visibility, writeback/invalidate, AOT/bulk paths and executable guards passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
