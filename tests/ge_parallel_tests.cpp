#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <atomic>
#include <iostream>
#include <bit>
#include <source_location>
#include <stdexcept>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <thread>

void require(bool value,const std::source_location where=std::source_location::current()){if(!value)throw std::runtime_error("GE state/VRAM regression at line "+std::to_string(where.line()));}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
struct RenderResult {std::vector<std::uint8_t> vram,ram;std::array<std::uint64_t,8> counts;};
// threaded runs the same lists on the GE thread; drain() waits for it where the synchronous GE pumps.
RenderResult render(bool direct_memory,unsigned raster_threads,bool threaded=false){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();memory.enable_data_cache();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,direct_memory,raster_threads,threaded);
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;runtime.invoke_import("sceGe_user",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
    constexpr unsigned list=0x08900000,vertices=0x08901000,color=0xff332211;
    unsigned cursor=list;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    command(0x10,0x080000);command(1,vertices&0xffffff);command(0x12,0x80011c);
    command(0x15,0);command(0x16,1|(1<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,1|(1<<10));command(0xd3,0x301);command(4,(6<<16)|2);command(0xd3,0);command(15,0);command(12,0);
    for(unsigned i=0;i<2;++i){memory.store32(vertices+i*12,color);memory.store16(vertices+i*12+4,i*2);memory.store16(vertices+i*12+6,i*2);memory.store16(vertices+i*12+8,0xffff);}
    require(memory.load32(0x04000000)==0);
    const auto id=call(0xAB49E76A,{list,list|0x40000000,UINT32_MAX,0});ge.drain();require(call(0x03444EB4,{id,1})==3&&ge.commands==0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,24,true,false);
    require(call(0xE0D68148,{id,0})==0);ge.drain();require(call(0x03444EB4,{id,1})==0&&ge.clears==1);
    require(memory.device_load32(0x04000000)==color&&memory.device_load32(0x04000000+512*4+4)==color&&memory.device_load32(0x04000000+8)==0);
    require(memory.load32(0x04000000)==0);memory.cache_operation(0x19,0x04000000);require(memory.load32(0x04000000)==color);
    require(pspnative::rgba_from_pixel(12,0)==0xff000063&&pspnative::rgba_from_pixel(0xffff,2)==0xffffffff);
    constexpr unsigned texture=0x08902000;
    const unsigned colors[4]={0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
    for(unsigned i=0;i<4;++i)memory.store32(texture+4*i,colors[i]);
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,i*2);memory.store16(vertices+16*i+2,i*2);memory.store32(vertices+16*i+4,0xffffffff);memory.store16(vertices+16*i+8,i*2);memory.store16(vertices+16*i+10,i*2);memory.store16(vertices+16*i+12,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011e);command(0x1e,1);command(0xa0,texture&0xffffff);command(0xa8,0x080002);command(0xb8,0x0101);command(0xc3,3);command(0xc6,0);command(0xc7,0);command(0xc9,0x100);command(4,(6<<16)|2);command(15,0);command(12,0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,32,true,false);memory.dcache_range(texture,16,true,false);
    call(0xAB49E76A,{list,0,UINT32_MAX,0});ge.drain();
    require(memory.device_load32(0x04000000)==colors[0]&&memory.device_load32(0x04000004)==colors[1]&&memory.device_load32(0x04000000+512*4)==colors[2]&&memory.device_load32(0x04000000+512*4+4)==colors[3]);
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,1);memory.store16(vertices+16*i+2,1);}
    cursor=list;command(1,vertices&0xffffff);command(0xc6,0x101);command(4,(6<<16)|2);command(15,0);command(12,0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,32,true,false);call(0xAB49E76A,{list,0,UINT32_MAX,0});ge.drain();
    require(memory.device_load32(0x04000000)==0xff7f7f7f&&ge.colored_pixels==8);
    cursor=list;
    auto fp=[&](unsigned op,float value){command(op,std::bit_cast<unsigned>(value)>>8);};
    const float affine[12]={1,0,0,0,1,0,0,0,1,0,0,0};
    command(0x3a,0);for(float v:affine)fp(0x3b,v);command(0x3c,0);for(float v:affine)fp(0x3d,v);
    command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i%5==0?1.0f:0.0f);
    fp(0x42,1);fp(0x43,1);fp(0x44,1);fp(0x45,1);fp(0x46,1);fp(0x47,100);command(0x4c,0);command(0x4d,0);
    command(0x1e,0);command(0x12,0x19c);command(0x9e,0x010000);command(0x9f,512);command(0xd6,0);command(0xd7,65535);
    command(0x22,1);command(0xdb,0xff0406);command(0x23,1);command(0xde,7);command(0x24,1);command(0xdc,0xff5a01);command(0xdd,0x020000);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*16,0xff0000ff);memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*16+12,0);}
    command(1,vertices&0xffffff);command(4,(4<<16)|4);command(15,0);command(12,0);
    auto submit=[&]{memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,64,true,false);call(0xAB49E76A,{list,0,UINT32_MAX,0});ge.drain();};
    submit();require(ge.triangles==2&&ge.culled_triangles==0&&ge.colored_pixels==12);
    require(memory.device_load32(0x04000000)==0x5a0000ff&&memory.device_load32(0x04000000+512*4+4)==0x5a0000ff&&memory.device_load16(0x04610000)==100);
    const auto pixels_before_cull=ge.pixels;
    cursor=list;command(1,vertices&0xffffff);command(0x1d,1);command(0x9b,1);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.pixels==pixels_before_cull+4&&ge.culled_triangles==0);
    cursor=list;command(1,vertices&0xffffff);command(0x9b,0);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.pixels==pixels_before_cull+4&&ge.culled_triangles==2);
    cursor=list;command(0x1d,0);command(15,0);command(12,0);submit();
    cursor=list;command(1,vertices&0xffffff);command(0x22,0);command(0xdc,0xff0000);command(0xdd,1);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0x000000ff&&memory.device_load16(0x04610000)==100);
    cursor=list;command(1,vertices&0xffffff);command(0xdc,0xff3301);command(0xdd,0x000200);command(0xde,4);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0x330000ff&&memory.device_load16(0x04610000)==100);
    // LESS tests the masked reference (2) against the stored stencil (3).
    cursor=list;command(1,vertices&0xffffff);command(0xdc,0x0ff204);command(0xdd,0x000200);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0xf20000ff);
    for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)memory.device_store32(0x04000000+(y*512+x)*4,0x44ff0000);
    for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16,0x800000ff);
    cursor=list;command(1,vertices&0xffffff);command(0x23,0);command(0x24,0);command(0x21,1);command(0xdf,0x32);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0x447f0080);
    // Both half-intensity terms truncate before addition. Inverse double
    // alpha at 128 contributes -1 instead of saturating to zero.
    for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16,0x80000001);
    memory.device_store32(0x04000000,0x44000001);
    for(unsigned mode:{0x32u,0x72u}){
        if(mode==0x72)for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16,0x800000ff);
        cursor=list;command(1,vertices&0xffffff);command(0xdf,mode);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
        require(memory.device_load32(0x04000000)==(mode==0x32?0x44000000:0x4400007f));
    }
    constexpr unsigned clut=0x08903000;
    memory.zero(texture,128);memory.store8(texture,0x21);memory.store8(texture+16,0x43);
    for(unsigned i=0;i<4;++i)memory.store32(clut+4*(i+1),colors[i]);
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,i*2);memory.store16(vertices+16*i+2,i*2);memory.store32(vertices+16*i+4,0xffffffff);memory.store16(vertices+16*i+8,i*2);memory.store16(vertices+16*i+10,i*2);memory.store16(vertices+16*i+12,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011e);command(0x21,0);command(0x1e,1);command(0xa8,0x080020);command(0xb8,0x0305);command(0xb0,clut&0xffffff);command(0xb1,0x080000);command(0xc5,0xff03);command(0xc4,2);command(0xc2,1);command(0xc3,4);command(0xc6,0);command(4,(6<<16)|2);command(15,0);command(12,0);
    memory.dcache_range(texture,128,true,false);memory.dcache_range(clut,64,true,false);submit();
    require(memory.device_load32(0x04000000)==0x440000ff&&memory.device_load32(0x04000004)==0x4400ff00&&memory.device_load32(0x04000000+512*4)==0x44ff0000&&memory.device_load32(0x04000000+512*4+4)==0x44ffffff);
    memory.store32(clut+4,0xffabcdef);memory.dcache_range(clut,64,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0xc4,2);command(4,(6<<16)|2);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xabcdef);
    memory.store32(clut+4,colors[0]);memory.dcache_range(clut,64,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0xc4,2);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    for(unsigned i=0;i<4;++i)memory.store32(texture+4*i,colors[i]);memory.dcache_range(texture,16,true,false);
    for(unsigned i=0;i<2;++i){memory.store32(vertices+12*i,0xffffffff);memory.store16(vertices+12*i+4,i*2);memory.store16(vertices+12*i+6,i*2);memory.store16(vertices+12*i+8,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011c);command(0xa8,0x080002);command(0xb8,0x0101);command(0xc2,0);command(0xc3,3);command(0xc6,0x101);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0x447f7f7f);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*16,0xff0000ff);memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?2.0f:-2.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*16+12,0);}
    for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)memory.device_store32(0x04000000+(y*512+x)*4,0);
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x19c);command(0x1e,0);fp(0x42,0.25f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require(memory.device_load32(0x04000000)==0x000000ff&&memory.device_load32(0x04000004)==0&&memory.device_load32(0x04000000+512*4)==0x000000ff);
    // A NaN strip endpoint invalidates only its own triangle. Keep the next
    // quad, including when the GE transforms multiple queued draws together.
    const unsigned strip=vertices+512;
    memory.zero(strip,100);
    for(unsigned axis=0;axis<3;++axis)memory.store32(strip+8+axis*4,0x7fc00000);
    for(unsigned i=0;i<4;++i){
        memory.store32(strip+20*(i+1)+8,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));
        memory.store32(strip+20*(i+1)+12,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));
    }
    memory.dcache_range(strip,100,true,false);
    const auto before_strip=ge.fragment_inputs;
    cursor=list;command(0x12,0x183);command(0x55,0x00ff00);fp(0x42,1);
    for(unsigned i=0;i<4;++i){command(1,strip&0xffffff);command(4,(4<<16)|5);}
    command(0x12,0x19c);fp(0x42,0.25f);command(15,0);command(12,0);submit();
    require(ge.fragment_inputs==before_strip+16);
    for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)
        require((memory.device_load32(0x04000000+(y*512+x)*4)&0xffffff)==0x00ff00);
    const auto fragments_before_cull=ge.fragment_inputs;
    for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?3.0f:2.0f));
    cursor=list;command(1,vertices&0xffffff);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.fragment_inputs==fragments_before_cull);
    for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?2.0f:-2.0f));
    cursor=list;command(1,vertices&0xffffff);fp(0x45,4096);command(0x4c,65520);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.fragment_inputs==fragments_before_cull);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*28,0xffffffff);memory.store32(vertices+i*28+4,0);memory.store32(vertices+i*28+8,0);memory.store32(vertices+i*28+12,std::bit_cast<unsigned>(1.0f));memory.store32(vertices+i*28+16,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*28+20,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*28+24,0);}
    memory.dcache_range(vertices,112,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x1fc);fp(0x42,1);fp(0x45,1);command(0x4c,0);command(0x17,1);command(0x18,1);command(0x53,0);command(0x54,0);command(0x55,0);command(0x56,0xffffff);command(0x57,0);command(0x58,255);command(0x5c,0);command(0x5d,255);command(0x5f,0);fp(0x63,0);fp(0x64,0);fp(0x65,1);command(0x8f,0);command(0x90,0x0000ff);command(0x91,0);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require((memory.device_load32(0x04000000)&0xffffff)==0xff);
    cursor=list;command(1,vertices&0xffffff);command(0x51,1);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0);
    cursor=list;command(1,vertices&0xffffff);command(0x51,0);command(0x5f,0x100);fp(0x7b,2);fp(0x7c,0);fp(0x7d,0);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==74);
    cursor=list;command(1,vertices&0xffffff);command(0x5f,0x200);fp(0x6f,0);fp(0x70,0);fp(0x71,1);fp(0x87,0);fp(0x8b,0.75f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0);
    cursor=list;command(1,vertices&0xffffff);fp(0x8b,0.5f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==74);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*28+8,std::bit_cast<unsigned>(3.0f));memory.store32(vertices+i*28+12,std::bit_cast<unsigned>(4.0f));}memory.dcache_range(vertices,112,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x5f,1);command(0x56,0);command(0x57,0xffffff);command(0x90,0);command(0x91,0x00ff00);command(0x5e,1);fp(0x5b,4);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0x005900);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*28+4,std::bit_cast<unsigned>(1.0f));memory.store32(vertices+i*28+8,0);memory.store32(vertices+i*28+12,std::bit_cast<unsigned>(1.0f));}memory.dcache_range(vertices,112,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x5f,0);command(0x5e,0);command(0x56,0xffffff);command(0x57,0);command(0x90,0x0000ff);fp(0x63,1);fp(0x65,0);fp(0x42,0.5f);command(0x3a,0);for(unsigned i=0;i<12;++i)fp(0x3b,i==0?2.0f:affine[i]);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==228);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*16,0xffffffff);memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*16+12,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x19c);fp(0x42,1);command(0x3a,0);for(float v:affine)fp(0x3b,v);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==181);
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*24,std::bit_cast<unsigned>(0.75f));memory.store32(vertices+i*24+4,std::bit_cast<unsigned>(0.75f));memory.store32(vertices+i*24+8,0xffffffff);memory.store32(vertices+i*24+12,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*24+16,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*24+20,0);}memory.dcache_range(vertices,96,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x19f);command(0x17,0);command(0x1e,1);command(0x23,0);command(0x24,0);command(0xc0,0x101);command(0xc6,0);command(0xc9,3);fp(0x48,100);fp(0x49,100);fp(0x4a,100);fp(0x4b,100);command(0x40,0);for(unsigned i=0;i<12;++i)fp(0x41,i==0||i==4?1.0f:i==11?2.0f:0.0f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xff);
    cursor=list;command(1,vertices&0xffffff);command(0x40,11);fp(0x41,1);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xffffff);
    cursor=list;command(1,vertices&0xffffff);command(0x40,11);fp(0x41,-1);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xffffff);
    cursor=list;command(1,vertices&0xffffff);command(0xc0,1);command(0x40,0);for(unsigned i=0;i<12;++i)fp(0x41,i==0||i==4||i==9||i==10?0.5f:i==11?1.0f:0.0f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xff&&(memory.device_load32(0x04000004)&0xffffff)==0xff00);
    cursor=list;command(1,vertices&0xffffff);command(0xc0,0x201);command(0x40,0);for(unsigned i=0;i<12;++i)fp(0x41,i==0||i==11?1.0f:0.0f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xff00);
    cursor=list;command(1,vertices&0xffffff);command(0xc0,0x301);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xff);
    // Carried normal points towards +X. Select opposite axes with lighting off.
    for(auto axes:{0x100u,0x001u}){
        cursor=list;command(1,vertices&0xffffff);command(0xc0,2);command(0xc1,axes);
        command(0x60,0);fp(0x66,-1);fp(0x67,0);fp(0x68,0);
        command(4,(4<<16)|4);command(15,0);command(12,0);submit();
        require((memory.device_load32(0x04000000)&0xffffff)==(axes==0x100?0xff00:0xff0000));
    }
    constexpr unsigned indices=0x08904000;const unsigned order[8]={3,2,1,0,0,1,2,3};
    for(unsigned i=0;i<8;++i)memory.store8(indices+i,order[i]);memory.dcache_range(indices,8,true,false);
    const auto indexed_before=ge.fragment_inputs;
    cursor=list;command(1,vertices&0xffffff);command(2,indices&0xffffff);command(0x12,0x99f);command(0x1e,0);command(4,(4<<16)|4);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.fragment_inputs==indexed_before+8);
    for(unsigned i=0;i<8;++i)memory.store16(indices+2*i,order[i]);memory.dcache_range(indices,16,true,false);
    cursor=list;command(2,indices&0xffffff);command(0x12,0x119f);command(4,(4<<16)|4);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(ge.fragment_inputs==indexed_before+16);
    auto clear_pixels=[&]{for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)memory.device_store32(0x04000000+(y*512+x)*4,0);};
    for(unsigned kind=1;kind<=3;++kind){
        const unsigned weight_bytes=kind==3?16:kind*4,stride=weight_bytes+28;
        for(unsigned i=0;i<4;++i){memory.zero(vertices+i*stride,stride);if(kind==1)memory.store8(vertices+i*stride,64);else if(kind==2)memory.store16(vertices+i*stride,16384);else memory.store32(vertices+i*stride,std::bit_cast<unsigned>(0.5f));const auto p=vertices+i*stride+weight_bytes;memory.store32(p,0xffffffff);memory.store32(p+12,std::bit_cast<unsigned>(1.0f));memory.store32(p+16,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(p+20,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));}
        memory.dcache_range(vertices,4*stride,true,false);clear_pixels();
        cursor=list;command(1,vertices&0xffffff);command(0x12,0xc1fc|(kind<<9));command(0x2a,0);for(unsigned bone=0;bone<4;++bone)for(float v:affine)fp(0x2b,v);command(0x17,1);command(0x18,1);command(0x5f,0);fp(0x63,0);fp(0x64,0);fp(0x65,1);command(0x56,0xffffff);command(0x90,0x0000ff);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
        require((memory.device_load32(0x04000000)&0xffffff)==0xff&&memory.device_load32(0x04000004)==0&&memory.device_load32(0x04000000+512*4)==0);
    }
    clear_pixels();cursor=list;command(1,vertices&0xffffff);command(0x2a,9);fp(0x2b,2);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require(memory.device_load32(0x04000000)==0&&(memory.device_load32(0x04000004)&0xffffff)==0xff);
    cursor=list;command(0x14,0);command(0x10,0);command(10,0x5000);command(8,0x80);
    cursor=0x08905000;command(0x13,0);command(0x10,0x080000);command(10,0x905100);command(0x56,0xb);command(0x10,0x010000);command(11,0);
    cursor=0x08905100;command(0x13,0x1000);command(0x10,0);command(10,0);command(0x55,0xa);command(11,0);
    cursor=0x09900080;command(0x57,0xc);command(15,0);command(12,0);
    memory.dcache_range(list,16,true,false);memory.dcache_range(0x08905000,24,true,false);memory.dcache_range(0x08905100,20,true,false);memory.dcache_range(0x09900080,12,true,false);
    const auto nested=call(0xAB49E76A,{list|0x40000000,0,UINT32_MAX,0});ge.drain();require(call(0x03444EB4,{nested,1})==0&&call(0xDC93CFEF,{0x55})==0xa&&call(0xDC93CFEF,{0x56})==0xb&&call(0xDC93CFEF,{0x57})==0xc);
    // Fog clamps at vertices, interpolates in screen space, and preserves alpha.
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*16,0x810000ff);memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*16+12,0);}
    cursor=list;command(0x10,0x080000);command(1,vertices&0xffffff);command(0x12,0x19c);command(0x17,0);command(0x1e,0);command(0x1d,0);command(0x21,0);command(0x22,1);command(0xdb,0xff8102);command(0x23,0);command(0x24,0);command(0x1f,1);command(0xcf,0xff0000);fp(0xcd,0.5f);fp(0xce,1);command(0x3a,0);for(float v:affine)fp(0x3b,v);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    require((memory.device_load32(0x04000000)&0xffffff)==0x7f0080);
    for(float end:{-1.0f,2.0f}){cursor=list;command(1,vertices&0xffffff);fp(0xcd,end);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==(end<0?0xff0000u:0xffu));}
    for(unsigned i=0;i<4;++i)memory.store32(vertices+i*16+12,std::bit_cast<unsigned>(i&1?0.75f:-0.75f));
    cursor=list;command(1,vertices&0xffffff);fp(0xcd,0.5f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xc0003f&&(memory.device_load32(0x04000004)&0xffffff)==0x4000bf);
    // Through mode ignores fog even when enabled in persistent state.
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(i&1?2.0f:0.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(i&2?2.0f:0.0f));}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80019c);command(4,(4<<16)|4);command(15,0);command(12,0);submit();require((memory.device_load32(0x04000000)&0xffffff)==0xff);
    constexpr unsigned protected_target=0x08908000;
    // Feedback must read previous pixel writes through the live physical view.
    for(unsigned i=0;i<4;++i)memory.device_store32(0x04000000+i*4,colors[i]);
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,i*3);memory.store16(vertices+16*i+2,i);memory.store32(vertices+16*i+4,0xffffffff);memory.store16(vertices+16*i+8,1+i*3);memory.store16(vertices+16*i+10,i);memory.store16(vertices+16*i+12,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011e);command(0x15,0);command(0x16,3);command(0xd4,0);command(0xd5,3);command(0x22,0);command(0x23,0);command(0x24,0);command(0x21,0);command(0x1e,1);command(0xa0,0);command(0xa8,0x040200);command(0xb8,2);command(0xc2,0);command(0xc3,3);command(0xc6,0);command(0xc9,3);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    for(unsigned i=0;i<4;++i)require((memory.device_load32(0x04000000+i*4)&0xffffff)==0xff);
    // Large independent triangles and an alpha-blended sprite exercise row workers.
    for(unsigned i=0;i<4;++i){memory.store32(vertices+i*24,std::bit_cast<unsigned>(i&1?2.0f:0.0f));memory.store32(vertices+i*24+4,std::bit_cast<unsigned>(i&2?2.0f:0.0f));memory.store32(vertices+i*24+8,0x807fffff);memory.store32(vertices+i*24+12,std::bit_cast<unsigned>(i&1?1.0f:-1.0f));memory.store32(vertices+i*24+16,std::bit_cast<unsigned>(i&2?1.0f:-1.0f));memory.store32(vertices+i*24+20,std::bit_cast<unsigned>(i&1?0.5f:-0.5f));}
    memory.dcache_range(vertices,96,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x19f);command(0x15,0);command(0x16,127|(127<<10));command(0xd4,0);command(0xd5,127|(127<<10));command(0x9c,0);command(0x9d,512);command(0x9e,0x100000);command(0x9f,512);command(0xd2,3);command(0xd3,0);command(0x17,0);command(0x1c,1);command(0x1d,0);command(0x50,1);command(0x22,1);command(0xdb,0xff4006);command(0x23,1);command(0xde,1);command(0x24,1);command(0xdc,0xff4a01);command(0xdd,0x020000);command(0x21,1);command(0xdf,0x32);command(0x1e,1);command(0xc0,0);fp(0x48,1);fp(0x49,1);fp(0x4a,0);fp(0x4b,0);command(0xa0,texture&0xffffff);command(0xa8,0x080002);command(0xb8,0x0101);command(0xc2,0);command(0xc3,3);command(0xc6,0x101);command(0xc9,0x100);fp(0x42,64);fp(0x43,64);fp(0x45,64);fp(0x46,64);command(4,(4<<16)|4);command(15,0);command(12,0);submit();
    // Perspective minification/magnification must select the same image as its uniform filter.
    const std::vector<std::uint8_t> blank(memory.vram_size());
    for(unsigned i=0;i<4;++i)memory.store32(texture+i*4,colors[i]);memory.dcache_range(texture,16,true,false);
    for(bool minifying:{false,true}){
        std::array<std::vector<std::uint8_t>,4> images;
        for(unsigned variant=0;variant<4;++variant){
            memory.device_copy_in(0x04000000,blank);
            for(unsigned i=0;i<4;++i){memory.store32(vertices+i*24,std::bit_cast<unsigned>(i&1?(minifying?137.0f:2.0f):0.0f));memory.store32(vertices+i*24+4,std::bit_cast<unsigned>(i&2?(minifying?137.0f:2.0f):0.0f));}
            memory.dcache_range(vertices,96,true,false);
            cursor=list;fp(0x42,40);fp(0x43,40);command(1,vertices&0xffffff);command(0x21,0);command(0x22,0);command(0x23,0);command(0x24,0);command(0xc9,3);command(0xc6,(variant&1)|((variant&2)<<7));command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i%5==0?1.0f:i==11?0.5f:0.0f);command(4,(4<<16)|4);command(15,0);command(12,0);submit();images[variant]=memory.vram_bytes();
        }
        require(images[0]!=images[3]);require(images[1]==images[minifying?3:0]&&images[2]==images[minifying?0:3]);
    }
    cursor=list;fp(0x42,64);fp(0x43,64);command(0x21,1);command(0x22,1);command(0x23,1);command(0x24,1);command(0xc9,0x100);command(0xc6,0x101);command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i%5==0?1.0f:0.0f);command(15,0);command(12,0);submit();
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,i*2);memory.store16(vertices+16*i+2,i*2);memory.store32(vertices+16*i+4,0x80335577);memory.store16(vertices+16*i+8,i*128);memory.store16(vertices+16*i+10,i*128);memory.store16(vertices+16*i+12,50);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011e);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    if(direct_memory&&raster_threads>1)require(ge.parallel_jobs>=2&&ge.raster_lanes()==raster_threads);
    // Overlapping triangles within one command retain blend/stencil order in every lane.
    for(unsigned i=0;i<6;++i){const unsigned corner=i%3;memory.store32(vertices+i*16,i<3?0x800000ff:0x8000ff00);memory.store32(vertices+i*16+4,std::bit_cast<unsigned>(corner==0?-1.0f:corner==1?1.0f:0.0f));memory.store32(vertices+i*16+8,std::bit_cast<unsigned>(corner==2?1.0f:-1.0f));memory.store32(vertices+i*16+12,0);}
    memory.dcache_range(vertices,96,true,false);
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x19c);command(0x1e,0);command(4,(3<<16)|6);command(15,0);command(12,0);submit();
    // Vertical framebuffer feedback must retain sequential row order, even for large draws.
    for(unsigned y=0;y<129;++y)for(unsigned x=0;x<128;++x)memory.device_store32(0x04000000+(y*512+x)*4,y?0xff00ff00:0xff0000ff);
    for(unsigned i=0;i<2;++i){memory.store16(vertices+16*i,i*128);memory.store16(vertices+16*i+2,i*128);memory.store32(vertices+16*i+4,0xffffffff);memory.store16(vertices+16*i+8,i*128);memory.store16(vertices+16*i+10,1+i*128);memory.store16(vertices+16*i+12,0);}
    const auto before_feedback=ge.parallel_jobs;
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011e);command(0x1e,1);command(0x16,127|(128<<10));command(0xd5,127|(128<<10));command(0x22,0);command(0x23,0);command(0x24,0);command(0x21,0);command(0xa0,0);command(0xa8,0x040200);command(0xb8,0x709);command(0xc6,0);command(0xc9,3);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    require(ge.parallel_jobs==before_feedback);
    for(unsigned y=0;y<129;++y)for(unsigned x=0;x<128;++x)require((memory.device_load32(0x04000000+(y*512+x)*4)&0xffffff)==0xff);
    constexpr unsigned ram_framebuffer=0x08910000;
    require(memory.load32(ram_framebuffer)==0);
    for(unsigned i=0;i<2;++i){memory.store32(vertices+i*12,0xff335577);memory.store16(vertices+i*12+4,i*2);memory.store16(vertices+i*12+6,i*2);memory.store16(vertices+i*12+8,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011c);command(0x9c,ram_framebuffer&0xffffff);command(0x9d,0x080200);command(0xd3,0x101);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    require(memory.device_load32(ram_framebuffer)==0x335577&&memory.load32(ram_framebuffer)==0);
    memory.cache_operation(0x19,ram_framebuffer);require(memory.load32(ram_framebuffer)==0x335577);
    memory.device_store32(protected_target,0x12345678);memory.protect_executable(protected_target,64);
    for(unsigned i=0;i<2;++i){memory.store32(vertices+i*12,0xffffffff);memory.store16(vertices+i*12+4,i*2);memory.store16(vertices+i*12+6,i*2);memory.store16(vertices+i*12+8,0);}
    cursor=list;command(1,vertices&0xffffff);command(0x12,0x80011c);command(0x9c,protected_target&0xffffff);command(0x9d,0x080200);command(0xd3,0x101);command(4,(6<<16)|2);command(15,0);command(12,0);
    bool write_rejected=false;try{submit();}catch(const psprecomp::Error& error){write_rejected=std::string(error.what()).find("Unprepared executable write")!=std::string::npos;}require(write_rejected&&memory.device_load32(protected_target)==0x12345678);
    return {memory.vram_bytes(),memory.bytes(),{ge.fragment_inputs,ge.colored_inputs,ge.pixels,ge.colored_pixels,ge.commands,ge.draws,ge.triangles,ge.completed_lists}};
}
// Batched draws: textures and vertices written earlier in the batch, and a texture an earlier draw still reads, keep serial results.
// A FINISH callback queued by the GE thread enters on the machine thread at its next pump, with the FINISH value.
void finish_callback(bool threaded){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");runtime.register_function(0x08804100,&entry,"finish");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,4,threaded);
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;runtime.invoke_import("sceGe_user",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
    constexpr unsigned list=0x08900000,callback=0x08902000;
    for(unsigned i=0;i<4;++i)memory.store32(callback+4*i,i==2?0x08804100:i==3?0x77:0);
    memory.store32(list,(15u<<24)|0x1234);memory.store32(list+4,12u<<24);
    const auto id=call(0xA4FC06A4,{callback});auto entered=[&]{return runtime.cpu().pc==0x08804100;};
    const auto queued=call(0xAB49E76A,{list,list+4,id,0});ge.drain();require(call(0x03444EB4,{queued,1})==3&&call(0xB287BD61,{1})==3&&!entered());
    require(call(0xE0D68148,{queued,list+8})==0);ge.drain();
    require(entered()&&runtime.cpu().gpr[4]==0x1234&&runtime.cpu().gpr[5]==0x77);
    require(call(0x03444EB4,{queued,1})==0&&call(0xB287BD61,{1})==0&&ge.completed_lists==1);
}
// The guest prepares its next frame while a published list still draws, and may write over commands that list calls
// near its end (LEGO Batman's camera matrix): the list keeps the ones published with it. Commands behind a stall
// address are read once the stall moves.
void published_commands(){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,1);
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;runtime.invoke_import("sceGe_user",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
    constexpr unsigned list=0x08900000,subroutine=0x08980000,ambient=0x5c;
    auto publish=[&](unsigned value){memory.store32(subroutine,(ambient<<24)|value);memory.store32(subroutine+4,11u<<24);};
    unsigned cursor=list;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|value);cursor+=4;};
    // The synchronous GE returns to the guest after 4096 commands, with the call still ahead.
    command(0x10,0x080000);for(unsigned i=0;i<6000;++i)command(0,0);
    command(10,subroutine&0xffffff);const auto stall=cursor;command(10,subroutine&0xffffff);command(15,0);command(12,0);
    publish(0x111111);const auto id=call(0xAB49E76A,{list,stall,UINT32_MAX,0});ge.pump();
    require(ge.commands>=4096&&ge.commands<6000);publish(0x222222);ge.pump();
    require(call(0x03444EB4,{id,1})==3&&call(0xDC93CFEF,{ambient})==0x111111);
    publish(0x333333);require(call(0xE0D68148,{id,0})==0);ge.pump();
    require(call(0x03444EB4,{id,1})==0&&call(0xDC93CFEF,{ambient})==0x333333);
}
// Passes that sample their own target buffer's memory (a 512x512 texture over the 512-wide framebuffer they draw
// into): one reading rows it does not write runs on the lanes; one reading the rows it writes stays serial. In the
// same rows, a pass beside its source's columns runs on the lanes; one whose source columns meet its own stays serial.
std::vector<std::uint8_t> sampled_rows(unsigned lanes,std::uint64_t& parallel,std::uint64_t& feedback,bool threaded=false){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
    constexpr unsigned list=0x08900000,vertices=0x08901000,vram=0x04000000,row=512*4;
    for(unsigned y=0;y<272;++y)for(unsigned x=0;x<512;++x)memory.device_store32(vram+y*row+x*4,0xff000000u|((y*7)<<16)|((x*3)<<8)|((x^y)&255));
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    // Two through-mode triangles over [x0,x1)x[y0,y1) whose texel coordinates run over [u0,u1]x[v0,v1].
    auto quad=[&](unsigned x0,unsigned y0,unsigned x1,unsigned y1,unsigned u0,unsigned v0,unsigned u1,unsigned v1){
        command(1,vertex&0xffffff);
        for(const auto& [x,y,u,v]:{std::array{x0,y0,u0,v0},std::array{x1,y0,u1,v0},std::array{x0,y1,u0,v1},std::array{x1,y0,u1,v0},std::array{x1,y1,u1,v1},std::array{x0,y1,u0,v1}}){
            memory.store16(vertex,u);memory.store16(vertex+2,v);memory.store32(vertex+4,0xffc0e0ff);memory.store16(vertex+8,x);memory.store16(vertex+10,y);memory.store16(vertex+12,0);vertex+=16;
        }
        command(4,(3<<16)|6);
    };
    command(0x10,0x080000);command(0x12,0x80011e);command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x1e,1);command(0xa0,0);command(0xa8,0x040200);command(0xb8,0x0909);command(0xc3,3);command(0xc6,0x101);command(0xc9,0);command(0x21,1);command(0xdf,0x32);
    command(0xc7,0x101);quad(0,128,256,192,256,0,511,61);           // clamped rows 0-61 into rows 128-191
    command(0xc7,0);quad(256,128,512,192,0,8,255,60);                // wrapped coordinates that stay inside rows 8-60
    command(0xc7,0x101);quad(300,200,400,240,300,190,400,236);        // feedback: rows 190-236 into rows 200-239
    command(0xa0,384*4);command(0xb8,0x0707);quad(0,0,128,64,0,0,127,63);       // columns 384-511 into columns 0-127
    command(0xa0,100*4);command(0xb8,0x0706);quad(120,64,184,96,0,64,63,95);    // feedback: columns 100-163 into 120-183
    command(15,0);command(12,0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,vertex-vertices,true,false);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());if(threaded)ge.drain();else while(ge.busy())ge.pump();
    parallel=ge.parallel_pixels;feedback=ge.pixels-ge.parallel_pixels;
    const auto& bytes=memory.vram_bytes();return {bytes.begin(),bytes.begin()+272*row};
}
// Mipmapped passes: one view spans the levels (here VRAM rows 200-247), so trilinear minification elsewhere runs on
// the lanes, while a pass drawing over its smallest level stays serial.
std::vector<std::uint8_t> mipmapped(unsigned lanes,std::uint64_t& parallel,std::uint64_t& feedback,bool threaded=false){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
    constexpr unsigned list=0x08900000,vertices=0x08901000,vram=0x04000000,row=512*4,level0=vram+232*row,level1=level0+64*64*4,level2=vram+200*row+256*4;
    for(unsigned y=0;y<272;++y)for(unsigned x=0;x<512;++x)memory.device_store32(vram+y*row+x*4,0xff000000u|((x^y)*0x010203u&0xffffff));
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x)memory.device_store32(level0+(y*64+x)*4,0xff000000u|((x*4)<<16)|((y*4)<<8));
    for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x)memory.device_store32(level1+(y*32+x)*4,0xff0000ffu|((x*8)<<8));
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto quad=[&](unsigned x0,unsigned y0,unsigned x1,unsigned y1,unsigned u1,unsigned v1){
        command(1,vertex&0xffffff);
        for(const auto& [x,y,u,v]:{std::array{x0,y0,0u,0u},std::array{x1,y0,u1,0u},std::array{x0,y1,0u,v1},std::array{x1,y0,u1,0u},std::array{x1,y1,u1,v1},std::array{x0,y1,0u,v1}}){
            memory.store16(vertex,u);memory.store16(vertex+2,v);memory.store32(vertex+4,0xffffffff);memory.store16(vertex+8,x);memory.store16(vertex+10,y);memory.store16(vertex+12,0);vertex+=16;
        }
        command(4,(3<<16)|6);
    };
    command(0x10,0x080000);command(0x12,0x80011e);command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x1e,1);command(0xc3,3);command(0xc7,0);command(0xc9,0x103);command(0xc2,2<<16);command(0xc6,0x107);command(0xc8,0);
    command(0xa0,level0&0xffffff);command(0xa8,0x040040);command(0xb8,0x0606);command(0xa1,level1&0xffffff);command(0xa9,0x040020);command(0xb9,0x0505);
    command(0xa2,level2&0xffffff);command(0xaa,0x040200);command(0xba,0x0404);
    quad(0,0,40,40,64,64);quad(64,0,88,24,64,64);quad(128,0,176,48,192,192);  // steps 1.6, 2.7 and 4 texels per pixel
    quad(240,192,300,240,64,64);  // feedback: draws over level 2
    command(15,0);command(12,0);
    memory.dcache_range(list,cursor-list,true,false);memory.dcache_range(vertices,vertex-vertices,true,false);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());if(threaded)ge.drain();else while(ge.busy())ge.pump();
    parallel=ge.parallel_pixels;feedback=ge.pixels-ge.parallel_pixels;
    const auto& bytes=memory.vram_bytes();return {bytes.begin(),bytes.begin()+272*row};
}
std::vector<std::uint8_t> batch_hazards(unsigned lanes,std::uint64_t& parallel,bool threaded=false){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
    constexpr unsigned list=0x08900000,vertices=0x08901000,vram=0x04000000,row=512*4;
    for(unsigned y=0;y<272;++y)for(unsigned x=0;x<64;++x)memory.device_store32(vram+y*row+x*4,0xff000000|(y<<8)|x);
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto sprite=[&](unsigned x0,unsigned y0,unsigned x1,unsigned y1,unsigned color,unsigned uv){
        command(1,vertex&0xffffff);
        for(const auto& [x,y,u]:{std::array{x0,y0,0u},std::array{x1,y1,uv}}){memory.store16(vertex,u);memory.store16(vertex+2,u);memory.store32(vertex+4,color);memory.store16(vertex+8,x);memory.store16(vertex+10,y);memory.store16(vertex+12,0);vertex+=16;}
        command(4,(6<<16)|2);
    };
    command(0x10,0x080000);command(0x12,0x80011e);command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0xa8,0x040200);command(0xb8,0x0606);command(0xc3,3);command(0xc6,0);command(0xc7,0);command(0xc9,0x100);
    command(0x1e,0);sprite(500,270,502,272,0xff123456,0);sprite(500,270,502,272,0xff123456,0);  // the first-rectangle log flushes until a pixel lands
    sprite(0,200,64,264,0xff0055aa,0);                              // A writes rows 200-263
    command(0x1e,1);command(0xa0,0x064000);sprite(0,0,64,64,0xffffffff,64);  // B samples A's rows
    command(0xa0,0);sprite(100,200,164,264,0xffffffff,64);          // C samples B's rows 0-63, which D then overwrites
    command(0x1e,0);sprite(0,0,64,64,0xff33cc11,0);
    sprite(0,100,8,102,0x00300010,0);                               // F's pixels (alpha is kept stencil) are G's vertices: (16,-208)-(-208,16)
    command(0x10,0x040000);command(0x12,0x800100);command(1,100*row);command(0x55,0xff);command(0x58,0xff);command(4,(6<<16)|2);
    // Indexed sprites queued across CLUT reloads and a palette format change keep the colors decoded for them.
    constexpr unsigned indexed=0x08902000,clut_a=0x08903000,clut_b=0x08903040;
    for(unsigned i=0;i<256;++i)memory.store8(indexed+i,1);
    memory.store32(clut_a+4,0xff0000ff);memory.store32(clut_b,0x12345678);memory.store32(clut_b+4,0xff00ff00);
    command(0x10,0x080000);command(0x12,0x80011e);command(0x1e,1);command(0xa0,indexed&0xffffff);command(0xa8,0x080010);command(0xb8,0x0404);command(0xc3,5);command(0xc5,0xff03);
    command(0xb0,clut_a&0xffffff);command(0xb1,0x080000);command(0xc4,1);sprite(200,0,264,64,0xffffffff,16);
    command(0xb0,clut_b&0xffffff);command(0xc4,1);sprite(300,0,364,64,0xffffffff,16);
    command(0xc5,0xff00);sprite(400,0,464,64,0xffffffff,16);
    command(15,0);command(12,0);
    auto submit=[&]{auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
        runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());if(threaded)ge.drain();else ge.pump();};
    submit();
    // H opens a pump, so the lanes start it at once; I fetches its vertices from H's pixels: (32,64)-(64,32).
    cursor=list;command(0x10,0x080000);command(0x12,0x80011e);command(0x1e,0);sprite(300,100,364,164,0x00400020,0);
    command(0x10,0x040000);command(0x12,0x800100);command(1,100*row+300*4);command(4,(6<<16)|2);command(15,0);command(12,0);submit();
    require(memory.device_load32(vram+40*row+40*4)==0xff0000ff&&memory.device_load32(vram+100*row+300*4)==0x00400020);
    // J opens a pump too; a triangle run reads J's last row, which the lanes write last, as int8 positions: (64,80)-(0,64)-(96,0).
    cursor=list;command(0x10,0x080000);command(0x12,0x80011e);sprite(64,70,512,200,0x00605040,0);
    command(0x10,0x040000);command(0x12,0x800080);command(1,199*row+300*4);command(0x55,0x00ff00);command(4,(3<<16)|3);command(15,0);command(12,0);submit();
    require(memory.device_load32(vram+48*row+53*4)==0xff00ff00);
    parallel=ge.parallel_jobs;std::vector<std::uint8_t> image_bytes(0x200000);memory.device_copy_out(vram,image_bytes);
    require(memory.device_load32(vram+200*row+100*4)==0x000055aa&&memory.device_load32(vram+20*row+20*4)==0xff33cc11&&memory.device_load32(vram)==0xff0000ff&&memory.device_load32(vram+16*row+16*4)==0xff33cc11&&memory.device_load32(vram+100*row)==0xff300010);
    // Without a stencil test the 8888 alpha (stencil) bits keep the cleared destination's zero.
    require(memory.device_load32(vram+63*row+200*4)==0x000000ff&&memory.device_load32(vram+300*4)==0x0000ff00&&memory.device_load32(vram+20*row+463*4)==(pspnative::rgba_from_pixel(0x1234,0)&0xffffff));
    return image_bytes;
}
// A GE transfer lands queued rows first only when it meets them: an earlier sprite keeps the texture the transfer
// then replaces, a deferred triangle keeps the vertices it overwrites, and a disjoint copy leaves the batch queued.
// Direct reads leave deferred triangles their live vertices; checked reads give them a device copy taken at their place.
// A last transfer writes the list's next commands.
std::vector<std::uint8_t> transfer_hazards(unsigned lanes,const char* reads="direct",bool threaded=false){
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS",reads);
#else
    setenv("PSP_NATIVE_GE_READS",reads,1);
#endif
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS","");
#else
    unsetenv("PSP_NATIVE_GE_READS");
#endif
    constexpr unsigned list=0x08900000,vertices=0x08901000,triangle=0x08901800,replacement=0x08A00000,zeros=0x08A10000,vram=0x04000000,row=512*4;
    constexpr unsigned moved=0x08A20000,placed=0x08A30000;  // a triangle a transfer moves into place before a draw reads it
    constexpr unsigned old_texel=0xff102030,new_texel=0xff405060;
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){memory.device_store32(vram+(300+y)*row+x*4,old_texel);memory.device_store32(replacement+(y*64+x)*4,new_texel);}
    const unsigned corners[3][2]{{300,100},{364,100},{300,164}};
    for(unsigned i=0;i<3;++i){memory.device_store32(triangle+i*12,0xff445566);memory.device_store16(triangle+i*12+4,corners[i][0]);memory.device_store16(triangle+i*12+6,corners[i][1]);memory.device_store16(triangle+i*12+8,0);memory.device_store16(triangle+i*12+10,0);}
    for(unsigned i=0;i<64;++i){memory.device_store32(zeros+i*4,0);memory.device_store32(placed+i*4,0);}
    const unsigned moved_corners[3][2]{{400,0},{464,0},{400,64}};
    for(unsigned i=0;i<3;++i){memory.device_store32(moved+i*12,0xff778899);memory.device_store16(moved+i*12+4,moved_corners[i][0]);memory.device_store16(moved+i*12+6,moved_corners[i][1]);memory.device_store16(moved+i*12+8,0);memory.device_store16(moved+i*12+10,0);}
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto sprite=[&](unsigned x0,unsigned y0,unsigned x1,unsigned y1,unsigned uv){
        command(0x10,0x080000);command(0x12,0x80011e);command(1,vertex&0xffffff);
        for(const auto& [x,y,u]:{std::array{x0,y0,0u},std::array{x1,y1,uv}}){memory.device_store16(vertex,u);memory.device_store16(vertex+2,u);memory.device_store32(vertex+4,0xffffffff);memory.device_store16(vertex+8,x);memory.device_store16(vertex+10,y);memory.device_store16(vertex+12,0);vertex+=16;}
        command(4,(6<<16)|2);
    };
    // A 32-bit copy of width x height texels from (address, stride) to (address, stride).
    auto copy=[&](unsigned from,unsigned from_stride,unsigned to,unsigned to_stride,unsigned width,unsigned height){
        command(0xb2,from&0xfffff0);command(0xb3,((from>>8)&0xff0000)|from_stride);command(0xb4,to&0xfffff0);command(0xb5,((to>>8)&0xff0000)|to_stride);
        command(0xeb,0);command(0xec,0);command(0xee,(width-1)|((height-1)<<10));command(0xea,1);
    };
    command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0xa0,(300*row)&0xffffff);command(0xa8,0x040200);command(0xb8,0x0606);command(0xc3,3);command(0xc6,0);command(0xc7,0);command(0xc9,0x100);command(0x1e,1);
    sprite(0,0,64,64,64);                                       // samples the old texture
    copy(replacement,64,vram+300*row,512,64,64);                // replaces it: the sprite lands first
    sprite(100,0,164,64,64);                                    // samples the new texture
    copy(replacement,64,vram+400*row,512,64,64);                // meets nothing queued
    command(0x1e,0);command(0x12,0x80011c);command(1,triangle&0xffffff);command(4,(3<<16)|3);  // deferred with direct reads
    copy(zeros,64,triangle,64,9,1);                             // overwrites its three vertices
    copy(moved,64,placed,64,9,1);command(1,placed&0xffffff);command(4,(3<<16)|3);  // a draw whose vertices a transfer just wrote
    // A transfer writes the list's next two commands (NOPs until then): a vertex address and a triangle the GE must read
    // as written, also when checked reads copied the commands ahead before the transfer.
    constexpr unsigned patch=0x08A40000,drawn=0x08A50000;
    const unsigned drawn_corners[3][2]{{200,150},{264,150},{200,214}};
    for(unsigned i=0;i<3;++i){memory.device_store32(drawn+i*12,0xff13579b);memory.device_store16(drawn+i*12+4,drawn_corners[i][0]);memory.device_store16(drawn+i*12+6,drawn_corners[i][1]);memory.device_store16(drawn+i*12+8,0);memory.device_store16(drawn+i*12+10,0);}
    memory.device_store32(patch,(1u<<24)|(drawn&0xffffff));memory.device_store32(patch+4,(4u<<24)|(3<<16)|3);
    while(cursor&15)command(0,0);
    copy(patch,64,cursor+32,64,2,1);command(0,0);command(0,0);
    // Commands in VRAM: a draw, then a transfer, writes the next two of the same 128-byte block. The draw is a 2x1
    // through-mode rectangle in the 8888 framebuffer the commands lie in, colored as a vertex address (its alpha bits,
    // the command's opcode, need a clear that writes stencil).
    constexpr unsigned in_vram=vram+0x100000,painted=0x08A60000,late=0x08A60100;
    for(unsigned i=0;i<3;++i){memory.device_store32(late+i*12,0xffabcdef);memory.device_store16(late+i*12+4,drawn_corners[i][0]);memory.device_store16(late+i*12+6,drawn_corners[i][1]+80);memory.device_store16(late+i*12+8,0);memory.device_store16(late+i*12+10,0);}
    for(unsigned i=0;i<2;++i){memory.device_store32(painted+i*12,(1u<<24)|(late&0xffffff));memory.device_store16(painted+i*12+4,16+i);memory.device_store16(painted+i*12+6,i);memory.device_store16(painted+i*12+8,0);memory.device_store16(painted+i*12+10,0);}
    std::vector<unsigned> block;auto stored=[&](unsigned op,unsigned value){block.push_back((op<<24)|(value&0xffffff));};
    stored(0x10,0x080000);stored(0x9c,in_vram&0xffffff);stored(0x9d,512);stored(0xd3,0x301);stored(1,painted&0xffffff);stored(4,(6<<16)|2);stored(0xd3,0);stored(0x9c,0);
    while(block.size()<18)stored(0,0);          // the rectangle paints word 16
    stored(4,(3<<16)|3);                        // draws the vertices whose address it painted
    stored(0xb2,patch&0xfffff0);stored(0xb3,((patch>>8)&0xff0000)|64);stored(0xb4,in_vram&0xfffff0);stored(0xb5,((in_vram>>8)&0xff0000)|64);
    stored(0xeb,0);stored(0xec,28);stored(0xee,1);stored(0xea,1);
    while(block.size()<30)stored(0,0);          // the transfer writes words 28 and 29
    stored(11,0);
    for(unsigned i=0;i<block.size();++i)memory.device_store32(in_vram+i*4,block[i]);
    command(0x10,0x040000);command(10,in_vram&0xffffff);
    command(15,0);command(12,0);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    memory.dcache_range(list,cursor-list,true,false);runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());if(threaded)ge.drain();else ge.pump();
    // Without a stencil test the 8888 alpha (stencil) bits keep the cleared destination's zero.
    require(memory.device_load32(vram+20*row+20*4)==(old_texel&0xffffff)&&memory.device_load32(vram+20*row+120*4)==(new_texel&0xffffff));
    require(memory.device_load32(vram+410*row+10*4)==new_texel&&memory.device_load32(vram+110*row+310*4)==0x445566&&(lanes==1||ge.deferred_draws==5));
    require(memory.device_load32(vram+10*row+410*4)==0x778899&&memory.device_load32(vram+170*row+210*4)==0x13579b);
    require(memory.device_load32(vram+250*row+210*4)==0xabcdef&&memory.device_load32(in_vram+28*4)==((1u<<24)|(drawn&0xffffff)));
    std::vector<std::uint8_t> image_bytes(0x200000);memory.device_copy_out(vram,image_bytes);return image_bytes;
}
// One list over twice the GE thread's 4096-command pacing budget: thousands of overlapping blended sprites and
// deferred triangles, whose order decides every pixel, rendered on the lanes across several paced groups. The list
// also alternates two framebuffers and samples lower rows of the current one while drawing above them, where the
// lanes start.
std::vector<std::uint8_t> paced_list(unsigned lanes,bool threaded,std::uint64_t& groups,const char* reads="direct"){
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS",reads);
#else
    setenv("PSP_NATIVE_GE_READS",reads,1);
#endif
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS","");
#else
    unsetenv("PSP_NATIVE_GE_READS");
#endif
    constexpr unsigned list=0x08900000,vertices=0x08A00000,vram=0x04000000,row=512*4,draws=4500;
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x10,0x080000);command(0x12,0x80011c);command(0x21,1);command(0xdf,0x32);  // source alpha, one minus source alpha, add
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x)memory.device_store32(vram+0x110000+y*row+x*4,0x80000000u|((x*4)<<16)|((y*4)<<8)|((x^y)*4));
    for(unsigned i=0;i<draws;++i){
        const unsigned hash=(i+1)*0x9e3779b9u,color=0x80000000u|(hash&0xffffff),x=(hash>>8)%96,y=(hash>>16)%200;
        const bool sprite=i%2;const unsigned count=sprite?2:3;
        const unsigned corners[3][2]{{x,y},{x+(sprite?33u:40u),y+(sprite?17u:3u)},{x+5,y+37}};
        if(i%300==0)command(0x9c,(i/300)%2?0x88000:0);
        // Textured sprites keep their columns in the batch arena; one follows every framebuffer switch.
        if(i%25==0||i%500==250){  // a fixed patterned texture, or the current framebuffer's 64x64 texels at row 160
            command(0xa0,i%500==250?((i/300)%2?0x88000:0)+160*row:0x110000);command(0xa8,0x040200);command(0xb8,0x0606);command(0xc3,3);command(0xc6,0);command(0xc7,0);command(0xc9,0x100);
            command(0x1e,1);command(0x12,0x80011e);command(1,vertex&0xffffff);
            const unsigned sx=i%500==250?200:x,sy=i%500==250?0:y;
            for(const auto& [vx,vy,uv]:{std::array{sx,sy,0u},std::array{sx+64,sy+64,64u}}){memory.device_store16(vertex,uv);memory.device_store16(vertex+2,uv);memory.device_store32(vertex+4,0xffffffff);memory.device_store16(vertex+8,vx);memory.device_store16(vertex+10,vy);memory.device_store16(vertex+12,0);vertex+=16;}
            command(4,(6<<16)|2);command(0x1e,0);command(0x12,0x80011c);
        }
        command(1,vertex&0xffffff);
        for(unsigned k=0;k<count;++k){memory.device_store32(vertex,color);memory.device_store16(vertex+4,corners[k][0]);memory.device_store16(vertex+6,corners[k][1]);memory.device_store16(vertex+8,0);memory.device_store16(vertex+10,0);vertex+=12;}
        command(4,((sprite?6u:3u)<<16)|count);
    }
    command(15,0);command(12,0);require((cursor-list)/4>2*4096);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    memory.dcache_range(list,cursor-list,true,false);runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());
    // A list reports done only after every pixel it wrote has landed: the image read when its status turns 0 is final.
    std::vector<std::uint8_t> at_done;
    if(threaded){
        const auto id=cpu.gpr[2];
        auto status=[&]{auto& c=runtime.cpu();c.pc=0x08804000;c.gpr[31]=0x08804010;c.gpr[4]=id;c.gpr[5]=1;runtime.invoke_import("sceGe_user",0x03444EB4,c);require(!runtime.stopped());return c.gpr[2];};
        while(status()!=0)std::this_thread::yield();
        at_done.resize(0x88000+row*272);memory.device_copy_out(vram,at_done);ge.drain();
    }else for(unsigned pump=0;pump<8;++pump)ge.pump();
    require(ge.completed_lists==1&&ge.draws==draws+draws/25&&(lanes==1||ge.deferred_draws==draws/2));groups=ge.parallel_jobs;
    std::vector<std::uint8_t> image_bytes(0x88000+row*272);memory.device_copy_out(vram,image_bytes);
    require(std::any_of(image_bytes.begin(),image_bytes.end(),[](std::uint8_t b){return b!=0;})&&(!threaded||at_done==image_bytes));return image_bytes;
}
// Indexed sprites queued behind long blended work, each after its own CLUT reload and followed by a transfer: every
// sprite keeps the colors decoded for it, as serial rendering shows.
std::vector<std::uint8_t> palette_versions(unsigned lanes,bool threaded){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,lanes,threaded);
    constexpr unsigned list=0x08900000,vertices=0x08A00000,indexed=0x08B00000,cluts=0x08B10000,scratch=0x08B20000,vram=0x04000000,row=512*4;
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto sprite=[&](unsigned x0,unsigned y0,unsigned x1,unsigned y1,unsigned color,unsigned uv){
        command(1,vertex&0xffffff);
        for(const auto& [x,y,u]:{std::array{x0,y0,0u},std::array{x1,y1,uv}}){memory.device_store16(vertex,u);memory.device_store16(vertex+2,u);memory.device_store32(vertex+4,color);memory.device_store16(vertex+8,x);memory.device_store16(vertex+10,y);memory.device_store16(vertex+12,0);vertex+=16;}
        command(4,(6<<16)|2);
    };
    auto close=[&]{command(0xb2,scratch&0xfffff0);command(0xb3,((scratch>>8)&0xff0000)|64);command(0xb4,(scratch+256)&0xfffff0);command(0xb5,(((scratch+256)>>8)&0xff0000)|64);
        command(0xeb,0);command(0xec,0);command(0xee,0);command(0xea,1);};
    for(unsigned i=0;i<256;++i)memory.device_store8(indexed+i,1);
    for(unsigned k=0;k<16;++k){memory.device_store32(cluts+k*32,0);memory.device_store32(cluts+k*32+4,0xff000000u|(k*0x0f0d0b+0x102030));}
    command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x10,0x080000);command(0x12,0x80011e);command(0x1e,0);command(0x21,1);command(0xdf,0x32);
    for(unsigned i=0;i<400;++i)sprite(0,0,480,272,0x80000000u|(i*0x030507u&0xffffff),0);  // a long first item
    close();command(0x21,0);
    command(0x1e,1);command(0xa0,indexed&0xffffff);command(0xa8,((indexed>>8)&0xff0000)|16);command(0xb8,0x0404);command(0xc3,5);command(0xc5,0xff03);command(0xc6,0);command(0xc7,0);command(0xc9,0x100);
    for(unsigned k=0;k<16;++k){command(0xb0,(cluts+k*32)&0xffffff);command(0xb1,((cluts>>8)&0xff0000));command(0xc4,1);sprite(k*30,100,k*30+24,140,0xffffffff,16);close();}
    command(15,0);command(12,0);memory.dcache_range(list,cursor-list,true,false);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());if(threaded)ge.drain();else for(unsigned pump=0;pump<8;++pump)ge.pump();
    for(unsigned k=0;k<16;++k)require(memory.device_load32(vram+120*row+(k*30+10)*4)==((k*0x0f0d0b+0x102030)&0xffffff));
    std::vector<std::uint8_t> image_bytes(0x88000);memory.device_copy_out(vram,image_bytes);return image_bytes;
}
// Shutdown with work in flight: a GE destroyed while a long list runs on its thread leaves nothing running, and a new
// GE on the same console renders its own list from a clean state.
void abandoned_work(){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
    auto& memory=runtime.memory();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
    constexpr unsigned list=0x08900000,second=0x08980000,vertices=0x08A00000,vram=0x04000000,row=512*4;
    unsigned cursor=list,vertex=vertices;auto command=[&](unsigned op,unsigned value){memory.store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x10,0x080000);command(0x12,0x80011c);command(0x21,1);command(0xdf,0x32);
    for(unsigned i=0;i<20000;++i){
        command(1,vertex&0xffffff);
        for(unsigned k=0;k<2;++k){memory.device_store32(vertex,0x80000000u|(i*0x10203u&0xffffff));memory.device_store16(vertex+4,k*480);memory.device_store16(vertex+6,k*272);memory.device_store16(vertex+8,0);memory.device_store16(vertex+10,0);vertex+=12;}
        command(4,(6<<16)|2);
        if(i%64==63){command(0xb2,0);command(0xb3,512);command(0xb4,0x110000);command(0xb5,512);command(0xeb,0);command(0xec,0);command(0xee,63|(63<<10));command(0xea,1);}
    }
    command(15,0);command(12,0);memory.dcache_range(list,cursor-list,true,false);
    auto enqueue=[&](unsigned address){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=address;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
        runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);require(!runtime.stopped());return cpu.gpr[2];};
    {pspnative::GeServices ge(kernel,true,4,true);enqueue(list);}  // destroyed while the list runs
    std::vector<std::uint8_t> before(0x200000),after(0x200000);memory.device_copy_out(vram,before);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));memory.device_copy_out(vram,after);require(before==after);
    cursor=second;command(0x15,0);command(0x16,511|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,511|(271<<10));
    command(0x10,0x080000);command(0x12,0x80011c);command(0x21,0);command(1,vertex&0xffffff);
    for(unsigned k=0;k<2;++k){memory.device_store32(vertex,0xff123456);memory.device_store16(vertex+4,k*480);memory.device_store16(vertex+6,k*272);memory.device_store16(vertex+8,0);memory.device_store16(vertex+10,0);vertex+=12;}
    command(4,(6<<16)|2);command(15,0);command(12,0);memory.dcache_range(second,cursor-second,true,false);
    pspnative::GeServices ge(kernel,true,4,true);enqueue(second);ge.drain();
    require(ge.completed_lists==1&&ge.draws==1);
    for(unsigned y=0;y<272;y+=17)for(unsigned x=0;x<480;x+=29)require(memory.device_load32(vram+y*row+x*4)==0x00123456);
}
int main(){try{
    const auto reference=render(false,1),direct=render(true,1),parallel=render(true,4);require(reference.vram==direct.vram&&reference.vram==parallel.vram&&reference.ram==direct.ram&&reference.ram==parallel.ram&&reference.counts==direct.counts&&reference.counts==parallel.counts);
    for(const auto& threaded:{render(false,1,true),render(true,4,true)})require(threaded.vram==reference.vram&&threaded.ram==reference.ram&&threaded.counts==reference.counts);
    finish_callback(false);finish_callback(true);published_commands();
    for(const unsigned lanes:{2u,8u}){const auto result=render(true,lanes,true);require(result.vram==reference.vram&&result.ram==reference.ram&&result.counts==reference.counts);}
    pspnative::RasterWorkers workers(4);bool failed=false;try{workers.run(0,32,nullptr,[](void*,int first,int last,pspnative::RasterCounters& counts){if(first)throw std::runtime_error("worker failure");counts.inputs+=last-first;});}catch(const std::runtime_error&){failed=true;}require(failed);
    require(workers.run(0,32,nullptr,[](void*,int first,int last,pspnative::RasterCounters& counts){counts.inputs+=last-first;}).inputs==32);
    const int previous_rounding=std::fegetround();require(std::fesetround(FE_DOWNWARD)==0);
    const auto rounded=workers.run(0,32,nullptr,[](void*,int first,int last,pspnative::RasterCounters& counts){volatile double value=1.75;counts.inputs+=static_cast<unsigned>(std::nearbyint(value))*(last-first);});
    require(std::fesetround(previous_rounding)==0&&rounded.inputs==32);
    {const auto serial=transfer_hazards(1);require(transfer_hazards(4)==serial&&transfer_hazards(4,"checked")==serial&&transfer_hazards(1,"checked")==serial);
     for(const unsigned lanes:{2u,4u,8u})require(transfer_hazards(lanes,"direct",true)==serial&&transfer_hazards(lanes,"checked",true)==serial);}
    {std::uint64_t serial_groups{},paced_groups{};const auto serial=paced_list(1,false,serial_groups);require(serial_groups==0&&paced_list(4,true,paced_groups)==serial&&paced_groups>2&&paced_list(4,true,paced_groups,"checked")==serial&&paced_groups>2);
     for(const unsigned lanes:{2u,8u})require(paced_list(lanes,true,paced_groups)==serial&&paced_list(lanes,true,paced_groups,"checked")==serial);}
    std::uint64_t batched{};const auto serial_image=batch_hazards(1,batched);require(batched==0);require(batch_hazards(4,batched)==serial_image&&batched>0);
    for(const unsigned lanes:{2u,4u,8u})require(batch_hazards(lanes,batched,true)==serial_image);
    {std::uint64_t parallel{},feedback{};const auto serial=sampled_rows(1,parallel,feedback);require(parallel==0&&feedback==2*256*64+100*40+128*64+64*32);
     for(const unsigned lanes:{2u,4u,8u})for(const bool threaded:{false,true}){
         require(sampled_rows(lanes,parallel,feedback,threaded)==serial&&parallel==2*256*64+128*64&&feedback==100*40+64*32);
     }}
    {std::uint64_t parallel{},feedback{};const auto serial=mipmapped(1,parallel,feedback);require(parallel==0&&feedback==40*40+24*24+48*48+60*48);
     for(const unsigned lanes:{2u,4u,8u})for(const bool threaded:{false,true})
         require(mipmapped(lanes,parallel,feedback,threaded)==serial&&parallel==40*40+24*24+48*48&&feedback==60*48);}
    {const auto serial=palette_versions(1,false);for(const unsigned lanes:{2u,4u,8u})require(palette_versions(lanes,true)==serial);}
    abandoned_work();
    // Claimed chunks cover each row once, also when lanes wake after the caller already finished a job.
    std::array<std::atomic<unsigned>,64> visits{};
    for(int job=0;job<2000;++job){
        const int first=job%7,last=first+1+job%57;for(auto& visit:visits)visit=0;
        const auto covered=workers.run(first,last,&visits,[](void* context,int begin,int end,pspnative::RasterCounters& counts){auto& rows=*static_cast<std::array<std::atomic<unsigned>,64>*>(context);for(int y=begin;y<end;++y)++rows[y];counts.inputs+=end-begin;});
        require(covered.inputs==unsigned(last-first));for(int y=0;y<64;++y)require(visits[y]==unsigned(y>=first&&y<last));
    }
    std::cout<<"GE checked/direct/four-lane paths, synchronous and threaded (2/4/8 lanes): complete VRAM/depth/stencil and counters match; FINISH callbacks reach the machine thread; independent rows, sequential feedback, cache visibility and executable guards passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
