#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <tuple>
#include <stdexcept>
#include <vector>

// Indexed draws with repeated indices must render exactly like the same vertices written out in index order:
// lit, skinned and textured, with u8/u16 indices, lists/strips/fans, and the last index's uv/normal carried
// into a following draw whose vertices lack them. Direct four-lane renders, whose batched draws leave their
// geometry to the lanes, must match the checked serial ones.
namespace {
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
struct Random {
    std::uint64_t state;
    std::uint64_t next(){auto z=(state+=0x9e3779b97f4a7c15ull);z=(z^(z>>30))*0xbf58476d1ce4e5b9ull;z=(z^(z>>27))*0x94d049bb133111ebull;return z^(z>>31);}
    unsigned below(unsigned n){return static_cast<unsigned>(next()%n);}
    float uniform(float low,float high){return low+(high-low)*static_cast<float>(next()>>40)/16777216.0f;}
};
struct Result {std::vector<std::uint8_t> vram,depth;std::uint64_t pixels,inputs,triangles,culled,deferred;};
constexpr unsigned list=0x088f0000,pool=0x08910000,expanded=0x08920000,indices=0x08930000,carried=0x08938000,texture=0x08940000;
Result render(bool indexed,bool direct,unsigned lanes,unsigned scene,bool threaded=false,bool ram_depth=false) {
#ifdef _WIN32
    _putenv_s("PSP_NATIVE_GE_READS",direct?"direct":"checked");
#else
    setenv("PSP_NATIVE_GE_READS",direct?"direct":"checked",1);
#endif
    psprecomp::Runtime runtime;auto elf=psprecomp::Elf32Image::from_bytes(fixture_elf());elf.load_into(runtime.memory());
    runtime.register_function(0x08804000,&entry,"entry");auto& memory=runtime.memory();
    pspnative::Kernel kernel(runtime,elf,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,direct,lanes,threaded);
    Random random{0x1d3c0000ull+scene};
    std::vector<std::uint8_t> noise(0x40000);for(auto& byte:noise)byte=static_cast<std::uint8_t>(random.next());
    memory.device_copy_in(0x04000000,noise);memory.device_copy_in(texture,std::span(noise).first(0x4000));
    unsigned cursor=list;
    auto command=[&](unsigned op,unsigned value){memory.device_store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
    auto fp=[&](unsigned op,float value){command(op,std::bit_cast<unsigned>(value)>>8);};
    command(0x10,0x080000);command(0x15,0);command(0x16,127|(127<<10));command(0xd4,0);command(0xd5,127|(127<<10));
    command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0x9e,ram_depth?0x980000:0x100000);command(0x9f,512|(ram_depth?0x080000:0));command(0xd3,0);
    command(0x1c,1);command(0x1d,random.below(2));command(0x9b,random.below(2));command(0x50,1);command(0x23,1);command(0xde,random.below(8));command(0xe7,1);
    command(0x21,random.below(2));command(0xdf,0x32);command(0xd6,0);command(0xd7,65535);
    const float identity[12]={1,0,0,0,1,0,0,0,1,0,0,0};
    command(0x3a,0);for(float value:identity)fp(0x3b,value);command(0x3c,0);for(float value:identity)fp(0x3d,value);
    command(0x3e,0);for(unsigned i=0;i<16;++i)fp(0x3f,i==0||i==5||i==10?1.0f:i==11?random.uniform(0,0.5f):i==15?random.uniform(0.8f,1.5f):0.0f);
    fp(0x42,64);fp(0x43,-64);fp(0x44,16384);fp(0x45,64);fp(0x46,64);fp(0x47,32768);command(0x4c,0);command(0x4d,0);
    command(0x2a,0);for(unsigned bone=0;bone<8;++bone)for(unsigned i=0;i<12;++i)fp(0x2b,identity[i]+random.uniform(-0.3f,0.3f));
    // Lighting: one directional, one point and one spot light with specular and attenuation.
    command(0x17,1);command(0x53,random.below(8));command(0x54,unsigned(random.next()));command(0x55,unsigned(random.next()));command(0x56,unsigned(random.next()));
    command(0x57,unsigned(random.next()));command(0x58,unsigned(random.next()));fp(0x5b,random.uniform(0.5f,8));command(0x5c,unsigned(random.next()));
    command(0x5d,unsigned(random.next()));command(0x5e,random.below(2));command(0x51,random.below(2));
    for(unsigned id=0;id<4;++id){
        command(0x18+id,id<3);command(0x5f+id,(id<<8)|random.below(3));
        for(unsigned c=0;c<3;++c){fp(0x63+id*3+c,random.uniform(-2,2));fp(0x6f+id*3+c,random.uniform(-1,1));}
        fp(0x7b+id*3,random.uniform(0.5f,1.5f));fp(0x7c+id*3,random.uniform(0,0.5f));fp(0x7d+id*3,random.uniform(0,0.5f));
        fp(0x87+id,random.uniform(0,4));fp(0x8b+id,random.uniform(-0.5f,0.5f));
        command(0x8f+id*3,unsigned(random.next()));command(0x90+id*3,unsigned(random.next()));command(0x91+id*3,unsigned(random.next()));
    }
    command(0x1e,1);command(0xa0,texture&0xffffff);command(0xa8,32|0x080000);command(0xb8,5|(5<<8));command(0xc2,0);command(0xc3,3);command(0xc0,0);
    command(0xc6,random.below(2)*0x101);command(0xc7,0);command(0xc9,random.below(5));fp(0x48,1);fp(0x49,1);fp(0x4a,0);fp(0x4b,0);
    const unsigned draws=2+random.below(4);
    unsigned expanded_cursor=expanded,index_cursor=indices;const unsigned draws_begin=cursor;
    for(unsigned draw=0;draw<draws;++draw){
        const unsigned weights=1+random.below(4),stride=4*(weights+2+1+3+3),vertices=4+random.below(24),index_kind=1+random.below(2);
        const unsigned type=3+random.below(3),count=type==3?3*(1+random.below(12)):3+random.below(30);
        std::vector<std::uint8_t> bytes(std::size_t(vertices)*stride);
        for(unsigned v=0;v<vertices;++v){
            unsigned offset=v*stride;auto put=[&](std::uint32_t word){std::memcpy(bytes.data()+offset,&word,4);offset+=4;};
            for(unsigned w=0;w<weights;++w)put(std::bit_cast<unsigned>(random.uniform(0,1)));
            put(std::bit_cast<unsigned>(random.uniform(-0.5f,1.5f)));put(std::bit_cast<unsigned>(random.uniform(-0.5f,1.5f)));put(unsigned(random.next()));
            for(unsigned c=0;c<3;++c)put(std::bit_cast<unsigned>(random.uniform(-1,1)));
            put(std::bit_cast<unsigned>(random.uniform(-1.1f,1.1f)));put(std::bit_cast<unsigned>(random.uniform(-1.1f,1.1f)));put(std::bit_cast<unsigned>(random.uniform(-1.2f,1.2f)));
        }
        std::vector<unsigned> order(count);for(auto& index:order)index=random.below(vertices);
        const unsigned vertex_type=((weights-1)<<14)|(3<<9)|(3<<7)|(3<<5)|(7<<2)|3;
        if(indexed){
            const unsigned base=pool+draw*0x1000;memory.device_copy_in(base,bytes);
            for(unsigned i=0;i<count;++i){if(index_kind==1)memory.device_store8(index_cursor+i,std::uint8_t(order[i]));else memory.device_store16(index_cursor+2*i,std::uint16_t(order[i]));}
            command(0x12,vertex_type|(index_kind<<11));command(1,base&0xffffff);command(2,index_cursor&0xffffff);index_cursor+=(count*index_kind+15)&~15u;
        } else {
            command(0x12,vertex_type);command(1,expanded_cursor&0xffffff);
            for(unsigned i=0;i<count;++i){memory.device_copy_in(expanded_cursor,std::span(bytes).subspan(std::size_t(order[i])*stride,stride));expanded_cursor+=stride;}
        }
        command(4,(type<<16)|count);
        // Vertices without uv or normal take the ones the last index left.
        const unsigned follow=carried+draw*256;
        for(unsigned v=0;v<4;++v){memory.device_store32(follow+v*16,unsigned(random.next()));for(unsigned c=0;c<3;++c)memory.device_store32(follow+v*16+4+4*c,std::bit_cast<unsigned>(random.uniform(-1,1)));}
        command(0x12,(3<<7)|(7<<2));command(1,follow&0xffffff);command(4,(4<<16)|4);
        if(cursor>list+0x8000)throw std::runtime_error("GE list overflow");
    }
    // Odd scenes replay their draws until a batch holds enough deferred draws to start on the lanes before the flush.
    const unsigned draws_end=cursor;
    for(unsigned repeat=1;scene%2&&repeat<16;++repeat)for(unsigned address=draws_begin;address<draws_end;address+=4){memory.device_store32(cursor,memory.device_load32(address));cursor+=4;}
    if(cursor>list+0xf000)throw std::runtime_error("GE list overflow");
    command(15,0);command(12,0);
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);ge.drain();
    if(runtime.stopped()||ge.completed_lists!=1)throw std::runtime_error("GE scene "+std::to_string(scene)+" did not complete");
    std::vector<std::uint8_t> depth(0x20000);memory.device_copy_out(ram_depth?0x08980000:0x04700000,depth);
    return {memory.vram_bytes(),std::move(depth),ge.pixels,ge.fragment_inputs,ge.triangles,ge.culled_triangles,ge.deferred_draws};
}
}
int main(){try{
    std::uint64_t pixels=0,triangles=0,deferred=0;
    // Translated eDRAM depth uses checked pixels; main RAM also exercises deferred lane geometry.
    for(bool ram_depth:{false,true})for(unsigned scene=0;scene<64;++scene){
        const auto reference=render(false,false,1,scene,false,ram_depth);
        for(const auto [indexed,direct,threaded]:{std::tuple{true,false,false},std::tuple{false,true,false},std::tuple{true,true,false},std::tuple{true,true,true}}){
            const auto actual=render(indexed,direct,direct?4:1,scene,threaded,ram_depth);
            if(actual.vram!=reference.vram||actual.depth!=reference.depth||actual.pixels!=reference.pixels||actual.inputs!=reference.inputs||actual.triangles!=reference.triangles||actual.culled!=reference.culled)
                throw std::runtime_error("Scene "+std::to_string(scene)+(indexed?" indexed":" expanded")+(direct?" (direct, four lanes)":" (checked, serial)")+(threaded?" on the GE thread":"")+" differs from the checked serial expanded render");
            deferred+=actual.deferred;
        }
        pixels+=reference.pixels;triangles+=reference.triangles;
    }
    if(!pixels||!triangles)throw std::runtime_error("Indexed scenes rendered nothing");
    if(!deferred)throw std::runtime_error("Direct four-lane scenes deferred no geometry to the lanes");
    std::cout<<"Indexed draws match their expanded vertices: "<<triangles<<" triangles, "<<pixels<<" pixels, "<<deferred<<" draws with lane geometry\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
