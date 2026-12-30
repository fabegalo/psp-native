#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <source_location>
#include <stdexcept>

void require(bool value,const std::source_location at=std::source_location::current()){
    if(!value)throw std::runtime_error("GE eDRAM regression at line "+std::to_string(at.line()));
}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
std::vector<std::uint8_t> render(bool direct,unsigned lanes,bool threaded){
    bool rejected=false;
    try{pspnative::bounded_texel(std::bit_cast<float>(0x7fc00000u),64,false);}
    catch(const psprecomp::Error&){rejected=true;}
    require(rejected);
    for(float sign:{-1.0f,1.0f}){
        const float coordinate=sign*1048641.25f;
        const auto wrapped=pspnative::bounded_texel(coordinate,64,false);
        require(pspnative::bilinear_split(wrapped)==pspnative::bilinear_split(sign*1.25f));
        const auto edge=pspnative::bilinear_split(pspnative::bounded_texel(coordinate,64,true)).first;
        require(sign<0?edge+1<0:edge>=64);
    }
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
    constexpr unsigned context=0x08904000;
    memory.store32(context+40,0xdeadbeef);
    require(call(0x438A385A,{context+1})==0x80000103);
    require(call(0x438A385A,{context})==0);
    require(memory.load32(context+40)==0xdeadbeef&&memory.load32(context+0x50)==0x10000000);
    memory.store32(context+0x50,0x10080000);
    require(call(0x0BF608FB,{context})==0&&call(0xDC93CFEF,{0x10})==0x80000);
    memory.store32(context+0x50,0x10000000);
    require(call(0x0BF608FB,{context})==0&&call(0xDC93CFEF,{0x10})==0);
    command(0xf6,0xff);command(0xf7,0xff);command(0xf0,0x123456);command(0xf8,0x78);
    command(15,0);command(12,0);memory.dcache_range(list,cursor-list,true,false);
    const auto no_handler=call(0xAB49E76A,{list,0,0,0});
    require(no_handler<0x80000000);ge.pump();ge.drain();
    require(ge.completed_lists==1&&ge.commands==6&&call(0x03444EB4,{no_handler,1})==0);
    require(memory.device_load16(0x04000000)==31);
    require(call(0xDC93CFEF,{0xf0})==0x123456&&call(0xDC93CFEF,{0xf8})==0x78);
    cursor=list;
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
        // A full 64x64 sprite has enough work for a parallel batch. Check the
        // physical depth result and forbid parallel work on aliased color rows.
        for(unsigned i=0;i<2;++i){
            memory.store16(vertices+i*12+4,i*64);memory.store16(vertices+i*12+6,i*64);
            memory.store16(vertices+i*12+8,0x5555);
        }
        command(0x16,63|(63<<10));command(0xd5,63|(63<<10));
        auto before=ge.parallel_jobs;
        command(1,vertices&0xffffff);command(4,(6<<16)|2);submit();
        require((ge.parallel_jobs>before)==(direct&&lanes>1));
        require(memory.device_load16(0x04000000+mapped)==0x5555);
        before=ge.parallel_jobs;
        command(0x9c,depth^(width?(width<<3)|64:0x600));
        command(1,vertices&0xffffff);command(4,(6<<16)|2);submit();
        require(ge.parallel_jobs==before);
        // Clear strips use their own depth enable even with the normal test off.
        for(unsigned i=0;i<4;++i){
            memory.store16(vertices+i*6,(i/2)*64);memory.store16(vertices+i*6+2,(i%2)*64);
            memory.store16(vertices+i*6+4,0x4567);
        }
        command(0x23,0);command(0x1e,1);command(0x12,0x800100);command(0xd3,0x501);
        command(1,vertices&0xffffff);command(4,(4<<16)|4);submit();
        require(ge.parallel_jobs==before);
        // Only the widest translation maps depth back into this color buffer.
        command(0x9c,0x10000);
        command(1,vertices&0xffffff);command(4,(4<<16)|4);submit();
        require((ge.parallel_jobs>before)==(direct&&lanes>1&&width!=0x1000));
        before=ge.parallel_jobs;
        command(0x9c,0);
        for(unsigned pass=0;pass<4;++pass){command(1,vertices&0xffffff);command(4,(4<<16)|4);}
        submit();
        require((ge.parallel_jobs>before)==(direct&&lanes>1));
        require(memory.device_load16(0x04000000+mapped)==0x4567);
        // A clear sprite queues its rows on the lanes like any draw instead of draining them first, and stays on
        // this thread when its color rows alias its depth rows.
        for(unsigned i=0;i<2;++i){memory.store16(vertices+i*12+4,i*64);memory.store16(vertices+i*12+6,i*64);memory.store16(vertices+i*12+8,0x2468);}
        command(0x1e,0);command(0x12,0x80011c);command(0xd3,0x401);
        before=ge.parallel_jobs;
        command(1,vertices&0xffffff);command(4,(6<<16)|2);submit();
        require((ge.parallel_jobs>before)==(direct&&lanes>1));
        require(memory.device_load16(0x04000000+mapped)==0x2468);
        before=ge.parallel_jobs;
        command(0x9c,depth^(width?(width<<3)|64:0x600));
        for(unsigned i=0;i<2;++i)memory.store16(vertices+i*12+8,0x1357);
        command(1,vertices&0xffffff);command(4,(6<<16)|2);submit();
        require(ge.parallel_jobs==before&&memory.device_load16(0x04000000+mapped)==0x1357);
        command(0x9c,0);
        command(0xd3,0);command(0x1e,0);command(0x16,63|(7<<10));command(0xd5,63|(7<<10));submit();
    }
    // A through-mode strip clears RGB and depth, preserving destination stencil.
    for(unsigned i=0;i<4;++i){
        memory.store16(vertices+i*6,2+(i/2)*6);memory.store16(vertices+i*6+2,1+(i%2)*4);
        memory.store16(vertices+i*6+4,0x4321);
    }
    const auto pixel=2*64+4;
    memory.device_store32(0x04000000+4*pixel,0xaa000000);
    command(1,vertices&0xffffff);command(0x12,0x800100);command(0x55,0x123456);
    command(0x1d,1);command(0x1e,1);command(0x22,1);command(0xdb,0);
    command(0xd3,0x501);command(4,(4<<16)|4);command(0xd3,0);submit();
    require(memory.device_load32(0x04000000+4*pixel)==0xaa123456);
    require(memory.device_load16(0x04600000+depth+2*pixel)==0x4321);
    // Zero-area textured primitives consume vertices but perform no UV lookup.
    for(unsigned i=0;i<3;++i){
        const auto p=vertices+16*i;
        memory.store32(p,0x7fc00000);memory.store32(p+4,0);
        memory.store32(p+8,0x00020004);memory.store32(p+12,0);
    }
    memory.dcache_range(vertices,48,true,false);
    command(1,vertices&0xffffff);command(0x12,0x800103);command(0x1d,0);
    command(0xa0,0);command(0xa8,0x040040);command(0xb8,0x0606);command(0xc3,3);
    command(4,(3<<16)|3);submit();
    require(memory.device_load32(0x04000000+4*pixel)==0xaa123456);
    // Overlapping shaded strips blend in order with depth and stencil writes.
    constexpr unsigned image_base=0x08902000;
    for(unsigned i=0;i<4096;++i)memory.device_store32(image_base+i*4,0x80000000u+i*4111u);
    for(unsigned i=0;i<4;++i){
        const unsigned p=vertices+16*i,x=i/2*64,y=i%2*64;
        memory.store32(p,x|(y<<16));memory.store32(p+4,0xa0a06040u+i*0x10101);
        memory.store32(p+8,x|(y<<16));memory.store32(p+12,0x2222);
    }
    memory.dcache_range(vertices,64,true,false);
    command(0x16,63|(63<<10));command(0xd5,63|(63<<10));command(0x12,0x80011e);
    command(0xa0,image_base&0xffffff);command(0xa8,0x080040);command(0xc6,0x101);
    command(0xc9,0x10100);command(0x50,1);command(0x22,0);command(0x21,1);command(0xdf,0x32);
    command(0x23,1);command(0xde,5);command(0xe7,0);command(0x24,1);command(0xdc,0xff5501);command(0xdd,0x20000);
    for(unsigned pass=0;pass<4;++pass){command(1,vertices&0xffffff);command(4,(4<<16)|4);}
    submit();
    require((memory.device_load32(0x04000000+4*pixel)>>24)==0x55);
#ifdef PSP_NATIVE_VULKAN
    if(const char* v=std::getenv("PSP_NATIVE_VULKAN");v&&std::string_view(v)=="1")require(ge.vulkan_batches()>=6);
#endif
    for(unsigned op=0;op<=5;++op){
        command(0xdc,0xff5404);command(0xdd,0);command(0xdf,(op<<8)|0x72);
        for(unsigned pass=0;pass<4;++pass){command(1,vertices&0xffffff);command(4,(4<<16)|4);}
        submit();
    }
#ifdef PSP_NATIVE_VULKAN
    if(const char* v=std::getenv("PSP_NATIVE_VULKAN");v&&std::string_view(v)=="1")require(ge.vulkan_batches()>=12);
#endif
    // Exercise DECAL, BLEND and ADD in batches large enough to reach the GPU.
    // With max level zero, all four mip modes collapse to their texel filter.
    for(unsigned mode:{4u,5u,6u,7u}){
        auto sample=[&](unsigned min){
            command(0xc6,min|((mode&1)<<8));command(0x21,0);command(0x24,0);command(0x23,0);
            command(1,vertices&0xffffff);command(4,(4<<16)|4);submit();
            return memory.device_load32(0x04000000+4*pixel);
        };
        const auto plain=sample(mode&1);
        require(sample(mode)==plain);
    }
    command(0xc6,0x101);
    command(0xca,0x7139b4);command(0x21,0);command(0x24,0);command(0x23,0);
    for(unsigned function:{1u,2u,4u})for(unsigned flags:{0u,0x100u,0x10000u,0x10100u}){
        command(0xc9,function|flags);
        for(unsigned pass=0;pass<4;++pass){command(1,vertices&0xffffff);command(4,(4<<16)|4);}
        submit();
    }
#ifdef PSP_NATIVE_VULKAN
    if(const char* v=std::getenv("PSP_NATIVE_VULKAN");v&&std::string_view(v)=="1")require(ge.vulkan_batches()>=24);
#endif
    // A flat cubic surface with uniformly spaced control points covers
    // the same rectangle at each subdivision level.
    for(unsigned i=0;i<16;++i){
        const auto p=vertices+20*i;
        memory.store32(p,0);memory.store32(p+4,0);
        memory.store32(p+8,std::bit_cast<unsigned>(float(i%4)*8));
        memory.store32(p+12,std::bit_cast<unsigned>(float(i/4)*8));
        memory.store32(p+16,0);
    }
    memory.dcache_range(vertices,320,true,false);
    command(0x12,0x800183);command(0x1e,0);command(0x55,0x654321);command(0x58,0xff);
    command(0x1d,0);command(0x22,0);command(0x37,0);
    for(unsigned div:{0u,1u,4u}){  // zero draws as one
        const auto before=ge.triangles;
        command(0x36,div|(div<<8));command(1,vertices&0xffffff);command(5,0x404);submit();
        require(ge.triangles==before+2*std::max(1u,div*div));
        require((memory.device_load32(0x04000000+4*(12*64+12))&0xffffff)==0x654321);
    }
    // A 4x4 spline whose u/v edges are both open (repeated end knots) is the
    // same cubic as the Bezier patch; an indexed control grid reads identically.
    const auto patch_indices=vertices+320;
    for(unsigned i=0;i<16;++i)memory.store16(patch_indices+2*i,std::uint16_t(i));
    memory.dcache_range(patch_indices,32,true,false);
    for(const bool indexed:{false,true}){
        const auto before=ge.triangles;const unsigned color=indexed?0x123456:0x0a0b0c;
        command(0x55,color);command(0x12,indexed?0x801183:0x800183);
        command(0x36,0x202);command(1,vertices&0xffffff);command(2,patch_indices&0xffffff);
        command(6,0x404|(3u<<16)|(3u<<18));submit();
        require(ge.triangles==before+8);
        for(const unsigned at:{0u,23u*64+23,12u*64+20})require((memory.device_load32(0x04000000+4*at)&0xffffff)==color);
        require((memory.device_load32(0x04000000+4*(25*64+25))&0xffffff)!=color);
    }
    command(0x12,0x800183);command(0x55,0x654321);
    // A stalled list must not prevent the controller register from changing.
    call(0xAB49E76A,{list,list,UINT32_MAX,0});require(call(0xB77905EA,{0x800})==0x1000);
    return memory.vram_bytes();
}
// edram_offset, which the fragment stage uses for depth through a translated mirror, against device reads: every
// halfword of all four mirrors at every translation width, cached and uncached.
void translation(){
    psprecomp::Runtime runtime;auto& memory=runtime.memory();
    auto* edram=memory.raw_pointer(0x44000000u,0x200000u);
    require(edram&&edram==memory.vram_bytes().data());
    std::uint64_t state=0x0edba5eull;
    for(unsigned i=0;i<0x200000;++i){state=state*6364136223846793005ull+1442695040888963407ull;edram[i]=std::uint8_t(state>>56);}
    for(unsigned width:{0u,0x200u,0x400u,0x800u,0x1000u}){
        memory.set_vram_translation_width(width);
        for(unsigned mirror=0;mirror<4;++mirror)for(unsigned offset=0;offset<0x200000;offset+=2){
            const unsigned address=0x04000000u|(mirror<<21)|offset;
            const auto physical=pspnative::edram_offset(address,width);
            require(physical<0x200000&&pspnative::edram_offset(address|0x40000000u,width)==physical);
            std::uint16_t half;std::memcpy(&half,edram+physical,2);
            require(memory.device_load16(address)==half);
        }
    }
}
int main(int argc,char** argv){try{
    translation();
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
#ifdef PSP_NATIVE_VULKAN
    if(argc>1&&std::string_view(argv[1])=="--vulkan"){
#ifdef _WIN32
        _putenv_s("PSP_NATIVE_VULKAN","1");
#else
        setenv("PSP_NATIVE_VULKAN","1",1);
#endif
        require(render(true,4,true)==reference);
    }
#endif
    std::cout<<"PASS: GE eDRAM translation, clear/depth, HLE and checked/direct/threaded equivalence\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
