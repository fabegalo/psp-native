#include "psprecomp/guest_memory.hpp"
#include <array>
#include <atomic>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <vector>

void require(bool value,const std::source_location at=std::source_location::current()){
    if(!value)throw std::runtime_error("eDRAM regression at line "+std::to_string(at.line()));
}
// Independent bit routing, including the zero-width controller layout.
unsigned physical(unsigned address,unsigned width){
    const unsigned mirror=(address>>21)&3,offset=address&0x1fffff;
    if(!(mirror&1))return offset;
    unsigned result=offset;
    if(mirror==3){
        if(!width){result=(offset&~0x600)|((offset&0x200)<<1)|((offset&0x400)>>1);}
        else{
            unsigned last=0;for(unsigned v=width;v>1;v>>=1)++last;
            result=offset&~(width-32);
            for(unsigned bit=5;bit<last;++bit)if(offset&(1u<<bit))result|=1u<<(bit+1==last?5:bit+1);
        }
    }
    return result^(width?(width*8)|64:0x600);
}
int main(){try{
    psprecomp::GuestMemory memory;
    require(memory.vram_translation_width()==0x400);
    auto fast=memory.aot_fast_view();
    const unsigned widths[]{0,0x200,0x400,0x800,0x1000};
    // Measured CPU mirror offsets of physical bytes 0 and 0x20.
    const unsigned basis[5][4]{{0x600,0x620,0x600,0x620},{0x1040,0x1060,0x1020,0x1120},
        {0x2040,0x2060,0x2020,0x2220},{0x4040,0x4060,0x4020,0x4420},{0x8040,0x8060,0x8020,0x8820}};
    unsigned previous=0x400;
    for(unsigned mode=0;mode<5;++mode){
        const auto width=widths[mode];require(memory.set_vram_translation_width(width)==previous);previous=width;
        for(unsigned i=0;i<4;++i)require(physical((i<2?0x04200000:0x04600000)+basis[mode][i],width)==(i&1?32:0));
        for(unsigned mirror=0;mirror<4;++mirror)for(unsigned alias:{0u,0x40000000u,0x80000000u,0xa0000000u}){
            const unsigned base=(0x04000000+mirror*0x200000)|alias;
            for(unsigned offset:{0u,30u,31u,62u,63u,510u,511u,0x407fu,0x1ffffcu}){
                for(unsigned i=0;i<4;++i)memory.device_store8(0x04000000+physical(base+offset+i,width),std::uint8_t(0x91+i));
                require(memory.load8(base+offset)==0x91&&memory.load16(base+offset)==0x9291&&memory.load32(base+offset)==0x94939291);
                require(fast.aot_load16(base+offset)==0x9291&&fast.aot_load32(base+offset)==0x94939291);
                fast.aot_store32(base+offset,0xaabbccdd);
                for(unsigned i=0;i<4;++i)require(memory.device_load8(0x04000000+physical(base+offset+i,width))==std::uint8_t(0xaabbccdd>>(8*i)));
                memory.store16(base+offset,0x1234);require(fast.aot_load16(base+offset)==0x1234);
                memory.store8(base+offset,0x55);require(fast.aot_load8(base+offset)==0x55);
            }
            require(bool(memory.raw_pointer(base,64))==!(mirror&1));
            std::array<std::uint8_t,1100> input{},output{};for(unsigned i=0;i<input.size();++i)input[i]=std::uint8_t(i*17);
            memory.copy_in(base+19,input);memory.copy_out(base+19,output);require(input==output);
            for(unsigned i=0;i<input.size();++i)require(memory.device_load8(0x04000000+physical(base+19+i,width))==input[i]);
            memory.zero(base+39,1001);memory.copy_out(base+19,output);
            for(unsigned i=0;i<input.size();++i)require(output[i]==(i>=20&&i<1021?0:input[i]));
        }
        for(unsigned boundary:{0x041fffffu,0x043fffffu,0x045fffffu}){
            memory.store32(boundary,0x76543210);require(memory.load32(boundary)==0x76543210);
            std::array<std::uint8_t,71> data{};data.fill(0xef);memory.copy_in(boundary-33,data);
            for(unsigned i=0;i<data.size();++i)require(memory.load8(boundary-33+i)==0xef);
        }
    }
    bool rejected=false;try{memory.set_vram_translation_width(0x600);}catch(const std::exception&){rejected=true;}
    require(rejected&&memory.vram_translation_width()==0x1000);
    rejected=false;try{memory.load32(0x047ffffe);}catch(const std::exception&){rejected=true;}require(rejected);
    memory.enable_data_cache();
    for(auto width:widths){
        memory.dcache_all(false,true);memory.set_vram_translation_width(width);
        const unsigned address=0x046003e0;
        memory.device_store32(address,1);require(fast.aot_load32(address)==1);
        memory.device_store32(address,2);require(memory.load32(address)==1);
        memory.cache_operation(0x19,address);require(memory.load32(address)==2);
        fast.aot_store32(address,3);fast.aot_store32(address+32,4);
        require(memory.device_load32(address)==2);memory.dcache_all(true,true);
        require(memory.device_load32(address)==3&&memory.device_load32(address+32)==4);
        std::array<std::uint8_t,99> input{},output{};input.fill(0x47);
        memory.copy_in(address+7,input);memory.dcache_all(true,true);memory.device_copy_out(address+7,output);require(input==output);
        memory.load32(address);memory.set_vram_translation_width(width==0x800?0x400:0x800);
        require(memory.load32(address)==3); // Controller writes do not silently flush a CPU cache line.
    }
    memory.dcache_all(false,true);
    // A word spanning a remapped block observes one controller value, even during host GE/CPU overlap.
    for(unsigned i=0;i<0x200000;++i)memory.device_store8(0x04000000+i,std::uint8_t((i>>5)^(i>>11)));
    const unsigned address=0x446003ff;
    auto expected=[&](unsigned width){unsigned v=0;for(unsigned i=0;i<4;++i)v|=unsigned(memory.vram_bytes()[physical(address+i,width)])<<(8*i);return v;};
    const auto a=expected(0x400),b=expected(0x800);
    memory.set_vram_translation_width(0x400);std::atomic<bool> done{};
    std::thread controller([&]{while(!done.load()){memory.set_vram_translation_width(0x400);memory.set_vram_translation_width(0x800);}});
    bool coherent=true;for(unsigned i=0;i<10000;++i){const auto value=memory.device_load32(address);coherent&=value==a||value==b;}
    done=true;controller.join();require(coherent);
    {
        // 4 MiB of eDRAM starts with 2 MiB mapped as above; mapped whole it is linear, without mirrors.
        psprecomp::GuestMemory large(0x04000000,0x00400000);
        require(large.vram_size()==0x00200000&&large.vram_bytes().size()==0x00400000);
        large.set_vram_translation_width(0x800);
        large.device_store32(0x04000000,0x12345678);require(large.device_load32(0x04400000)==0x12345678);
        large.set_vram_size(0x00400000);
        require(large.vram_size()==0x00400000&&large.device_load32(0x04000000)==0x12345678);
        std::vector<std::uint8_t> image(0x00400000),back(image.size());
        for(unsigned i=0;i<image.size();++i)image[i]=std::uint8_t(i*31+(i>>11));
        large.device_copy_in(0x04000000,image);large.device_copy_out(0x04000000,back);
        require(back==image&&std::equal(image.begin(),image.end(),large.vram_bytes().begin()));
        require(large.raw_pointer(0x44200000,0x200000)==large.vram_bytes().data()+0x200000&&!large.raw_pointer(0x44200001,0x200000));
        require(large.device_load32(0x041ffffe)==(image[0x1ffffe]|image[0x1fffff]<<8|image[0x200000]<<16|unsigned(image[0x200001])<<24));
        require(large.contains(0x043ffffc,4)&&!large.contains(0x043ffffd,4)&&!large.contains(0x04400000,4));
        rejected=false;try{large.load32(0x04400000);}catch(const std::exception&){rejected=true;}require(rejected);
        large.enable_data_cache();large.store32(0x04300010,77);require(large.load32(0x44300010)!=77);
        large.dcache_all(true,true);require(large.load32(0x44300010)==77);
        large.set_vram_size(0x00200000);require(large.contains(0x047ffffc,4));
        rejected=false;try{memory.set_vram_size(0x00400000);}catch(const std::exception&){rejected=true;}require(rejected);
    }
    std::cout<<"PASS: eDRAM layouts, aliases, AOT, bulk access and cache coherence\n";
    return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
