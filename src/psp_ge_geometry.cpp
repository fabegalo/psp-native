#include "psp_ge.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <span>

namespace pspnative {
namespace {
struct Transformed {
    std::array<float,4> position{},color{};
    std::array<float,3> secondary{};
    float u{},v{},q{1},fog{255};
};
struct Screen {
    std::int64_t x{},y{};
    float z{},invw{},u{},v{},q{},fog{255};
    std::array<float,4> color{};
    std::array<float,3> secondary{};
};
struct RasterTriangle {Screen a,b,c;std::int64_t area;std::array<int,4> bounds;std::array<float,4> flat_color;std::array<float,3> flat_secondary;};
std::int64_t edge(const Screen& a,const Screen& b,std::int64_t x,std::int64_t y){return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);}
bool inclusive(const Screen& a,const Screen& b){return b.y<a.y||(b.y==a.y&&b.x>a.x);}
}
void GeServices::geometry(unsigned type,unsigned count) {
    const bool through=registers_[0x12]&(1u<<23),textured=registers_[0x1e]&1;
    const auto index_kind=(registers_[0x12]>>11)&3;
    if(index_kind==3)unsupported("Reserved GE index format");
    if(registers_[0x25]&1)unsupported("GE antialiased geometry requires implementation");
    const bool fogged=!through&&(registers_[0x1f]&1);
    const auto mapping=registers_[0xc0]&3,source=(registers_[0xc0]>>8)&3;
    if(!through&&textured&&mapping>1)unsupported("GE shade-mapped texture coordinates require implementation");
    const bool lighting=!through&&(registers_[0x17]&1);
    auto value=[&](unsigned reg){return std::bit_cast<float>(registers_[reg]<<8);};
    auto affine=[&](unsigned start,const std::array<float,4>& input){std::array<float,4> result{0,0,0,1};for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col)result[row]+=matrices_[start+col*3+row]*input[col];return result;};
    std::vector<Transformed> vertices;vertices.reserve(count);
    for(unsigned i=0;i<count;++i) {
        unsigned index=0;if(index_kind){index=index_kind==1?kernel_.memory.device_load8(index_address_):read16(index_address_);if(index_address_>UINT32_MAX-index_kind)unsupported("GE index address overflow");index_address_+=index_kind;}
        unsigned stride{};const auto input=vertex(vertex_address_,stride,index);if(!index_kind)vertex_address_+=stride;
        Transformed v;v.position={input.x,input.y,input.z,1};v.u=input.u;v.v=input.v;
        for(unsigned channel=0;channel<4;++channel)v.color[channel]=float((input.color>>(8*channel))&255);
        if(!through) {
            v.position=affine(108,affine(96,v.position));
            if(fogged){
                const float factor=(v.position[2]+value(0xcd))*value(0xce);
                v.fog=std::signbit(factor)?0:(!std::isfinite(factor)||factor>=1)?255:std::floor(factor*256);
            }
            const auto view=v.position;v.position={};
            for(unsigned row=0;row<4;++row)for(unsigned col=0;col<4;++col)v.position[row]+=matrices_[120+col*4+row]*view[col];
            if(textured){
                if(mapping==0){v.u=v.u*value(0x48)+value(0x4a);v.v=v.v*value(0x49)+value(0x4b);}
                else {
                    std::array<float,4> coordinate{input.x,input.y,input.z,1};
                    if(source==1)coordinate={input.u,input.v,0,1};
                    if(source>=2){coordinate={input.nx,input.ny,input.nz,1};if(source==2){const auto length=std::sqrt(coordinate[0]*coordinate[0]+coordinate[1]*coordinate[1]+coordinate[2]*coordinate[2]);if(length)for(unsigned c=0;c<3;++c)coordinate[c]/=length;}}
                    const auto projected=affine(136,coordinate);v.u=projected[0];v.v=projected[1];v.q=projected[2];
                }
                if(!std::isfinite(v.u)||!std::isfinite(v.v)||!std::isfinite(v.q))unsupported("Nonfinite GE generated texture coordinates");
                v.u*=float(1u<<(registers_[0xb8]&15));v.v*=float(1u<<((registers_[0xb8]>>8)&15));
            }
            if(lighting) {
                const auto [primary,secondary]=light(input);
                for(unsigned c=0;c<4;++c)v.color[c]=float((primary>>(8*c))&255);
                for(unsigned c=0;c<3;++c)v.secondary[c]=float((secondary>>(8*c))&255);
            }
        }
        for(float component:v.position)if(!std::isfinite(component))unsupported("Nonfinite GE transformed position");
        vertices.push_back(v);
    }
    const auto clip1=registers_[0xd4],clip2=registers_[0xd5],region1=registers_[0x15],region2=registers_[0x16];
    const int min_x=std::max(int(clip1&1023),int(region1&1023)),min_y=std::max(int((clip1>>10)&1023),int((region1>>10)&1023));
    const int max_x=std::min({int(registers_[0x9d]&0x7ff),int((clip2&1023)+1),int((region2&1023)+1)}),max_y=std::min(int(((clip2>>10)&1023)+1),int(((region2>>10)&1023)+1));
    std::vector<RasterTriangle> prepared;std::uint64_t raster_work=0;
    prepared.reserve(count>=3?(type==3?count/3:count-2):0);
    int batch_x0=max_x,batch_y0=max_y,batch_x1=min_x,batch_y1=min_y;
    auto raster=[&](const Transformed& v0,const Transformed& v1,const Transformed& v2){
        // A triangle clipped against one plane has at most four vertices.
        std::array<Transformed,4> polygon{v0,v1,v2};unsigned polygon_size=3;
        const bool clipping=registers_[0x1c]&1;
        if(!through) {
            for(unsigned axis=0;axis<3;++axis)for(int sign:{-1,1})if(std::all_of(polygon.begin(),polygon.begin()+polygon_size,[&](const auto& v){return sign*v.position[axis]>v.position[3];}))return;
            if(!clipping&&std::any_of(polygon.begin(),polygon.begin()+polygon_size,[](const auto& v){return v.position[3]<=0;}))return;
        }
        // GE clips only the near Z plane. Partial X/Y/far-plane crossings retain their geometry.
        if(!through&&clipping) {
            auto distance=[](const Transformed& v){return v.position[3]+v.position[2];};
            std::array<Transformed,4> output;unsigned output_size=0;auto previous=polygon[polygon_size-1];auto previous_distance=distance(previous);
            for(const auto& next:std::span(polygon).first(polygon_size)) {
                const auto next_distance=distance(next);
                if((previous_distance>=0)!=(next_distance>=0)) {
                    const auto t=previous_distance/(previous_distance-next_distance);Transformed cut;
                    for(unsigned c=0;c<4;++c){cut.position[c]=previous.position[c]+(next.position[c]-previous.position[c])*t;cut.color[c]=previous.color[c]+(next.color[c]-previous.color[c])*t;}
                    for(unsigned c=0;c<3;++c)cut.secondary[c]=previous.secondary[c]+(next.secondary[c]-previous.secondary[c])*t;
                    const int fog_weight=std::clamp(int(std::round(t*256)),0,256);
                    cut.fog=float((int(previous.fog)*(256-fog_weight)+int(next.fog)*fog_weight)>>8);
                    cut.u=previous.u+(next.u-previous.u)*t;cut.v=previous.v+(next.v-previous.v)*t;cut.q=previous.q+(next.q-previous.q)*t;output.at(output_size++)=cut;
                }
                if(next_distance>=0)output.at(output_size++)=next;previous=next;previous_distance=next_distance;
            }
            polygon=output;polygon_size=output_size;
        }
        if(polygon_size<3)return;
        bool invalid_screen=false;
        auto screen=[&](const Transformed& v){
            Screen out;out.color=v.color;out.secondary=v.secondary;out.fog=v.fog;out.invw=through?1.0f:1.0f/v.position[3];out.u=v.u*out.invw;out.v=v.v*out.invw;out.q=v.q*out.invw;
            float x=v.position[0],y=v.position[1];out.z=v.position[2];
            if(!through){x=x*out.invw*value(0x42)+value(0x45);y=y*out.invw*value(0x43)+value(0x46);out.z=out.z*out.invw*value(0x44)+value(0x47);}
            if(!std::isfinite(x)||!std::isfinite(y)||(!through&&(x<0||x>=4096||y<0||y>=4096||(!clipping&&(out.z<0||out.z>=65536))))){invalid_screen=true;return out;}
            if(through&&(std::abs(x)>65536||std::abs(y)>65536))unsupported("GE projected vertex exceeds supported fixed-point range");
            if(!through&&clipping)out.z=std::clamp(out.z,0.0f,65535.0f);
            out.x=static_cast<std::int64_t>(x*16);out.y=static_cast<std::int64_t>(y*16);
            if(!through){out.x-=registers_[0x4c]&0xffff;out.y-=registers_[0x4d]&0xffff;}return out;
        };
        const auto root=screen(polygon.front());
        std::array<Screen,4> projected;for(unsigned i=0;i<polygon_size;++i)projected[i]=screen(polygon[i]);if(invalid_screen)return;
        for(std::size_t i=1;i+1<polygon_size;++i) {
            Screen a=root,b=projected[i],c=projected[i+1];auto area=edge(a,b,c.x,c.y);if(!area)continue;
            if(!triangles)std::cout<<"GE first triangle: xy16="<<a.x<<','<<a.y<<' '<<b.x<<','<<b.y<<' '<<c.x<<','<<c.y<<" area="<<area<<" rgba="<<a.color[0]<<','<<a.color[1]<<','<<a.color[2]<<','<<a.color[3]<<" uv="<<a.u<<','<<a.v<<" z="<<a.z<<" near="<<registers_[0xd6]<<" far="<<registers_[0xd7]<<'\n';
            ++triangles;
            // sceGuFrontFace inverts the public order; screen Y also increases downward.
            if((registers_[0x1d]&1)&&((area>0)!=(bool(registers_[0x9b]&1)))){++culled_triangles;continue;}
            if(area<0){std::swap(b,c);area=-area;}
            const int x0=std::max(min_x,int(std::ceil((std::min({a.x,b.x,c.x})-8)/16.0))),y0=std::max(min_y,int(std::ceil((std::min({a.y,b.y,c.y})-8)/16.0)));
            const int x1=std::min(max_x,int(std::ceil((std::max({a.x,b.x,c.x})-8)/16.0))),y1=std::min(max_y,int(std::ceil((std::max({a.y,b.y,c.y})-8)/16.0)));
            const auto filter=registers_[0xc6];if(textured&&((filter&7)>1||((filter>>8)&7)>1))unsupported("GE mipmapped triangle filtering requires implementation");
            if(x0>=x1||y0>=y1)continue;
            prepared.push_back({a,b,c,area,{x0,y0,x1,y1},v2.color,v2.secondary});raster_work+=std::uint64_t(x1-x0)*(y1-y0);
            batch_x0=std::min(batch_x0,x0);batch_y0=std::min(batch_y0,y0);batch_x1=std::max(batch_x1,x1);batch_y1=std::max(batch_y1,y1);
        }
    };
    if(type==3)for(unsigned i=0;i+2<count;i+=3)raster(vertices[i],vertices[i+1],vertices[i+2]);
    else if(type==4)for(unsigned i=2;i<count;++i){if(i&1)raster(vertices[i-1],vertices[i-2],vertices[i]);else raster(vertices[i-2],vertices[i-1],vertices[i]);}
    else for(unsigned i=2;i<count;++i)raster(vertices[0],vertices[i-1],vertices[i]);
    if(prepared.empty())return;
    raster_rows(batch_y0,batch_y1,batch_x0,batch_x1,[&](int first,int last,RasterCounters& counts){
        for(const auto& item:prepared){
            const auto& a=item.a;const auto& b=item.b;const auto& c=item.c;const auto area=item.area;
            const auto [x0,y0,x1,y1]=item.bounds;const auto filter=registers_[0xc6];
            auto uv=[&](double w0,double w1,double w2){const auto q=w0*a.q+w1*b.q+w2*c.q;if(q<=0)return std::pair{float((1u<<(registers_[0xb8]&15))-1),float((1u<<((registers_[0xb8]>>8)&15))-1)};return std::pair{float((w0*a.u+w1*b.u+w2*c.u)/q),float((w0*a.v+w1*b.v+w2*c.v)/q)};};
            for(int y=std::max(first,y0);y<std::min(last,y1);++y)for(int x=x0;x<x1;++x) {
                const auto px=std::int64_t(x)*16+8,py=std::int64_t(y)*16+8;
                const auto e0=edge(b,c,px,py),e1=edge(c,a,px,py),e2=edge(a,b,px,py);
                if(e0<0||e1<0||e2<0||(e0==0&&!inclusive(b,c))||(e1==0&&!inclusive(c,a))||(e2==0&&!inclusive(a,b)))continue;
                const double w0=double(e0)/area,w1=double(e1)/area,w2=double(e2)/area;
                const auto z=float(w0*a.z+w1*b.z+w2*c.z);
                if(!through&&(z<float(registers_[0xd6]&0xffff)||z>float(registers_[0xd7]&0xffff)))continue;
                unsigned color=0;
                for(unsigned channel=0;channel<4;++channel){const auto component=(registers_[0x50]&1)?float(w0*a.color[channel]+w1*b.color[channel]+w2*c.color[channel]):item.flat_color[channel];color|=unsigned(std::clamp(component,0.0f,255.0f))<<(8*channel);}
                if(textured) {
                    const auto [u,v]=uv(w0,w1,w2);
                    bool linear=(filter&1)!=0;
                    // Derivatives cannot change the sampler when min/mag filters agree.
                    if(((filter^(filter>>8))&1)!=0){
                        const auto [ux,vx]=uv(w0+double(-(c.y-b.y)*16)/area,w1+double(-(a.y-c.y)*16)/area,w2+double(-(b.y-a.y)*16)/area);
                        const auto [uy,vy]=uv(w0+double((c.x-b.x)*16)/area,w1+double((a.x-c.x)*16)/area,w2+double((b.x-a.x)*16)/area);
                        const bool minifying=std::max(std::max(std::max(std::abs(ux-u),std::abs(vx-v)),std::abs(uy-u)),std::abs(vy-v))>1;
                        linear=((filter>>(minifying?0:8))&1)!=0;
                    }
                    color=shade(color,u,v,linear);
                }
                if(lighting&&(registers_[0x5e]&1)) {
                    unsigned result=color&0xff000000;
                    const auto multiplier=textured&&(registers_[0xc9]&0x10000)?2:1;
                    for(unsigned channel=0;channel<3;++channel){const auto secondary=(registers_[0x50]&1)?float(w0*a.secondary[channel]+w1*b.secondary[channel]+w2*c.secondary[channel]):item.flat_secondary[channel];result|=std::min(255u,((color>>(8*channel))&255)+unsigned(std::clamp(secondary,0.0f,255.0f))*multiplier)<<(8*channel);}color=result;
                }
                const unsigned fog=fogged?unsigned(std::clamp(w0*a.fog+w1*b.fog+w2*c.fog,0.0,255.0)):255;
                fragment(counts,x,y,z,color,fog);
            }
        }
    },raster_work);
}
}
