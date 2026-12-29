#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>

// Seeded random scenes pin the software GE's exact VRAM/depth/stencil output across raster rewrites.
namespace {
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
struct Random {
    std::uint64_t state;
    std::uint64_t next(){auto z=(state+=0x9e3779b97f4a7c15ull);z=(z^(z>>30))*0xbf58476d1ce4e5b9ull;z=(z^(z>>27))*0x94d049bb133111ebull;return z^(z>>31);}
    unsigned below(unsigned n){return static_cast<unsigned>(next()%n);}
    bool chance(unsigned percent){return below(100)<percent;}
    float uniform(float low,float high){return low+(high-low)*static_cast<float>(next()>>40)/16777216.0f;}
};
struct Result {std::uint64_t digest;std::uint64_t inputs,pixels,triangles;};
constexpr unsigned list=0x08900000,vertices=0x08910000,texture=0x08920000,clut=0x08960000;
// partial_clut reloads fresh CLUT prefixes from a separate stream, leaving the pinned scene stream unchanged.
// common narrows each scene to the state most 3D pixels share (an 8888 target, bilinear modulated or replaced texels,
// sums of blend factors, lit scenes with a separate specular color), drawn by its own loop with direct memory.
Result render(bool direct,unsigned lanes,unsigned scenes,bool partial_clut=false,bool common=false) {
    psprecomp::Runtime runtime;auto elf=psprecomp::Elf32Image::from_bytes(fixture_elf());elf.load_into(runtime.memory());
    runtime.register_function(0x08804000,&entry,"entry");auto& memory=runtime.memory();
    pspnative::Kernel kernel(runtime,elf,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,direct,lanes);
    Random random{0x5eed0001},clut_random{0xc1a7c1a7},common_random{0xc0330017};
    std::vector<std::uint8_t> noise(0x40000);for(auto& byte:noise)byte=static_cast<std::uint8_t>(random.next());
    memory.device_copy_in(0x04000000,noise);memory.device_copy_in(0x04100000,std::span(noise).first(0x20000));
    memory.device_copy_in(texture,std::span(noise).first(0x10000));memory.device_copy_in(clut,std::span(noise).subspan(0x10000,1024));
    std::uint64_t digest=14695981039346656037ull;
    auto mix=[&](std::uint64_t value){digest=(digest^value)*1099511628211ull;};
    for(unsigned scene=0;scene<scenes;++scene) {
        unsigned cursor=list,vertex=vertices;
        auto command=[&](unsigned op,unsigned value){memory.device_store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
        auto fp=[&](unsigned op,float value){command(op,std::bit_cast<unsigned>(value)>>8);};
        auto bits=[&](unsigned count){return static_cast<unsigned>(random.next())&((1u<<count)-1);};
        const bool through=random.chance(50),textured=random.chance(60),clear=through&&random.chance(12);
        const unsigned format=random.below(4);
        command(0x10,0x080000);command(1,vertices&0xffffff);
        command(0x12,(textured?(through?2:3):0)|0x1c|(through?0x800100:0x180));
        const unsigned x0=random.below(24),y0=random.below(24),x1=104+random.below(24),y1=104+random.below(24);
        command(0x15,0);command(0x16,127|(127<<10));command(0xd4,x0|(y0<<10));command(0xd5,x1|(y1<<10));
        command(0x9c,0);command(0x9d,512);command(0xd2,format);command(0x9e,0x100000);command(0x9f,512);
        command(0xd6,random.chance(20)?random.below(30000):0);command(0xd7,random.chance(20)?35000+random.below(30535):65535);
        command(0x17,0);command(0x1c,random.chance(50));command(0x1d,random.chance(30));command(0x9b,random.chance(50));
        command(0x50,random.chance(60));command(0x1f,!through&&random.chance(30));command(0x20,random.chance(30));
        command(0x21,random.chance(40));command(0x22,random.chance(30));command(0x23,random.chance(50));command(0x24,random.chance(30));
        command(0x27,random.chance(10));command(0x28,random.chance(15));
        command(0xd8,random.below(4));command(0xd9,bits(24));command(0xda,bits(24));
        command(0xdb,random.below(8)|(bits(8)<<8)|((random.chance(70)?255:bits(8))<<16));
        command(0xdc,random.below(8)|(bits(8)<<8)|((random.chance(70)?255:bits(8))<<16));
        command(0xdd,random.below(6)|(random.below(6)<<8)|(random.below(6)<<16));
        command(0xde,random.below(8));command(0xe7,random.chance(25));
        command(0xdf,random.below(11)|(random.below(11)<<4)|(random.below(6)<<8));command(0xe0,bits(24));command(0xe1,bits(24));
        for(unsigned row=0;row<4;++row)command(0xe2+row,bits(16));
        command(0xe6,random.below(16));
        command(0xe8,clear||random.chance(80)?0:bits(24));command(0xe9,clear||random.chance(80)?0:bits(8));
        fp(0xcd,random.uniform(-1,2));fp(0xce,random.uniform(0.25f,2));command(0xcf,bits(24));
        // Identity world/view; projection w=pz*z+pw exercises perspective, near clipping and rejection.
        const float identity[12]={1,0,0,0,1,0,0,0,1,0,0,0};
        command(0x3a,0);for(float value:identity)fp(0x3b,value);command(0x3c,0);for(float value:identity)fp(0x3d,value);
        const float pz=random.chance(50)?0:random.uniform(0,1),pw=random.uniform(0.5f,1.5f);
        command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i==0||i==5||i==10?1.0f:i==11?pz:i==15?pw:0.0f);
        fp(0x42,64);fp(0x43,-64);fp(0x44,16384);fp(0x45,64);fp(0x46,64);fp(0x47,32768);command(0x4c,0);command(0x4d,0);
        command(0x1e,textured);
        unsigned width=2,height=2;
        if(textured) {
            const unsigned texture_format=random.below(8),log_width=1+random.below(6),log_height=1+random.below(6);width=1u<<log_width;height=1u<<log_height;
            const unsigned stride=std::max(32u,width)+(random.chance(30)?32:0);
            command(0xa0,texture&0xffffff);command(0xa8,stride|0x080000);command(0xb8,log_width|(log_height<<8));
            command(0xc2,random.chance(35));command(0xc3,texture_format);command(0xc0,0);
            const unsigned palette_format=random.below(4);
            command(0xb0,clut&0xffffff);command(0xb1,0x080000);
            unsigned clut_blocks=32;
            if(partial_clut){clut_blocks=1+clut_random.below(32);std::vector<std::uint8_t> fresh(1024);for(auto& byte:fresh)byte=static_cast<std::uint8_t>(clut_random.next());memory.device_copy_in(clut,fresh);}
            command(0xc5,palette_format|(random.below(4)<<2)|((random.chance(60)?255:bits(8))<<8)|((palette_format==3?0:random.below(32))<<16));command(0xc4,clut_blocks);
            command(0xc6,random.below(2)|(random.below(2)<<8));command(0xc7,random.below(2)|(random.below(2)<<8));
            command(0xc9,random.below(5)|(random.below(2)<<8)|(random.below(2)<<16));command(0xca,bits(24));
            fp(0x48,1);fp(0x49,1);fp(0x4a,0);fp(0x4b,0);
        }
        command(0xd3,clear?1|(random.below(8)<<8):0);
        if(common) {
            auto& c=common_random;
            command(0xd2,3);command(0x22,c.chance(10));command(0x27,0);command(0x28,0);
            command(0x21,c.chance(75));
            const unsigned blends[]{0x32,0xa2,0xaa,0x1a,c.below(11)|(c.below(11)<<4)};command(0xdf,blends[c.below(5)]|(c.chance(10)?c.below(6)<<8:0));
            if(textured) {
                const unsigned formats[]{0,3,4,5};
                command(0xc3,formats[c.below(4)]);command(0xc6,0x101);command(0xc9,(c.chance(80)?0:3)|(c.below(2)<<8)|(c.below(2)<<16));
                command(0xc5,c.below(4)|0xff00);command(0xc4,32);
                fp(0x4a,c.uniform(-3,3));fp(0x4b,c.uniform(-3,3));
            }
            if(!through&&c.chance(70)) {
                // One positional light near the scene: its specular color varies between the vertices.
                command(0x17,1);command(0x18,1);command(0x19,0);command(0x1a,0);command(0x1b,0);command(0x5e,c.chance(80));command(0x53,c.below(8));
                command(0x54,static_cast<unsigned>(c.next()));command(0x55,static_cast<unsigned>(c.next()));command(0x56,static_cast<unsigned>(c.next()));command(0x57,0xffffff);
                command(0x58,c.below(256));fp(0x5b,c.uniform(1,8));command(0x5c,static_cast<unsigned>(c.next()));command(0x5d,c.below(256));
                command(0x5f,0x101);fp(0x63,c.uniform(-1,1));fp(0x64,c.uniform(-1,1));fp(0x65,c.uniform(0.3f,2));
                fp(0x7b,1);fp(0x7c,0);fp(0x7d,0);
                command(0x8f,static_cast<unsigned>(c.next()));command(0x90,static_cast<unsigned>(c.next()));command(0x91,0xffffff);
            }
        }
        auto store_vertex=[&](float x,float y,float z,float u,float v) {
            if(textured){if(through){memory.device_store16(vertex,static_cast<std::uint16_t>(u));memory.device_store16(vertex+2,static_cast<std::uint16_t>(v));vertex+=4;}
                else{memory.device_store32(vertex,std::bit_cast<unsigned>(u));memory.device_store32(vertex+4,std::bit_cast<unsigned>(v));vertex+=8;}}
            memory.device_store32(vertex,static_cast<unsigned>(random.next()));vertex+=4;
            if(through){memory.device_store16(vertex,static_cast<std::uint16_t>(static_cast<std::int16_t>(x)));memory.device_store16(vertex+2,static_cast<std::uint16_t>(static_cast<std::int16_t>(y)));memory.device_store16(vertex+4,static_cast<std::uint16_t>(z));vertex+=8;}
            else{memory.device_store32(vertex,std::bit_cast<unsigned>(x));memory.device_store32(vertex+4,std::bit_cast<unsigned>(y));memory.device_store32(vertex+8,std::bit_cast<unsigned>(z));vertex+=12;}
        };
        const unsigned groups=1+random.below(3);
        for(unsigned group=0;group<groups;++group) {
            const bool sprites=through&&(clear||random.chance(25));
            const unsigned type=sprites?6:3+random.below(3),count=sprites?2*(1+random.below(3)):type==3?3*(1+random.below(4)):3+random.below(6);
            const float spread=random.chance(30)?random.uniform(2,12):random.uniform(24,160);
            const float cx=random.uniform(-16,144),cy=random.uniform(-16,144);
            for(unsigned i=0;i<count;++i) {
                const float sx=cx+random.uniform(-spread,spread),sy=cy+random.uniform(-spread,spread);
                const float u=random.uniform(-0.5f,2.5f)*float(width),v=random.uniform(-0.5f,2.5f)*float(height);
                if(through)store_vertex(std::round(sx),std::round(sy),static_cast<float>(random.below(65536)),std::max(0.0f,u),std::max(0.0f,v));
                else store_vertex(sx/64-1,1-sy/64,random.uniform(-1.2f,1.2f),u/float(width),v/float(height));
            }
            command(4,(type<<16)|count);
        }
        command(15,0);command(12,0);
        auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
        runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);ge.pump();
        if(runtime.stopped()||ge.completed_lists!=scene+1)throw std::runtime_error("GE scene "+std::to_string(scene)+" did not complete");
        const auto& vram=memory.vram_bytes();
        for(std::size_t offset=0;offset+8<=vram.size();offset+=8){std::uint64_t word;std::memcpy(&word,vram.data()+offset,8);mix(word);}
        mix(ge.pixels);mix(ge.colored_pixels);mix(ge.fragment_inputs);mix(ge.triangles);mix(ge.culled_triangles);
    }
    return {digest,ge.fragment_inputs,ge.pixels,ge.triangles};
}
}
int main(){try{
    constexpr unsigned scenes=480;
    // Physical eDRAM includes the hardware 16/32-bit depth layouts at the default width 0x400.
    // Reference-first stencil and separately truncated, signed GE blend terms.
    constexpr std::uint64_t golden=0x4dcd446f7893932aull;
    const auto reference=render(false,1,scenes);
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS","direct");
#else
    setenv("PSP_NATIVE_GE_READS","direct",1);
#endif
    const auto parallel=render(true,4,scenes);
    std::cout<<"GE raster digest="<<std::hex<<reference.digest<<std::dec<<" inputs="<<reference.inputs<<" pixels="<<reference.pixels<<" triangles="<<reference.triangles<<'\n';
    if(parallel.digest!=reference.digest)throw std::runtime_error("Checked serial and direct-read four-lane GE images differ");
    if(reference.digest!=golden)throw std::runtime_error("GE raster output changed from the pinned digest");
    // Checked reads decode CLUT bytes per texel; direct mode reuses decoded entries beyond each reloaded prefix.
    auto reads=[](const char* mode){
#ifdef _WIN32
        _putenv_s("PSP_NATIVE_GE_READS",mode);
#else
        setenv("PSP_NATIVE_GE_READS",mode,1);
#endif
    };
    reads("checked");const auto partial_reference=render(false,1,240,true);
    reads("direct");if(render(true,4,240,true).digest!=partial_reference.digest)throw std::runtime_error("Partial CLUT reloads differ between checked and direct GE paths");
    reads("checked");const auto common_reference=render(false,1,480,false,true);
    reads("direct");const auto common=render(true,4,480,false,true);
    std::cout<<"Common-state scenes digest="<<std::hex<<common.digest<<std::dec<<" inputs="<<common.inputs<<" pixels="<<common.pixels<<'\n';
    if(common.digest!=common_reference.digest)throw std::runtime_error("The common-state loop differs from the general GE loop");
    std::cout<<"Seeded GE scenes keep the pinned image across checked serial and direct-read four-lane rasterization; partial CLUT reloads and common-state draws match\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
