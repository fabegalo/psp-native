#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

// GE line primitives (lists and strips) light the pixels the diamond-exit rule selects. A hand-checked horizontal
// line and random through-mode segments with subpixel ends compare the GE's per-column walk against an exhaustive
// search of every nearby pixel; flat lines take the second vertex's color, also on the GE thread.
namespace {
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
void require(bool value,const char* what){if(!value)throw std::runtime_error(what);}
struct Random {
    std::uint64_t state;
    std::uint64_t next(){auto z=(state+=0x9e3779b97f4a7c15ull);z=(z^(z>>30))*0xbf58476d1ce4e5b9ull;z=(z^(z>>27))*0x94d049bb133111ebull;return z^(z>>31);}
    int between(int low,int high){return low+int(next()%std::uint64_t(high-low+1));}
};
struct Point {std::int64_t x,y;};
// Point (subpixels) inside the diamond of pixel (px,py): |ox|+|oy|<8, boundary points only with a negative minor offset.
bool in_diamond(Point p,int px,int py,bool x_major){
    const std::int64_t ox=p.x-(std::int64_t(px)*16+8),oy=p.y-(std::int64_t(py)*16+8),d=std::llabs(ox)+std::llabs(oy);
    return d<8||(d==8&&(x_major?oy<0:ox<0));
}
// Whether the segment meets that set: checked at the segment's crossings of the diamond's edge lines and at its
// ends (the set's boundary is piecewise linear, so a nonempty intersection contains one of these points or an
// interior point of a chord through it), with every point compared exactly as a fraction of 64-bit integers.
bool meets(Point s,Point e,int px,int py,bool x_major){
    const std::int64_t dx=e.x-s.x,dy=e.y-s.y,ox0=s.x-(std::int64_t(px)*16+8),oy0=s.y-(std::int64_t(py)*16+8);
    std::vector<std::pair<std::int64_t,std::int64_t>> ts{{0,1},{1,1}};
    for(const int sx:{1,-1})for(const int sy:{1,-1}){const auto a=sx*dx+sy*dy,b=8-(sx*ox0+sy*oy0);if(a)ts.push_back(a>0?std::pair{b,a}:std::pair{-b,-a});}
    // Candidate t values and midpoints between consecutive in-range ones.
    std::vector<std::pair<std::int64_t,std::int64_t>> in;
    for(auto [n,d]:ts)if(n>=0&&n<=d)in.push_back({n,d});
    const auto count=in.size();
    for(std::size_t i=0;i<count;++i)for(std::size_t j=0;j<count;++j)in.push_back({in[i].first*in[j].second+in[j].first*in[i].second,2*in[i].second*in[j].second});
    for(auto [n,d]:in){
        const std::int64_t ox=ox0*d+n*dx,oy=oy0*d+n*dy,l1=std::llabs(ox)+std::llabs(oy);
        if(l1<8*d||(l1==8*d&&(x_major?oy<0:ox<0)))return true;
    }
    return false;
}
std::set<std::pair<int,int>> expected(Point s,Point e){
    std::set<std::pair<int,int>> lit;if(s.x==e.x&&s.y==e.y)return lit;
    const bool x_major=std::llabs(e.x-s.x)>std::llabs(e.y-s.y);
    for(int py=int(std::min(s.y,e.y)/16)-2;py<=int(std::max(s.y,e.y)/16)+2;++py)for(int px=int(std::min(s.x,e.x)/16)-2;px<=int(std::max(s.x,e.x)/16)+2;++px)
        if(px>=0&&py>=0&&px<480&&py<272&&!in_diamond(e,px,py,x_major)&&meets(s,e,px,py,x_major))lit.insert({px,py});
    return lit;
}
constexpr unsigned list=0x08900000,vertices=0x08901000;
// Draws each segment with its own list (through mode, float positions, flat 8888 color) and returns lit pixels.
std::vector<std::set<std::pair<int,int>>> draw(const std::vector<std::pair<Point,Point>>& segments,unsigned prim,bool threaded,std::vector<unsigned>* colors=nullptr){
    psprecomp::Runtime runtime;auto elf=psprecomp::Elf32Image::from_bytes(fixture_elf());elf.load_into(runtime.memory());
    runtime.register_function(0x08804000,&entry,"entry");auto& memory=runtime.memory();
    pspnative::Kernel kernel(runtime,elf,0x08804000);kernel.boot(0x08804000,"test");pspnative::GeServices ge(kernel,true,4,threaded);
    std::vector<std::set<std::pair<int,int>>> results;
    for(std::size_t i=0;i<segments.size();++i){
        auto* frame=memory.raw_pointer(0x44000000,512*272*4);require(frame,"VRAM view");std::memset(frame,0,512*272*4);
        const auto [s,e]=segments[i];const unsigned first=0xff102030,second=0xff000000|unsigned(i*0x10101+0x40);
        auto vertex=[&](unsigned at,unsigned color,Point p){memory.device_store32(at,color);const float x=float(p.x)/16,y=float(p.y)/16,z=0;
            unsigned bits;std::memcpy(&bits,&x,4);memory.device_store32(at+4,bits);std::memcpy(&bits,&y,4);memory.device_store32(at+8,bits);std::memcpy(&bits,&z,4);memory.device_store32(at+12,bits);};
        vertex(vertices,first,s);vertex(vertices+16,second,e);
        unsigned cursor=list;auto command=[&](unsigned op,unsigned value){memory.device_store32(cursor,(op<<24)|(value&0xffffff));cursor+=4;};
        command(0x10,(vertices>>8)&0x0f0000);command(1,vertices&0xffffff);command(0x12,0x80019c);
        command(0x15,0);command(0x16,479|(271<<10));command(0x9c,0);command(0x9d,512);command(0xd2,3);command(0xd4,0);command(0xd5,479|(271<<10));
        command(4,(prim<<16)|2);command(15,0);command(12,0);
        auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
        runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);ge.drain();require(!runtime.stopped(),"GE line list stopped the session");
        std::set<std::pair<int,int>> lit;  // 8888 alpha holds stencil, so colors compare as RGB
        for(int y=0;y<272;++y)for(int x=0;x<480;++x)if(unsigned pixel;std::memcpy(&pixel,frame+(y*512+x)*4,4),pixel){lit.insert({x,y});if(colors)colors->push_back((pixel&0xffffff)==(second&0xffffff)?1:0);}
        results.push_back(std::move(lit));
    }
    return results;
}
}
int main(){try{
    // From (0,0) to (4,0) pixels: the top corners of pixels 0-3 lie on the segment; pixel 4's diamond is never met.
    const auto horizontal=draw({{{0,0},{64,0}}},1,false);
    require(horizontal[0]==std::set<std::pair<int,int>>{{0,0},{1,0},{2,0},{3,0}},"horizontal line pixels");
    Random random{0x11e5};std::vector<std::pair<Point,Point>> segments;
    for(unsigned i=0;i<160;++i){
        const Point s{random.between(16,7400),random.between(16,4200)};
        const bool short_segment=i%4==0;const int reach=short_segment?40:3000;
        Point e{std::clamp<std::int64_t>(s.x+random.between(-reach,reach),0,7660),std::clamp<std::int64_t>(s.y+random.between(-reach,reach),0,4340)};
        if(i%8==1)e.y=s.y+(e.x-s.x);  // diagonals are y-major
        if(i%8==3)e.x=s.x;            // vertical
        if(i%16==5){e.x=s.x+(e.x>s.x?16:-16);e.y=s.y;}  // one pixel long
        e.x=std::clamp<std::int64_t>(e.x,0,7660);e.y=std::clamp<std::int64_t>(e.y,0,4340);
        segments.push_back({s,e});
    }
    std::vector<unsigned> colors;
    const auto lines=draw(segments,1,false,&colors),strips=draw(segments,2,true);
    std::size_t pixels=0;
    for(std::size_t i=0;i<segments.size();++i){
        const auto want=expected(segments[i].first,segments[i].second);
        if(lines[i]!=want||strips[i]!=want)throw std::runtime_error("Line "+std::to_string(i)+" lights "+std::to_string(lines[i].size())+"/"+std::to_string(strips[i].size())+" pixels; expected "+std::to_string(want.size()));
        pixels+=want.size();
    }
    for(const auto flat:colors)require(flat==1,"flat line color comes from the second vertex");
    require(pixels>10000,"random lines covered too few pixels");
    std::cout<<"GE lines match the diamond-exit rule: "<<segments.size()<<" segments as lists and threaded strips, "<<pixels<<" pixels\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
