#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <stdexcept>

void require(bool value,const std::source_location at=std::source_location::current()){
    if(!value)throw std::runtime_error("GE eDRAM regression at line "+std::to_string(at.line()));
}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
std::vector<std::uint8_t> render(bool direct,unsigned lanes,bool threaded){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&entry,"entry");auto& memory=runtime.memory();memory.enable_data_cache();
    pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,direct,lanes,threaded);
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto arg:args)cpu.gpr[i++]=arg;runtime.invoke_import("sceGe_user",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
    require(memory.vram_translation_width()==0x400);
    for(bool interrupts:{false,true}){
        kernel.interrupts_enabled=interrupts;
        require(call(0xB77905EA,{0x600})==0x800001fe&&memory.vram_translation_width()==0x400&&kernel.interrupts_enabled==interrupts);
    }
    constexpr unsigned list=0x08900000,vertices=0x08901000,depth=0x18000;
    unsigned cursor=list;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto submit=[&]{command(15,0);command(12,0);memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,24,true,false);call(0xAB49E76A,{list,0,UINT32_MAX,0});ge.pump();ge.drain();require(call(0xB287BD61,{1})==0);cursor=list;};
    const unsigned widths[]{0,0x200,0x400,0x800,0x1000};unsigned previous=0x400;
    for(auto width:widths)for(unsigned format=0;format<4;++format){
        require(call(0xB77905EA,{width})==previous);previous=width;
        const unsigned view=(format==3?0x04600000:0x04200000)+depth;
        memory.device_store16(view+2*(3*64+17),0x9876);
        memory.dcache_all(false,true);require(memory.load16(view+2*(3*64+17))==0x9876);
        // Clear goes through the GE depth layout, while color remains linear.
        for(unsigned i=0;i<2;++i){memory.store32(vertices+i*12,0xff123456);memory.store16(vertices+i*12+4,16+i*17);memory.store16(vertices+i*12+6,2+i*5);memory.store16(vertices+i*12+8,0x1234);}
        command(0x10,0x080000);command(1,vertices&0xffffff);command(0x12,0x80011c);command(0x15,0);command(0x16,63|(7<<10));
        command(0x9c,0);command(0x9d,64);command(0x9e,depth);command(0x9f,64);command(0xd2,format);command(0xd4,0);command(0xd5,63|(7<<10));
        command(0xd3,0x401);command(4,(6<<16)|2);command(0xd3,0);submit();
        require(memory.load16(view+2*(3*64+17))==0x9876);
        memory.dcache_range(view+2*(3*64+17),2,false,true);require(memory.load16(view+2*(3*64+17))==0x1234);
        for(unsigned y=2;y<7;++y)for(unsigned x=16;x<33;++x)require(memory.device_load16(view+2*(y*64+x))==0x1234);
        // Fixed physical locations provide an oracle independent of the CPU translated view.
        const unsigned logical=depth+2*(3*64+17);unsigned mapped=logical;
        if(format==3){
            if(!width)mapped=(logical&~0x600)|((logical&0x200)<<1)|((logical&0x400)>>1);
            else{unsigned bits=0;for(auto w=width;w>1;w>>=1)++bits;mapped=logical&~(width-32);for(unsigned b=5;b<bits;++b)if(logical&(1u<<b))mapped|=1u<<(b+1==bits?5:b+1);}
        }
        mapped^=width?(width<<3)|64:0x600;
        require(memory.device_load16(0x04000000+mapped)==0x1234);
        // A depth comparison consumes CPU-written depth through the same state, with writes masked.
        memory.store16(view+2*(2*64+16),0x1111);require(memory.device_load16(view+2*(2*64+16))==0x1234);
        memory.dcache_range(view+2*(2*64+16),2,true,false);
        const unsigned color=0x04000000+(2*64+16)*(format==3?4:2);
        memory.device_store32(color,0);
        command(1,vertices&0xffffff);command(0x23,1);command(0xde,2);command(0xe7,1);command(4,(6<<16)|2);submit();
        require(memory.device_load16(view+2*(2*64+16))==0x1111);
        require((format==3?memory.device_load32(color):memory.device_load16(color))==0);
        require((format==3?memory.device_load32(color+4):memory.device_load16(color+2))!=0);
        // Disabling the write mask updates the same physical halfword.
        command(1,vertices&0xffffff);command(0xde,1);command(0xe7,0);command(4,(6<<16)|2);submit();
        require(memory.device_load16(view+2*(2*64+16))==0x1234);
        require((format==3?memory.device_load32(color):memory.device_load16(color))!=0);
        command(0x23,0);submit();
    }
    // A stalled list must not prevent the controller register from changing.
    call(0xAB49E76A,{list,list,UINT32_MAX,0});require(call(0xB77905EA,{0x800})==0x1000);
    return memory.vram_bytes();
}
int main(){try{
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS","checked");
#else
    setenv("PSP_NATIVE_GE_READS","checked",1);
#endif
    const auto reference=render(false,1,false);
    for(const auto& image:{render(true,1,false),render(true,4,false),render(false,1,true),render(true,4,true)})require(image==reference);
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS","direct");
#else
    setenv("PSP_NATIVE_GE_READS","direct",1);
#endif
    require(render(true,4,true)==reference);
    std::cout<<"PASS: GE eDRAM clear/depth, HLE and checked/direct/threaded equivalence\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
