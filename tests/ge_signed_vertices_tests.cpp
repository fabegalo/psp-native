#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <array>
#include <bit>
#include <iostream>
#include <stdexcept>

void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
struct Image {std::vector<std::uint8_t> vram;std::uint64_t pixels;};
Image draw(unsigned kind,bool direct,unsigned lanes,bool through=false,unsigned near_case=0,unsigned sprite=0){
    psprecomp::Runtime runtime;auto elf=psprecomp::Elf32Image::from_bytes(fixture_elf());elf.load_into(runtime.memory());
    runtime.register_function(0x08804000,&entry,"entry");auto& memory=runtime.memory();memory.enable_data_cache();
    pspnative::Kernel kernel(runtime,elf,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,direct,lanes);
    constexpr unsigned list=0x08900000,vertices=0x08901000;unsigned cursor=list;
    auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto fp=[&](unsigned op,float value){command(op,std::bit_cast<unsigned>(value)>>8);};
    command(0x10,0x080000);command(1,vertices&0xffffff);command(0x12,(kind<<7)|0x1c|(through?0x800000:0));
    command(0x15,0);command(0x16,255|(127<<10));command(0xd4,0);command(0xd5,255|(127<<10));
    command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0x1c,1);command(0xd6,0);command(0xd7,65535);
    const float affine[]={1,0,0,0,1,0,0,0,1,0,0,0};
    command(0x3a,0);for(float value:affine)fp(0x3b,value);command(0x3c,0);for(float value:affine)fp(0x3d,value);
    command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i%5==0?1.0f:0.0f);
    fp(0x42,128);fp(0x43,64);fp(0x44,4);fp(0x45,128);fp(0x46,64);fp(0x47,100);
    const unsigned stride=kind==3?16:kind==2?12:8,bytes=kind==3?4:kind;
    for(unsigned i=0;i<4;++i){
        memory.store32(vertices+i*stride,0xffabcdef);
        float z=through?65534.0f:-0.5f;if(near_case)z=(near_case==3||i<near_case)?-2.0f:0.0f;
        const float xyz[]={through?(i&1?240.0f:-16.0f):(i&1?0.75f:-0.75f),through?(i&2?112.0f:-16.0f):(i&2?0.75f:-0.75f),z};
        for(unsigned axis=0;axis<3;++axis){const auto address=vertices+i*stride+4+axis*bytes;
            if(kind==3)memory.store32(address,std::bit_cast<unsigned>(xyz[axis]));
            else if(kind==2)memory.store16(address,static_cast<std::uint16_t>(static_cast<int>(xyz[axis]*(through?1:32768))));
            else memory.store8(address,static_cast<std::uint8_t>(static_cast<int>(xyz[axis]*128)));
        }
    }
    if(sprite){
        // Two opposite corners, in either order, with the state that culls one facing: a sprite has none.
        const unsigned from=vertices+(sprite==1?0:3*stride),to=vertices+(sprite==1?3*stride:0);
        std::array<unsigned,8> pair{};
        for(unsigned at=0;at<stride;at+=4){pair[at/4]=memory.load32(from+at);pair[4+at/4]=memory.load32(to+at);}
        for(unsigned at=0;at<stride;at+=4){memory.store32(vertices+at,pair[at/4]);memory.store32(vertices+stride+at,pair[4+at/4]);}
        command(0x1d,1);command(0x9b,sprite&1);
    }
    command(4,sprite?(6<<16)|2:(4<<16)|(near_case?3:4));command(15,0);command(12,0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,64,true,false);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);ge.pump();return {memory.vram_bytes(),ge.colored_pixels};
}
int main(){try{
    const auto reference=draw(3,false,1);if(reference.pixels!=18432)throw std::runtime_error("Unexpected reference coverage");
    for(bool direct:{false,true})for(unsigned lanes:{1u,4u})for(unsigned kind:{1u,2u}){
        const auto result=draw(kind,direct,lanes);
        if(result.vram!=reference.vram||result.pixels!=reference.pixels)
            throw std::runtime_error("Signed GE vertex format "+std::to_string(kind)+" changed the image: pixels="+std::to_string(result.pixels));
    }
    for(bool direct:{false,true})for(unsigned lanes:{1u,4u})for(unsigned sprite:{1u,2u}){
        const auto result=draw(3,direct,lanes,false,0,sprite);
        if(result.vram!=reference.vram||result.pixels!=reference.pixels)
            throw std::runtime_error("A transformed sprite differs from its rectangle: pixels="+std::to_string(result.pixels));
    }
    const auto through=draw(3,false,1,true);const auto short_through=draw(2,true,4,true);
    if(through.pixels!=26880||through.vram!=short_through.vram)throw std::runtime_error("Through X/Y signedness or unsigned Z changed");
    const unsigned clipped_pixels[]={6912,2304,0};
    for(unsigned near_case=1;near_case<=3;++near_case){
        const auto clipped=draw(3,false,1,false,near_case);
        if(clipped.pixels!=clipped_pixels[near_case-1])throw std::runtime_error("Near clipping coverage changed: "+std::to_string(clipped.pixels));
        for(bool direct:{false,true})for(unsigned lanes:{1u,4u})if(draw(3,direct,lanes,false,near_case).vram!=clipped.vram)
            throw std::runtime_error("Near-clipped image differs between raster paths");
    }
    std::cout<<"Negative 8/16-bit XYZ match float geometry and transformed sprites byte-for-byte in serial/parallel; through X/Y remain signed and Z unsigned\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
