#include "psprecomp/runtime.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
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
        memory.cache_operation(0x19,address);
        memory.cache_operation(0x1e,address+63);
        memory.device_store32(address,9);
        require(memory.load32(address)==3);
        memory.store32(address,7);memory.cache_operation(0x1e,address);
        require(memory.load32(address)==7&&memory.device_load32(address)==9);
        memory.aot_store32(address,4);memory.device_store32(address,5);
        memory.cache_operation(0x1b,address);require(memory.device_load32(address)==4&&memory.load32(address)==4);
        memory.aot_store8(address+63,0xab);fast.aot_store16(address+64,0x1234);memory.store32(address+126,0xdeadbeef);
        memory.dcache_range(address,192,true,true);
        require(memory.device_load8(address+63)==0xab&&memory.device_load16(address+64)==0x1234&&memory.device_load32(address+126)==0xdeadbeef);
        memory.store8(address,7);memory.aot_copy_lz_match(address+1,address,130);
        require(memory.load8(address+130)==7&&memory.device_load8(address+130)!=7);
        memory.dcache_all(true,true);require(memory.device_load8(address+130)==7);
        {
            constexpr unsigned target=address+0x410;
            std::array<std::uint8_t,16> quad{1,2,3,4};
            quad[15]=0xff;
            memory.store32(target,0x12345678);
            memory.device_copy_in(target,quad);
            require(memory.load32(target)==0x12345678&&memory.device_load32(target)==0x04030201);
            memory.cache_operation(0x1b,target);
            require(memory.device_load32(target)==0x12345678);
            memory.device_copy_in(target,quad);
            require(memory.load32(target)==0x04030201&&memory.load8(target+15)==0xff);
            // A CPU store in the same line must not resurrect pre-VFPU contents.
            memory.store32(target+16,0xdeadbeef);
            quad[0]=0x55;memory.copy_in(target,quad);
            memory.cache_operation(0x1b,target);
            require(memory.device_load32(target)==0x04030255&&memory.device_load32(target+16)==0xdeadbeef);
            quad[0]=0x66;memory.copy_in(target|0x40000000,quad);
            require(memory.device_load32(target)==0x04030266);
        }
        std::array<std::uint8_t,128> input{};input.fill(42);memory.copy_in(address+17,input);
        std::array<std::uint8_t,128> output{};memory.copy_out(address+17,output);require(output==input);
        memory.zero(address+31,80);memory.dcache_all(true,true);
        for(unsigned i=0;i<128;++i)require(memory.device_load8(address+17+i)==(i>=14&&i<94?0:42));
        require(!memory.raw_pointer(address,4)&&!std::as_const(memory).raw_pointer(address,4)&&memory.raw_pointer(address|0x40000000,4));
        memory.cache_operation(0x1e,address);
        const auto writes=memory.cache_statistics().writebacks;
        memory.cache_operation(0x18,address+8);
        memory.cache_operation(0x1a,address);
        require(memory.cache_statistics().writebacks==writes+1);
        memory.protect_executable(address+256,64);bool rejected=false;
        try{memory.cache_operation(0x18,address+287);}catch(const std::exception&){rejected=true;}require(rejected);
        rejected=false;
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
        memory.device_copy_out(0x441ffffe,mirrored);require(mirrored==edge);
        require(memory.device_load16(0x04002040)==0x7856&&memory.device_load16(0x041ffffe)==0x3412);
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
        // AOT views take hits in the most recent way inline with cache_line()'s recency and dirty state; misses,
        // line crossings, uncached aliases and the scratchpad keep the out-of-line paths.
        memory.dcache_all(true,true);const auto aot_before=memory.cache_statistics();
        fast.aot_store32(address+3072,0x0badf00d);fast.aot_store16(address+3076,0x4455);fast.aot_store8(address+3078,0x66);
        require(fast.aot_load32(address+3072)==0x0badf00d&&fast.aot_load16(address+3076)==0x4455&&fast.aot_load8(address+3078)==0x66);
        fast.aot_store32(0x00010010,7);require(fast.aot_load32(0x00010010)==7);
        fast.aot_store32((address+3200)|0x40000000,9);require(fast.aot_load32((address+3200)|0x40000000)==9);
        require(fast.aot_load32((address+3072)|0x80000000u)==0x0badf00d);  // a kernel alias hits the same line out of line
        const auto aot_after=memory.cache_statistics();require(aot_after.misses==aot_before.misses+1);
        require(memory.device_load32(address+3072)==0);memory.dcache_range(address+3072,64,true,false);
        require(memory.device_load32(address+3072)==0x0badf00d&&memory.device_load32(address+3076)==0x00664455);
        fast.aot_store32(address+3134,0x11223344);require(fast.aot_load32(address+3134)==0x11223344&&memory.load32(address+3134)==0x11223344);
        const unsigned way_a=address+0x4000,way_b=way_a+8192,way_c=way_b+8192;  // three tags of one set
        memory.dcache_all(true,true);fast.aot_store32(way_a,0xa);fast.aot_store32(way_b,0xb);require(fast.aot_load32(way_a)==0xa);
        fast.aot_store32(way_c,0xc);require(memory.device_load32(way_b)==0xb&&memory.device_load32(way_a)==0);  // the hit kept way_a recent
        fast.aot_store32(way_a,0x1a);  // back in the other way, resident and dirty again after each switch
        require(fast.aot_load32(way_c)==0xc&&fast.aot_load32(way_a)==0x1a&&fast.aot_load32(way_c)==0xc&&memory.load32(way_a)==0x1a);
        memory.dcache_range(way_a,64,true,true);require(memory.device_load32(way_a)==0x1a&&fast.aot_load32(way_c)==0xc);
        for(unsigned at:{1u,3u,5u}){rejected=false;try{(void)fast.aot_load32(at);}catch(const std::exception&){rejected=true;}require(rejected);}  // no line is resident there
        // Repeated stores to a dirty line skip the executable guard only while nothing in the line is protected.
        const unsigned guarded=address+0xa000;fast.aot_store32(guarded,1);fast.aot_store32(guarded,2);
        memory.protect_executable(guarded+32,4);
        rejected=false;try{fast.aot_store32(guarded+32,3);}catch(const std::exception&){rejected=true;}require(rejected&&memory.load32(guarded+32)==0);
        fast.aot_store32(guarded,4);fast.aot_store8(guarded+36,5);
        rejected=false;try{fast.aot_store8(guarded+35,3);}catch(const std::exception&){rejected=true;}require(rejected);
        memory.protect_executable(guarded+16,64);memory.unprotect_executable(guarded+32,4);  // the wider range still covers it
        rejected=false;try{fast.aot_store32(guarded+32,3);}catch(const std::exception&){rejected=true;}require(rejected);
        memory.unprotect_executable(guarded+16,64);fast.aot_store32(guarded+32,6);require(fast.aot_load32(guarded+32)==6);
        // A written-back line is clean: the next store must make it dirty again.
        memory.dcache_range(guarded,64,true,false);require(memory.device_load32(guarded)==4&&memory.device_load32(guarded+32)==6);
        fast.aot_store32(guarded,7);memory.dcache_range(guarded,64,true,true);require(memory.device_load32(guarded)==7);
        // Uncached main-RAM stores of every width and alignment write exactly their bytes, reach the last ones and stay guarded.
        for(unsigned i=0;i<16;++i)memory.store8((address+0xc000+i)|0x40000000u,std::uint8_t(0x10+i));
        memory.store16((address+0xc001)|0x40000000u,0xbeef);memory.store32((address+0xc005)|0xa0000000u,0xcafef00d);
        require(memory.load32((address+0xc000)|0x40000000u)==0x13beef10&&memory.load32((address+0xc004)|0x40000000u)==0xfef00d14&&memory.load16((address+0xc008)|0x40000000u)==0x19ca);
        const unsigned end=0x48000000u+unsigned(memory.size());memory.store32(end-4,0x01020304);memory.store16(end-2,0x0506);memory.store8(end-1,7);
        require(memory.load32(end-4)==0x07060304&&memory.load16(end-2)==0x0706&&memory.load8(end-1)==7);
        for(unsigned length:{4u,2u}){rejected=false;try{length==4?memory.store32(end-3,1):memory.store16(end-1,1);}catch(const std::exception&){rejected=true;}require(rejected);}
        memory.protect_executable(address+0xc040,4);
        for(unsigned offset:{0xc040u,0xc03du}){rejected=false;try{memory.store32((address+offset)|0x40000000u,1);}catch(const std::exception&){rejected=true;}require(rejected);}
        memory.unprotect_executable(address+0xc040,4);
        // The dispatcher's recent targets follow a new registration of the same address and of one sharing its slot.
        {
            static unsigned calls[3];
            struct Unit{static void first(psprecomp::Runtime& rt,psprecomp::AllegrexContext&){++calls[0];rt.stop("first");}
                static void second(psprecomp::Runtime& rt,psprecomp::AllegrexContext&){++calls[1];rt.stop("second");}
                static void other(psprecomp::Runtime& rt,psprecomp::AllegrexContext&){++calls[2];rt.stop("other");}};
            psprecomp::Runtime machine;machine.register_function(0x08804000,&Unit::first,"first");
            machine.run(0x08804000,4);machine.run(0x08804000,4);machine.register_function(0x08804000,&Unit::second,"second");machine.run(0x08804000,4);
            machine.register_function(0x08805000,&Unit::other,"other");machine.run(0x08805000,4);machine.run(0x08804000,4);machine.run(0x88804000,4);
            require(calls[0]==2&&calls[1]==3&&calls[2]==1);
            machine.run(0x08806000,4);require(machine.stop_reason().find("No recompiled function")!=std::string::npos);
        }
        memory.store32(address+1024,0x12345678);const auto begin=std::chrono::steady_clock::now();std::uint64_t sum=0;
        for(unsigned i=0;i<1'000'000;++i)sum+=memory.load32(address+1024);
        require(sum==std::uint64_t{0x12345678}*1'000'000);
        std::cout<<"Cached word probe ns="<<std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count()<<'\n';
        std::cout<<"Cached/uncached aliases, physical DMA visibility, writeback/invalidate, AOT/bulk paths and executable guards passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
