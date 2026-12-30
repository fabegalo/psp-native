#include "psp_ge.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <iostream>
#include <span>
#include <tuple>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pspnative {
namespace {
using Channels=std::array<float,4>;
// At max level zero both mip samples coincide. Bit zero still selects
// nearest vs linear within that level. Modes 2 and 3 are reserved.
// Min filters 2 and 3 are undefined; magnification has no mip selection.
bool supported_filter(unsigned filter){
    return (filter&6)!=2&&((filter>>8)&7)<=1;
}
inline unsigned vertex_color(const Channels& c){
    unsigned result=0;
    for(unsigned i=0;i<4;++i)result|=unsigned(std::min(std::max(c[i],0.0f),255.0f))<<(8*i);
    return result;
}
inline unsigned interpolate_color(const Channels& a,const Channels& b,const Channels& c,double w0,double w1,double w2){
#if defined(_M_X64) || defined(__x86_64__)
    // Two channels per double-precision operation, with the same order of
    // additions and the same rounding to float before clamping as scalar.
    const auto av=_mm_loadu_ps(a.data()),bv=_mm_loadu_ps(b.data()),cv=_mm_loadu_ps(c.data());
    auto pair=[&](__m128 x,__m128 y,__m128 z){
        const auto p=_mm_mul_pd(_mm_set1_pd(w0),_mm_cvtps_pd(x));
        const auto q=_mm_mul_pd(_mm_set1_pd(w1),_mm_cvtps_pd(y));
        const auto r=_mm_mul_pd(_mm_set1_pd(w2),_mm_cvtps_pd(z));
        return _mm_cvtpd_ps(_mm_add_pd(_mm_add_pd(p,q),r));
    };
    const auto lo=pair(av,bv,cv),hi=pair(_mm_movehl_ps(av,av),_mm_movehl_ps(bv,bv),_mm_movehl_ps(cv,cv));
    const auto rgba=_mm_min_ps(_mm_max_ps(_mm_movelh_ps(lo,hi),_mm_setzero_ps()),_mm_set1_ps(255.0f));
    const auto words=_mm_packs_epi32(_mm_cvttps_epi32(rgba),_mm_setzero_si128());
    return _mm_cvtsi128_si32(_mm_packus_epi16(words,words));
#else
    Channels values;
    for(unsigned i=0;i<4;++i)values[i]=float(w0*a[i]+w1*b[i]+w2*c[i]);
    return vertex_color(values);
#endif
}
template<class Screen>std::int64_t edge(const Screen& a,const Screen& b,std::int64_t x,std::int64_t y){return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);}
#if defined(_M_X64) || defined(__x86_64__)
// Two attributes per double-precision operation: ((w0*a+w1*b)+w2*c) in each lane, the scalar order and rounding.
inline __m128d weigh(__m128d w0,__m128d w1,__m128d w2,__m128d a,__m128d b,__m128d c){
    return _mm_add_pd(_mm_add_pd(_mm_mul_pd(w0,a),_mm_mul_pd(w1,b)),_mm_mul_pd(w2,c));
}
inline __m128d widen(float x,float y){return _mm_cvtps_pd(_mm_setr_ps(x,y,0.0f,0.0f));}
#endif
template<class Screen>bool inclusive(const Screen& a,const Screen& b){return b.y<a.y||(b.y==a.y&&b.x>a.x);}
// Pixel rectangle the scissor and drawing region leave writable: min x, min y, max x, max y (exclusive).
std::array<int,4> scissor(const unsigned* r){
    const auto clip1=r[0xd4],clip2=r[0xd5],region1=r[0x15],region2=r[0x16];
    return {std::max(int(clip1&1023),int(region1&1023)),std::max(int((clip1>>10)&1023),int((region1>>10)&1023)),
        std::min({int(r[0x9d]&0x7ff),int((clip2&1023)+1),int((region2&1023)+1)}),std::min(int(((clip2>>10)&1023)+1),int(((region2>>10)&1023)+1))};
}
}
GeServices::Bounds GeServices::build(const DrawContext& c,Carry& carry,unsigned type,unsigned count,const std::uint16_t* indices,const std::uint8_t* run,unsigned run_stride,
    unsigned lowest,unsigned vertex_address,Scratch& s,std::vector<RasterTriangle>& out,std::uint64_t& triangle_count,std::uint64_t& culled,
    std::vector<RasterLine>* lines,const Vertex* mesh,std::vector<std::uint32_t>* rows) {
    const unsigned* r=c.r;
    const bool through=r[0x12]&(1u<<23),textured=!(r[0xd3]&1)&&(r[0x1e]&1);
    const bool fogged=!through&&(r[0x1f]&1);
    const auto mapping=r[0xc0]&3,source=(r[0xc0]>>8)&3;
    const bool lighting=!through&&(r[0x17]&1);
    auto value=[&](unsigned reg){return std::bit_cast<float>(r[reg]<<8);};
    auto affine=[&](unsigned start,const std::array<float,4>& input){std::array<float,4> result{0,0,0,1};for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col)result[row]+=c.m[start+col*3+row]*input[col];return result;};
    auto& vertices=s.vertices;vertices.clear();vertices.reserve(count);
    LightCache light_cache;
    // Indexed draws transform each distinct vertex once: the result depends only on its bytes and this draw's
    // registers, and first occurrences keep draw order, so values and errors match decoding every index.
    auto& order=s.order;order.clear();
    if(indices&&!++s.generation){std::fill(s.stamps.begin(),s.stamps.end(),0u);s.generation=1;}
    unsigned decoded_last=UINT32_MAX;  // index whose decoding last set the carried uv/normal state
    for(unsigned i=0;i<count;++i) {
        unsigned index=0;
        if(indices){
            index=indices[i];
            if(s.stamps[index]==s.generation){order.push_back(s.slots[index]);continue;}
            s.stamps[index]=s.generation;s.slots[index]=unsigned(vertices.size());order.push_back(s.slots[index]);decoded_last=index;
        }
        unsigned stride{};const auto input=mesh?mesh[i]:vertex(c,carry,vertex_address,stride,index,run?run+std::size_t(indices?index-lowest:i)*run_stride:nullptr);if(!indices)vertex_address+=stride;
        Transformed v;v.position={input.x,input.y,input.z,1};v.u=input.u;v.v=input.v;
        // Keep the index and strip parity, but never interpolate or project a
        // nonfinite endpoint. Attribute carry was already updated by vertex().
        if(!through&&(!finite(input.x)||!finite(input.y)||!finite(input.z))){
            v.outside=Transformed::invalid_position;
            vertices.push_back(v);
            continue;
        }
        for(unsigned channel=0;channel<4;++channel)v.color[channel]=float((input.color>>(8*channel))&255);
        if(!through) {
            v.position=affine(108,affine(96,v.position));
            if(fogged){
                const float factor=(v.position[2]+value(0xcd))*value(0xce);
                v.fog=std::signbit(factor)?0:(!finite(factor)||factor>=1)?255:std::floor(factor*256);
            }
            const auto view=v.position;v.position={};
            for(unsigned row=0;row<4;++row)for(unsigned col=0;col<4;++col)v.position[row]+=c.m[120+col*4+row]*view[col];
            const bool shade=textured&&mapping==2;
            if(lighting||shade) {
                const auto [primary,secondary]=light(c,input,light_cache,shade?&v:nullptr);
                if(lighting){
                    for(unsigned k=0;k<4;++k)v.color[k]=float((primary>>(8*k))&255);
                    for(unsigned k=0;k<3;++k)v.secondary[k]=float((secondary>>(8*k))&255);
                }
            }
            if(textured){
                if(mapping==0){v.u=v.u*value(0x48)+value(0x4a);v.v=v.v*value(0x49)+value(0x4b);}
                else if(mapping==1){
                    std::array<float,4> coordinate{input.x,input.y,input.z,1};
                    if(source==1)coordinate={input.u,input.v,0,1};
                    if(source>=2){coordinate={input.nx,input.ny,input.nz,1};if(source==2){const auto length=std::sqrt(coordinate[0]*coordinate[0]+coordinate[1]*coordinate[1]+coordinate[2]*coordinate[2]);if(length)for(unsigned k=0;k<3;++k)coordinate[k]/=length;}}
                    const auto projected=affine(136,coordinate);v.u=projected[0];v.v=projected[1];v.q=projected[2];
                }
                if(!finite(v.q))fail(c,"Nonfinite GE texture projection divisor");
                v.u*=float(1u<<(r[0xb8]&15));v.v*=float(1u<<((r[0xb8]>>8)&15));
            }
        }
        for(float component:v.position)if(!finite(component))fail(c,"Nonfinite GE transformed position");
        if(!through)for(unsigned axis=0;axis<3;++axis)v.outside|=unsigned(v.position[axis]>v.position[3])<<(2*axis)|unsigned(-v.position[axis]>v.position[3])<<(2*axis+1);
        vertices.push_back(v);
    }
    // Decoding every index would leave the last one's attributes carried into the next draw.
    if(indices&&count&&indices[count-1]!=decoded_last){unsigned stride{};const auto index=indices[count-1];vertex(c,carry,vertex_address,stride,index,run?run+std::size_t(index-lowest)*run_stride:nullptr);}
    auto at=[&](unsigned i)->const Transformed&{return vertices[indices?order[i]:i];};
    const auto [min_x,min_y,max_x,max_y]=scissor(r);
    out.reserve(out.size()+(count>=3?(type==3?count/3:count-2):0));
    Bounds bounds{max_x,max_y,min_x,min_y,0};
    // Strip and fan triangles share vertices; unclipped triangles project each vertex once per draw.
    auto& screen_cache=s.screens;auto& screen_states=s.screen_states;
    screen_cache.resize(vertices.size());screen_states.assign(vertices.size(),0);
    const bool clipping=r[0x1c]&1;bool invalid_screen=false;
    auto screen=[&](const Transformed& v){
        Screen out;out.color=v.color;out.secondary=v.secondary;out.fog=v.fog;out.invw=through?1.0f:1.0f/v.position[3];out.u=v.u*out.invw;out.v=v.v*out.invw;out.q=v.q*out.invw;
        float x=v.position[0],y=v.position[1];out.z=v.position[2];
        if(!through){x=x*out.invw*value(0x42)+value(0x45);y=y*out.invw*value(0x43)+value(0x46);out.z=out.z*out.invw*value(0x44)+value(0x47);}
        if(!finite(x)||!finite(y)||(!through&&(x<0||x>=4096||y<0||y>=4096||(!clipping&&(out.z<0||out.z>=65536))))){invalid_screen=true;return out;}
        if(through&&(std::abs(x)>65536||std::abs(y)>65536))fail(c,"GE projected vertex exceeds supported fixed-point range");
        if(!through&&clipping)out.z=std::clamp(out.z,0.0f,65535.0f);
        out.x=static_cast<std::int64_t>(x*16);out.y=static_cast<std::int64_t>(y*16);
        if(!through){out.x-=r[0x4c]&0xffff;out.y-=r[0x4d]&0xffff;}return out;
    };
    // One screen triangle; `last` gives the flat color, and a sprite has no facing to cull.
    auto emit=[&](const Screen& a,Screen b,Screen d,const Transformed& last,bool faced){
        auto area=edge(a,b,d.x,d.y);if(!area)return;
        if(c.live&&!triangle_count)std::cout<<"GE first triangle: xy16="<<a.x<<','<<a.y<<' '<<b.x<<','<<b.y<<' '<<d.x<<','<<d.y<<" area="<<area<<" rgba="<<a.color[0]<<','<<a.color[1]<<','<<a.color[2]<<','<<a.color[3]<<" uv="<<a.u<<','<<a.v<<" z="<<a.z<<" near="<<r[0xd6]<<" far="<<r[0xd7]<<'\n';
        ++triangle_count;
        // sceGuFrontFace inverts the public order; screen Y also increases downward.
        if(faced&&!(r[0xd3]&1)&&(r[0x1d]&1)&&((area>0)!=(bool(r[0x9b]&1)))){++culled;return;}
        if(area<0){std::swap(b,d);area=-area;}
        // Pairwise min/max: MSVC sends initializer lists through its vectorized dispatcher, per triangle.
        const int x0=std::max(min_x,int(std::ceil((std::min(a.x,std::min(b.x,d.x))-8)/16.0))),y0=std::max(min_y,int(std::ceil((std::min(a.y,std::min(b.y,d.y))-8)/16.0)));
        const int x1=std::min(max_x,int(std::ceil((std::max(a.x,std::max(b.x,d.x))-8)/16.0))),y1=std::min(max_y,int(std::ceil((std::max(a.y,std::max(b.y,d.y))-8)/16.0)));
        const auto filter=r[0xc6];if(textured&&!supported_filter(filter))fail(c,"GE triangle texture filter is undefined");
        if(x0>=x1||y0>=y1)return;
        out.push_back({a,b,d,area,{x0,y0,x1,y1},last.color,last.secondary});if(rows)rows->push_back(packed_rows(y0,y1));bounds.work+=std::uint64_t(x1-x0)*(y1-y0);
        bounds.x0=std::min(bounds.x0,x0);bounds.y0=std::min(bounds.y0,y0);bounds.x1=std::max(bounds.x1,x1);bounds.y1=std::max(bounds.y1,y1);
    };
    auto raster=[&](const Transformed& v0,const Transformed& v1,const Transformed& v2){
        if((v0.outside|v1.outside|v2.outside)&Transformed::invalid_position)return;
        // A triangle clipped against one plane has at most four vertices.
        std::array<Transformed,4> polygon{v0,v1,v2};unsigned polygon_size=3;
        if(!through) {
            if(v0.outside&v1.outside&v2.outside)return;  // all three lie beyond one plane
            if(!clipping&&std::any_of(polygon.begin(),polygon.begin()+polygon_size,[](const auto& v){return v.position[3]<=0;}))return;
        }
        // GE clips only the near Z plane. Partial X/Y/far-plane crossings retain their geometry.
        auto distance=[](const Transformed& v){return v.position[3]+v.position[2];};
        // With every distance >=0 (NaN fails) the pass below reproduces the polygon unchanged.
        const bool clipped=!through&&clipping&&!(distance(v0)>=0&&distance(v1)>=0&&distance(v2)>=0);
        if(clipped) {
            std::array<Transformed,4> output;unsigned output_size=0;auto previous=polygon[polygon_size-1];auto previous_distance=distance(previous);
            for(const auto& next:std::span(polygon).first(polygon_size)) {
                const auto next_distance=distance(next);
                if((previous_distance>=0)!=(next_distance>=0)) {
                    const auto t=previous_distance/(previous_distance-next_distance);Transformed cut;
                    for(unsigned k=0;k<4;++k){cut.position[k]=previous.position[k]+(next.position[k]-previous.position[k])*t;cut.color[k]=previous.color[k]+(next.color[k]-previous.color[k])*t;}
                    for(unsigned k=0;k<3;++k)cut.secondary[k]=previous.secondary[k]+(next.secondary[k]-previous.secondary[k])*t;
                    const int fog_weight=std::clamp(int(std::round(t*256)),0,256);
                    cut.fog=float((int(previous.fog)*(256-fog_weight)+int(next.fog)*fog_weight)>>8);
                    cut.u=previous.u+(next.u-previous.u)*t;cut.v=previous.v+(next.v-previous.v)*t;cut.q=previous.q+(next.q-previous.q)*t;output.at(output_size++)=cut;
                }
                if(next_distance>=0)output.at(output_size++)=next;previous=next;previous_distance=next_distance;
            }
            polygon=output;polygon_size=output_size;
        }
        if(polygon_size<3)return;
        invalid_screen=false;
        std::array<Screen,4> projected;
        if(clipped)for(unsigned i=0;i<polygon_size;++i)projected[i]=screen(polygon[i]);
        else {
            const std::array<const Transformed*,3> corners{&v0,&v1,&v2};
            for(unsigned i=0;i<3;++i) {
                const auto index=std::size_t(corners[i]-vertices.data());auto& state=screen_states[index];
                if(!state){const bool earlier=invalid_screen;invalid_screen=false;screen_cache[index]=screen(*corners[i]);state=invalid_screen?2:1;invalid_screen=earlier;}
                invalid_screen|=state==2;projected[i]=screen_cache[index];
            }
        }
        if(invalid_screen)return;
        for(std::size_t i=1;i+1<polygon_size;++i)emit(projected[0],projected[i],projected[i+1],v2,true);
    };
    if(type<3){
        // Lines clip only at the near plane and are dropped whole when either end leaves the screen range.
        auto segment=[&](const Transformed& v0,const Transformed& v1){
            if((v0.outside|v1.outside)&Transformed::invalid_position)return;
            Transformed p=v0,q=v1;
            if(!through){
                if(v0.outside&v1.outside)return;
                if(!clipping&&(v0.position[3]<=0||v1.position[3]<=0))return;
                const float d0=v0.position[3]+v0.position[2],d1=v1.position[3]+v1.position[2];
                if(clipping&&!(d0>=0&&d1>=0)){
                    if(!(d0>=0)&&!(d1>=0))return;
                    const float t=d0/(d0-d1);Transformed cut;
                    for(unsigned k=0;k<4;++k){cut.position[k]=v0.position[k]+(v1.position[k]-v0.position[k])*t;cut.color[k]=v0.color[k]+(v1.color[k]-v0.color[k])*t;}
                    for(unsigned k=0;k<3;++k)cut.secondary[k]=v0.secondary[k]+(v1.secondary[k]-v0.secondary[k])*t;
                    cut.fog=v0.fog+(v1.fog-v0.fog)*t;cut.u=v0.u+(v1.u-v0.u)*t;cut.v=v0.v+(v1.v-v0.v)*t;cut.q=v0.q+(v1.q-v0.q)*t;
                    (d0>=0?q:p)=cut;
                }
            }
            invalid_screen=false;const auto a=screen(p),b=screen(q);if(invalid_screen)return;
            lines->push_back({a,b,v1.color,v1.secondary});
        };
        if(type==1)for(unsigned i=0;i+1<count;i+=2)segment(at(i),at(i+1));
        else for(unsigned i=1;i<count;++i)segment(at(i-1),at(i));
        return bounds;
    }
    // A transformed sprite is the upright rectangle between its two projected corners, one inside the near plane at
    // least by each: the second gives its depth, color and fog, and the texture runs across it without perspective.
    if(type==6){
        for(unsigned i=0;i+1<count;i+=2){
            const auto& v0=at(i);const auto& v1=at(i+1);
            if((v0.outside|v1.outside)&Transformed::invalid_position||v0.outside&v1.outside)continue;
            if(!through&&(v0.position[3]<=0||v1.position[3]<=0||(clipping&&(v0.position[3]+v0.position[2]<0||v1.position[3]+v1.position[2]<0))))continue;
            invalid_screen=false;auto a=screen(v0),b=screen(v1);if(invalid_screen)continue;
            for(auto* corner:{&a,&b}){const auto q=corner->q;corner->u/=q;corner->v/=q;corner->q=1;}
            a.z=b.z;a.color=b.color;a.secondary=b.secondary;a.fog=b.fog;a.invw=b.invw;
            auto right=b,below=b;right.y=a.y;right.v=a.v;below.x=a.x;below.u=a.u;
            emit(a,right,b,v1,false);emit(a,b,below,v1,false);
        }
        return bounds;
    }
    if(type==3)for(unsigned i=0;i+2<count;i+=3)raster(at(i),at(i+1),at(i+2));
    else if(type==4)for(unsigned i=2;i<count;++i){if(i&1)raster(at(i-1),at(i-2),at(i));else raster(at(i-2),at(i-1),at(i));}
    else for(unsigned i=2;i<count;++i)raster(at(0),at(i-1),at(i));
    return bounds;
}
void GeServices::geometry_jobs(void* context,int begin,int end,RasterCounters&){
    auto& self=*static_cast<GeServices*>(context);
    // Lanes (and the machine thread when it claims draws) keep their own working storage.
    static thread_local Scratch scratch;
    auto& draws=self.deferred_[self.geometry_arena_];
    for(int i=begin;i<end;++i){
        auto& d=draws[self.geometry_first_+i];auto carry=d.carry;
        d.triangles.clear();d.rows.clear();d.triangle_count=d.culled=0;
        d.bounds=self.build({d.state->registers.data(),d.matrices.data(),d.layout,false},carry,d.type,d.count,d.indices.empty()?nullptr:d.indices.data(),
            d.run,d.run_stride,d.lowest,0,scratch,d.triangles,d.triangle_count,d.culled,nullptr,nullptr,&d.rows);
    }
}
void GeServices::geometry_rows(void* context,int& first,int& last){
    // Rows of the transformed draws join those of the batch's other jobs; an empty union rasterizes nothing.
    auto& self=*static_cast<GeServices*>(context);const auto& draws=self.deferred_[self.geometry_arena_];
    for(std::size_t i=0;i<self.geometry_count_;++i){const auto& d=draws[self.geometry_first_+i];if(!d.triangles.empty()){first=std::min(first,d.bounds.y0);last=std::max(last,d.bounds.y1);}}
    if(first>=last)first=last=0;
    self.narrow_deferred_rows();
}
void GeServices::narrow_deferred_rows(){
    // A deferred job covered its scissor rows until its geometry was known; rows outside its triangles' hull draw
    // nothing, so the lanes skip the job there instead of scanning its triangles.
    if(!geometry_batch_)return;
    auto& jobs=*geometry_batch_;const auto& draws=deferred_[geometry_arena_];
    for(std::size_t i=0;i<geometry_count_;++i){
        const auto& d=draws[geometry_first_+i];auto& job=jobs[d.job];
        if(d.triangles.empty())job.first=job.last=0;else{job.first=std::max(job.first,d.bounds.y0);job.last=std::min(job.last,d.bounds.y1);}
    }
}
GeServices::Bounds GeServices::finish_geometry(unsigned arena){
    Bounds rows{0,INT_MAX,0,INT_MIN,0};
    auto& draws=deferred_[arena];
    for(auto i=deferred_pending_[arena];i<deferred_used_[arena];++i){
        const auto& d=draws[i];triangles+=d.triangle_count;culled_triangles+=d.culled;
        if(!d.triangles.empty()){rows.y0=std::min(rows.y0,d.bounds.y0);rows.y1=std::max(rows.y1,d.bounds.y1);rows.work+=d.bounds.work;}
    }
    deferred_pending_[arena]=deferred_used_[arena];
    return rows;
}
// Patches evaluate in object space, before the regular projection and clip.
// Positions, texture coordinates and vertex colors follow the same basis.
void GeServices::check_patch(const char* kind){
    const auto type=registers_[0x12];
    // Lit patches generate their normals, so control points with their own normals and patch
    // culling (PCE, 0x26) are not modelled.
    if((registers_[0x37]&3)||(registers_[0xd3]&1)||(type&0x60)||
       (registers_[0x26]&1)||((type>>11)&3)==3)
        unsupported(std::string("Unsupported GE ")+kind+" layout "+psprecomp::hex32(type)+" division "+
                    psprecomp::hex32(registers_[0x36])+" primitive "+psprecomp::hex32(registers_[0x37]));
}
std::vector<GeServices::Vertex> GeServices::patch_controls(unsigned count){
    const auto context=live_context();
    const auto index_kind=(registers_[0x12]>>11)&3;
    std::vector<Vertex> controls(count);
    for(auto& point:controls){
        unsigned stride{},index=0;
        if(index_kind){
            hazard(index_address_,index_kind);
            index=index_kind==1?kernel_.memory.device_load8(index_address_):read16(index_address_);
            if(index_address_>UINT32_MAX-index_kind)unsupported("GE index address overflow");
            index_address_+=index_kind;
        }
        point=vertex(context,carry_,vertex_address_,stride,index);
        if(!index_kind)vertex_address_+=stride;
    }
    return controls;
}
namespace {
// Weighted sum of four control points (positions, UVs and RGBA channels).
// Templates on the vertex type: GeServices::Vertex is private to the service.
template<class V> V blend_points(const V* const* points,const float* weights,unsigned count){
    V out{};float color[4]{};
    for(unsigned k=0;k<count;++k){
        const auto& p=*points[k];const float w=weights[k];
        out.x+=w*p.x;out.y+=w*p.y;out.z+=w*p.z;out.u+=w*p.u;out.v+=w*p.v;
        for(unsigned ch=0;ch<4;++ch)color[ch]+=w*float((p.color>>(8*ch))&255);
    }
    for(unsigned ch=0;ch<4;++ch)out.color|=unsigned(std::clamp(std::lround(color[ch]),0l,255l))<<(8*ch);
    return out;
}
// Basis weights of a cubic patch direction sampled `steps` times per segment:
// each sample gives its first control index and four weights.
// `param` is the global patch parameter (one unit per patch), used as the texture
// coordinate when the control points carry none; `slope` holds the basis derivatives
// that give lit patches their generated normals.
struct PatchSamples {std::vector<unsigned> first;std::vector<std::array<float,4>> weights,slope;std::vector<float> param;};
PatchSamples bezier_samples(unsigned controls,unsigned steps){
    PatchSamples out;
    for(unsigned segment=0;segment+3<controls;segment+=3)for(unsigned i=segment?1:0;i<=steps;++i){
        const float t=float(i)/float(steps),s=1-t;
        out.first.push_back(segment);out.weights.push_back({s*s*s,3*t*s*s,3*t*t*s,t*t*t});out.param.push_back(float(segment/3)+t);
        out.slope.push_back({-3*s*s,3*s*s-6*t*s,6*t*s-3*t*t,3*t*t});
    }
    return out;
}
// Uniform cubic B-spline over `controls` points (controls-3 segments). Edge type bit 0
// clamps the start knots and bit 1 the end knots ("open" edges interpolate the end point).
PatchSamples spline_samples(unsigned controls,unsigned edges,unsigned steps){
    const int n=int(controls),segments=n-3;
    std::vector<float> knot(controls+4);
    for(int i=0;i<n+4;++i)knot[i]=float(i-3);
    if(edges&1)for(int i=0;i<3;++i)knot[i]=0;
    if(edges&2)for(int i=n+1;i<n+4;++i)knot[i]=float(segments);
    PatchSamples out;
    for(int segment=0;segment<segments;++segment)for(unsigned i=segment?1:0;i<=steps;++i){
        const float x=float(segment)+float(i)/float(steps);
        const int k=std::min(segment+3,n-1);  // knot span [knot[k], knot[k+1])
        float basis[4]{1},left[4]{},right[4]{},quadratic[3]{};
        for(int j=1;j<=3;++j){
            if(j==3)std::copy_n(basis,3,quadratic);
            left[j]=x-knot[k+1-j];right[j]=knot[k+j]-x;float saved=0;
            for(int r=0;r<j;++r){
                const float temp=basis[r]/(right[r+1]+left[j-r]);
                basis[r]=saved+right[r+1]*temp;saved=left[j-r]*temp;
            }
            basis[j]=saved;
        }
        out.first.push_back(unsigned(k-3));out.weights.push_back({basis[0],basis[1],basis[2],basis[3]});out.param.push_back(x);
        // C'(x) = sum 3 N(i,2)(x) (P(i) - P(i-1)) / (t(i+3) - t(i)) over the span's quadratic basis; clamped
        // knots give zero-length intervals, whose terms vanish.
        std::array<float,4> slope{};
        for(int m=0;m<3;++m){
            const int i=k-2+m;const float span=knot[i+3]-knot[i];
            if(span<=0)continue;
            const float term=3*quadratic[m]/span;slope[m+1]+=term;slope[m]-=term;
        }
        out.slope.push_back(slope);
    }
    return out;
}
// Lit patches take normals from the surface: cross(dP/du, dP/dv), normalized and reversed when the
// patch facing (register 0x38) selects the other side.
template<class V> std::vector<V> evaluate_patch(const std::vector<V>& controls,unsigned width,
                                                const PatchSamples& u,const PatchSamples& v,bool generate_uv,int normals=0){
    std::vector<V> grid;grid.reserve(u.first.size()*v.first.size());
    for(std::size_t j=0;j<v.first.size();++j)for(std::size_t i=0;i<u.first.size();++i){
        const V* points[16];float weights[16];
        for(unsigned b=0;b<4;++b)for(unsigned a=0;a<4;++a){
            points[b*4+a]=&controls[(v.first[j]+b)*width+u.first[i]+a];
            weights[b*4+a]=u.weights[i][a]*v.weights[j][b];
        }
        grid.push_back(blend_points(points,weights,16));
        if(generate_uv){grid.back().u=u.param[i];grid.back().v=v.param[j];}
        if(normals){
            float du[3]{},dv[3]{};
            for(unsigned b=0;b<4;++b)for(unsigned a=0;a<4;++a){
                const auto& p=*points[b*4+a];const float wu=u.slope[i][a]*v.weights[j][b],wv=u.weights[i][a]*v.slope[j][b];
                du[0]+=wu*p.x;du[1]+=wu*p.y;du[2]+=wu*p.z;dv[0]+=wv*p.x;dv[1]+=wv*p.y;dv[2]+=wv*p.z;
            }
            float n[3]{du[1]*dv[2]-du[2]*dv[1],du[2]*dv[0]-du[0]*dv[2],du[0]*dv[1]-du[1]*dv[0]};
            const float length=std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);
            const float scale=length>0?float(normals)/length:0;
            grid.back().nx=n[0]*scale;grid.back().ny=n[1]*scale;grid.back().nz=n[2]*scale;
        }
    }
    return grid;
}
}
void GeServices::patch_mesh(const std::vector<Vertex>& grid,unsigned columns,unsigned rows){
    std::vector<Vertex> strip(columns*2);
    for(unsigned j=1;j<rows;++j){
        for(unsigned i=0;i<columns;++i){strip[2*i]=grid[(j-1)*columns+i];strip[2*i+1]=grid[j*columns+i];}
        geometry(4,unsigned(strip.size()),strip.data());
    }
}
// Patch divisions (0x36) are bytes, and zero draws as one (PPSSPP's behaviour reference). The original browser
// overflows one: an unsized toolbar element, 65535 pixels wide at 128 per division, wholly outside the drawing range.
static unsigned patch_steps(unsigned division){return std::max(1u,division&255);}
// Cubic tensor-product Bezier patches share a control row/column every three points.
void GeServices::bezier(unsigned value) {
    const unsigned width=value&255,height=(value>>8)&255;
    if(width<4||height<4||(width-1)%3||(height-1)%3)
        unsupported("Unsupported GE Bezier size "+psprecomp::hex32(value));
    check_patch("Bezier");
    prepare_raster_memory();
    ++draws;
    const auto controls=patch_controls(width*height);
    const auto u=bezier_samples(width,patch_steps(registers_[0x36])),v=bezier_samples(height,patch_steps(registers_[0x36]>>8));
    patch_mesh(evaluate_patch(controls,width,u,v,!(registers_[0x12]&3),patch_normals()),unsigned(u.first.size()),unsigned(v.first.size()));
}
// Command 0x06: u/v counts in bits 0-15, u/v edge types in bits 16-19.
void GeServices::spline(unsigned value) {
    const unsigned width=value&255,height=(value>>8)&255;
    if(width<4||height<4)unsupported("Unsupported GE spline size "+psprecomp::hex32(value));
    check_patch("spline");
    prepare_raster_memory();
    ++draws;
    const auto controls=patch_controls(width*height);
    const auto u=spline_samples(width,(value>>16)&3,patch_steps(registers_[0x36])),v=spline_samples(height,(value>>18)&3,patch_steps(registers_[0x36]>>8));
    patch_mesh(evaluate_patch(controls,width,u,v,!(registers_[0x12]&3),patch_normals()),unsigned(u.first.size()),unsigned(v.first.size()));
}
void GeServices::geometry(unsigned type,unsigned count,const Vertex* mesh) {
    const bool clear=registers_[0xd3]&1;
    const bool through=registers_[0x12]&(1u<<23),textured=!clear&&(registers_[0x1e]&1);
    // An evaluated patch mesh is already in drawing order; its control points consumed the indices.
    const auto index_kind=mesh?0u:(registers_[0x12]>>11)&3;
    if(index_kind==3)unsupported("Reserved GE index format");
    if(!clear&&(registers_[0x25]&1))unsupported("GE antialiased geometry requires implementation");
    const bool fogged=!through&&(registers_[0x1f]&1);
    const auto mapping=registers_[0xc0]&3;
    if(!through&&textured&&mapping==3)unsupported("Unsupported GE texture mapping mode 3");
    const bool lighting=!through&&(registers_[0x17]&1);
    // Direct mode checks a draw's vertices as one run and decodes them from one live pointer.
    const std::uint8_t* run=nullptr;unsigned run_stride=0;
    VertexLayout layout;
    if(mesh)layout=vertex_layout();
    else if(!index_kind&&count){
        layout=vertex_layout();run_stride=layout.stride;const auto bytes=std::uint64_t(count)*run_stride;
        if(vertex_address_+bytes-1<=UINT32_MAX&&kernel_.memory.contains(vertex_address_,bytes))run=checked_run(vertex_snapshot_,vertex_address_,unsigned(bytes));
    }
    static thread_local std::vector<std::uint16_t> indices;
    unsigned lowest=UINT32_MAX,highest=0;
    if(index_kind&&count){
        indices.resize(count);
        const std::uint8_t* index_run=nullptr;const auto index_bytes=std::uint64_t(count)*index_kind;
        if(index_address_+index_bytes<=UINT32_MAX&&kernel_.memory.contains(index_address_,index_bytes))index_run=checked_run(index_snapshot_,index_address_,unsigned(index_bytes));
        for(unsigned i=0;i<count;++i){
            if(index_run)indices[i]=index_kind==1?index_run[i]:std::uint16_t(index_run[2*i]|(index_run[2*i+1]<<8));
            else {hazard(index_address_,index_kind);indices[i]=index_kind==1?kernel_.memory.device_load8(index_address_):read16(index_address_);if(index_address_>UINT32_MAX-index_kind)unsupported("GE index address overflow");}
            index_address_+=index_kind;lowest=std::min<unsigned>(lowest,indices[i]);highest=std::max<unsigned>(highest,indices[i]);
        }
        // One checked run spans every referenced vertex when that range is contiguous and valid.
        layout=vertex_layout();run_stride=layout.stride;const auto first=std::uint64_t(vertex_address_)+std::uint64_t(lowest)*run_stride,bytes=std::uint64_t(highest-lowest+1)*run_stride;
        if(first+bytes-1<=UINT32_MAX&&kernel_.memory.contains(unsigned(first),bytes))run=checked_run(vertex_snapshot_,unsigned(first),unsigned(bytes));
    }
    const DrawContext live{registers_.data(),matrices_.data(),layout,true};
    const bool gouraud=!clear&&(registers_[0x50]&1),secondary_color=lighting&&(registers_[0x5e]&1);
    const float near_z=float(registers_[0xd6]&0xffff),far_z=float(registers_[0xd7]&0xffff);
    const unsigned filter=registers_[0xc6],multiplier=textured&&(registers_[0xc9]&0x10000)?2:1;
    // A constant level that is not positive always magnifies level 0. Only level mode 0 depends on the texel step.
    const bool magnified=magnifies(registers_[0xc8]);
    const bool lod=textured&&!magnified&&((registers_[0xc2]&0x70000)||(registers_[0xc8]&0xff0003));
    const bool derivatives=textured&&!magnified&&(lod?!(registers_[0xc8]&3):((filter^(filter>>8))&1)!=0);
    const std::pair<float,float> behind_q{float((1u<<(registers_[0xb8]&15))-1),float((1u<<((registers_[0xb8]>>8)&15))-1)};
    // Rasterizes triangles [first_triangle, last_triangle) of `arena` (clamped to the ones it holds when the job runs).
    // `apart`: no pixel reads another's writes (independent_rows), so several can be computed at once.
    auto body=[&](const std::vector<RasterTriangle>* arena,const std::vector<std::uint32_t>* arena_rows,std::size_t first_triangle,std::size_t last_triangle,[[maybe_unused]] bool apart){
        return [=,this,state=&draw_state()](int first,int last,RasterCounters& counts){
        const auto& fragments=state->fragments;const auto& textures=state->textures;
        const auto pixel=fragment_function(fragments);
        const bool early=fragments.hides&&!(textured&&(textures.invalid||textures.function>4||textures.level_mode==3));
#if defined(_M_X64) || defined(__x86_64__)
        const auto spans=!apart||(textured&&(lod||derivatives||!((filter>>8)&1)))?nullptr:triangle_spans(fragments,textures,textured);
#endif
        const auto end=std::min(last_triangle,arena->size());
        const auto* rows=arena_rows->data();
        for(auto index=first_triangle;index<end;++index){
            // Packed rows: a triangle meets [first, last) when its first row is below last and its end above first.
            if(const auto packed=rows[index];int(packed&0xffff)>=last||int(packed>>16)<=first)continue;
            const auto& item=(*arena)[index];
            const auto& a=item.a;const auto& b=item.b;const auto& c=item.c;const auto area=item.area;
            const auto [x0,y0,x1,y1]=item.bounds;
            const int row_first=std::max(first,y0),row_last=std::min(last,y1);if(row_first>=row_last)continue;
            const auto flat=gouraud?0u:vertex_color(item.flat_color);
#if defined(_M_X64) || defined(__x86_64__)
            if(spans&&spans({fragments,textures,near_z,far_z,flat,multiplier,through,gouraud,secondary_color,fogged},item,row_first,row_last,counts))continue;
#endif
#if defined(_M_X64) || defined(__x86_64__)
            // Per-triangle attribute pairs in double: (z, q) and (u, v) of each vertex.
            const auto area_d=_mm_set1_pd(double(area));
            const auto zq_a=widen(a.z,a.q),zq_b=widen(b.z,b.q),zq_c=widen(c.z,c.q);
            const auto uv_a=widen(a.u,a.v),uv_b=widen(b.u,b.v),uv_c=widen(c.u,c.v);
            const auto s01_a=widen(a.secondary[0],a.secondary[1]),s01_b=widen(b.secondary[0],b.secondary[1]),s01_c=widen(c.secondary[0],c.secondary[1]);
            const auto s2_a=widen(a.secondary[2],0.0f),s2_b=widen(b.secondary[2],0.0f),s2_c=widen(c.secondary[2],0.0f);
            const auto c01_a=widen(a.color[0],a.color[1]),c01_b=widen(b.color[0],b.color[1]),c01_c=widen(c.color[0],c.color[1]);
            const auto c23_a=widen(a.color[2],a.color[3]),c23_b=widen(b.color[2],b.color[3]),c23_c=widen(c.color[2],c.color[3]);
            unsigned flat_add[3]{};
            if(secondary_color&&!gouraud)for(unsigned channel=0;channel<3;++channel)flat_add[channel]=unsigned(std::min(std::max(item.flat_secondary[channel],0.0f),255.0f))*multiplier;
#endif
            auto uv=[&](double w0,double w1,double w2){const auto q=w0*a.q+w1*b.q+w2*c.q;if(q<=0)return behind_q;return std::pair{float((w0*a.u+w1*b.u+w2*c.u)/q),float((w0*a.v+w1*b.v+w2*c.v)/q)};};
            // One-pixel barycentric steps, needed only to choose between differing min/mag filters.
            double ux0{},ux1{},ux2{},uy0{},uy1{},uy2{};
            if(derivatives){
                ux0=double(-(c.y-b.y)*16)/area;ux1=double(-(a.y-c.y)*16)/area;ux2=double(-(b.y-a.y)*16)/area;
                uy0=double((c.x-b.x)*16)/area;uy1=double((a.x-c.x)*16)/area;uy2=double((b.x-a.x)*16)/area;
            }
            // Edge values are exact integers stepped by addition; a pixel is inside when every e>=threshold (top-left ties).
            const std::int64_t step_x[3]={-(c.y-b.y)*16,-(a.y-c.y)*16,-(b.y-a.y)*16},step_y[3]={(c.x-b.x)*16,(a.x-c.x)*16,(b.x-a.x)*16};
            const std::int64_t t0=inclusive(b,c)?0:1,t1=inclusive(c,a)?0:1,t2=inclusive(a,b)?0:1;
            const auto px0=std::int64_t(x0)*16+8,py0=std::int64_t(row_first)*16+8;
            std::int64_t row[3]={edge(b,c,px0,py0),edge(c,a,px0,py0),edge(a,b,px0,py0)};
            for(int y=row_first;y<row_last;++y,row[0]+=step_y[0],row[1]+=step_y[1],row[2]+=step_y[2]) {
                std::int64_t e[3]={row[0],row[1],row[2]};int x=x0;
                auto inside=[&]{return e[0]>=t0&&e[1]>=t1&&e[2]>=t2;};
                while(x<x1&&!inside()){++x;e[0]+=step_x[0];e[1]+=step_x[1];e[2]+=step_x[2];}
                // Half-plane intersections are convex, so a row's inside pixels are contiguous.
                for(;x<x1&&inside();++x,e[0]+=step_x[0],e[1]+=step_x[1],e[2]+=step_x[2]) {
                    const auto e0=e[0],e1=e[1],e2=e[2];
#if defined(_M_X64) || defined(__x86_64__)
                    // The same IEEE divisions and products as the scalar expressions below, two lanes at a time.
                    const auto w01=_mm_div_pd(_mm_setr_pd(double(e0),double(e1)),area_d);
                    const double w0=_mm_cvtsd_f64(w01),w1=_mm_cvtsd_f64(_mm_unpackhi_pd(w01,w01)),w2=double(e2)/area;
                    const auto v0=_mm_unpacklo_pd(w01,w01),v1=_mm_unpackhi_pd(w01,w01),v2=_mm_set1_pd(w2);
                    const auto zq=weigh(v0,v1,v2,zq_a,zq_b,zq_c);
                    const auto z=float(_mm_cvtsd_f64(zq));
#else
                    const double w0=double(e0)/area,w1=double(e1)/area,w2=double(e2)/area;
                    const auto z=float(w0*a.z+w1*b.z+w2*c.z);
#endif
                    if(!through&&(z<near_z||z>far_z))continue;
                    // Rejected pixels skip their color and texel; only draws whose texture state can fail report it first.
                    if(early&&hidden(fragments,x,y,z)){++counts.inputs;continue;}
#if defined(_M_X64) || defined(__x86_64__)
                    unsigned color=flat;
                    if(gouraud){
                        // interpolate_color's operations on the triangle's pre-widened colors.
                        const auto rgba=_mm_min_ps(_mm_max_ps(_mm_movelh_ps(_mm_cvtpd_ps(weigh(v0,v1,v2,c01_a,c01_b,c01_c)),_mm_cvtpd_ps(weigh(v0,v1,v2,c23_a,c23_b,c23_c))),_mm_setzero_ps()),_mm_set1_ps(255.0f));
                        const auto words=_mm_packs_epi32(_mm_cvttps_epi32(rgba),_mm_setzero_si128());
                        color=unsigned(_mm_cvtsi128_si32(_mm_packus_epi16(words,words)));
                    }
#else
                    unsigned color=gouraud?interpolate_color(a.color,b.color,c.color,w0,w1,w2):flat;
#endif
                    if(textured) {
#if defined(_M_X64) || defined(__x86_64__)
                        float u,v;
                        if(const double q=_mm_cvtsd_f64(_mm_unpackhi_pd(zq,zq));q<=0)std::tie(u,v)=behind_q;
                        else{
                            const auto uv_pair=_mm_cvtpd_ps(_mm_div_pd(weigh(v0,v1,v2,uv_a,uv_b,uv_c),_mm_set1_pd(q)));
                            u=_mm_cvtss_f32(uv_pair);v=_mm_cvtss_f32(_mm_shuffle_ps(uv_pair,uv_pair,1));
                        }
#else
                        const auto [u,v]=uv(w0,w1,w2);
#endif
                        // Without derivatives or a level the magnifying filter applies, or both filters agree.
                        if(derivatives){
                            const auto [ux,vx]=uv(w0+ux0,w1+ux1,w2+ux2);
                            const auto [uy,vy]=uv(w0+uy0,w1+uy1,w2+uy2);
                            const float step=std::max(std::max(std::max(std::abs(ux-u),std::abs(vx-v)),std::abs(uy-u)),std::abs(vy-v));
                            if(lod)color=shade_lod(textures,color,u,v,step,1.0f);
                            else color=shade(textures,color,u,v,((filter>>(step>1?0:8))&1)!=0);
                        }
                        else if(lod){const double invw=w0*a.invw+w1*b.invw+w2*c.invw;color=shade_lod(textures,color,u,v,0.0f,invw>0?float(1/invw):1.0f);}
                        else color=shade(textures,color,u,v,((filter>>8)&1)!=0);
                    }
                    if(secondary_color) {
                        unsigned result=color&0xff000000;
#if defined(_M_X64) || defined(__x86_64__)
                        if(!gouraud){for(unsigned channel=0;channel<3;++channel)result|=std::min(255u,((color>>(8*channel))&255)+flat_add[channel])<<(8*channel);color=result;}
                        else{
                            // float((w0*a+w1*b)+w2*c) per channel as below; clamps keep std::max/min order (NaN falls back).
                            const auto secondary=_mm_movelh_ps(_mm_cvtpd_ps(weigh(v0,v1,v2,s01_a,s01_b,s01_c)),_mm_cvtpd_ps(weigh(v0,v1,v2,s2_a,s2_b,s2_c)));
                            if(!(_mm_movemask_ps(_mm_cmpunord_ps(secondary,secondary))&7)){
                                auto add=_mm_cvttps_epi32(_mm_min_ps(_mm_set1_ps(255.0f),_mm_max_ps(_mm_setzero_ps(),secondary)));
                                if(multiplier==2)add=_mm_add_epi32(add,add);
                                const auto zero=_mm_setzero_si128();
                                const auto sum=_mm_add_epi32(_mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(color)),zero),zero),add);
                                const auto words=_mm_packs_epi32(sum,sum);
                                color=result|(unsigned(_mm_cvtsi128_si32(_mm_packus_epi16(words,words)))&0xffffff);
                            }else{
                                for(unsigned channel=0;channel<3;++channel){const auto secondary=float(w0*a.secondary[channel]+w1*b.secondary[channel]+w2*c.secondary[channel]);result|=std::min(255u,((color>>(8*channel))&255)+unsigned(std::min(std::max(secondary,0.0f),255.0f))*multiplier)<<(8*channel);}color=result;
                            }
                        }
#else
                        for(unsigned channel=0;channel<3;++channel){const auto secondary=gouraud?float(w0*a.secondary[channel]+w1*b.secondary[channel]+w2*c.secondary[channel]):item.flat_secondary[channel];result|=std::min(255u,((color>>(8*channel))&255)+unsigned(std::min(std::max(secondary,0.0f),255.0f))*multiplier)<<(8*channel);}color=result;
#endif
                    }
                    // Value clamps (same results as std::clamp, NaN included) keep per-pixel values in registers.
                    const unsigned fog=fogged?unsigned(std::min(std::max(w0*a.fog+w1*b.fog+w2*c.fog,0.0),255.0)):255;
                    (this->*pixel)(fragments,counts,x,y,z,color,fog);
                }
            }
        }
    };};
    // Batchable draws leave their geometry to the lanes: they copy the registers and matrices it reads, while
    // the hazard checks above already ran at this point of the list, so later GE writes land first or wait.
    const auto [min_x,min_y,max_x,max_y]=scissor(registers_.data());
    if(type>=3&&count>=3&&run&&max_x>min_x&&max_y>min_y&&batchable(min_y,max_y,min_x,max_x)){
        if(batch_.empty())deferred_used_[arena_]=deferred_pending_[arena_]=0;
        auto& draws=deferred_[arena_];if(deferred_used_[arena_]==draws.size())draws.emplace_back();
        auto& d=draws[deferred_used_[arena_]];
#ifdef PSP_NATIVE_VULKAN
        if(compute_)d.texture_bytes=texture_memory_.size;
#endif
        // Bone matrices (the first 96 floats) are read only by skinned draws.
        const std::size_t matrices_from=((layout.type>>9)&3)&&!through?0:96;
        // A device copy moves with the draw; a live run stays where it is, and transfers that meet it land the draw first.
        const std::size_t run_bytes=std::size_t(index_kind?highest-lowest+1:count)*run_stride;
        const bool copied=run&&run==vertex_snapshot_.data();
        if(copied){if(vertex_snapshot_.size()==run_bytes)d.bytes.swap(vertex_snapshot_);else d.bytes.assign(run,run+run_bytes);run=d.bytes.data();}
        d.state=&draw_state();std::copy(matrices_.begin()+matrices_from,matrices_.end(),d.matrices.begin()+matrices_from);d.layout=layout;d.carry=carry_;d.run=run;d.run_stride=run_stride;d.lowest=index_kind?lowest:0;d.type=type;d.count=count;
        if(index_kind)d.indices.assign(indices.begin(),indices.begin()+count);else d.indices.clear();
        // The next draw carries this one's last decoded uv/normal.
        if((layout.type&3)||((layout.type>>5)&3)){
            const unsigned last=index_kind?indices[count-1]:count-1;unsigned stride{};
            vertex(live,carry_,vertex_address_,stride,index_kind?last:0,run+std::size_t(last-d.lowest)*run_stride,true);
        }
        if(!index_kind)vertex_address_+=count*run_stride;
        deferred_vertices_=copied?Span{}:Span{reinterpret_cast<std::uintptr_t>(run),reinterpret_cast<std::uintptr_t>(run)+run_bytes};
        ++deferred_draws;queue(min_y,max_y,min_x,max_x,0,body(&d.triangles,&d.rows,0,SIZE_MAX,true),true);
        return;
    }
    if(type<3){
        static thread_local std::vector<RasterLine> segments;segments.clear();std::vector<RasterTriangle> none;
        build(live,carry_,type,count,index_kind?indices.data():nullptr,run,run_stride,index_kind?lowest:0,vertex_address_,*serial_scratch_,none,triangles,culled_triangles,&segments);
        if(!index_kind&&count)vertex_address_+=count*run_stride;
        if(segments.empty())return;
        if(textured&&!supported_filter(filter))unsupported("GE line texture filter is undefined");
        flush_raster();command_block_size_=0;  // lines draw on this thread, after every earlier primitive
        const auto fragments=fragment_state();const auto textures=texture_state();RasterCounters counts{};
        for(const auto& line:segments)draw_line(line,fragments,textures,min_x,min_y,max_x,max_y,counts);
        fragment_inputs+=counts.inputs;colored_inputs+=counts.colored_inputs;pixels+=counts.pixels;colored_pixels+=counts.colored_pixels;
        return;
    }
    // Scratch storage reused across draws; batched triangles stay in the arena of their batch until it rasterizes.
    static thread_local std::array<std::vector<RasterTriangle>,2> triangle_arenas;auto& triangle_arena=triangle_arenas[arena_];
    static thread_local std::array<std::vector<std::uint32_t>,2> row_arenas;auto& row_arena=row_arenas[arena_];if(batch_.empty()){triangle_arena.clear();row_arena.clear();}
    const auto first_triangle=triangle_arena.size();
    const auto bounds=build(live,carry_,type,count,index_kind?indices.data():nullptr,run,run_stride,index_kind?lowest:0,vertex_address_,*serial_scratch_,triangle_arena,triangles,culled_triangles,nullptr,mesh,&row_arena);
    if(!index_kind&&count)vertex_address_+=count*run_stride;
    const auto last_triangle=triangle_arena.size();if(last_triangle==first_triangle)return;
    // A pass that samples another part of its own color or depth buffer's memory (a texture spanning both) still runs
    // on the lanes when the rows its coordinates reach miss every pixel it writes. Inside a triangle the barycentric
    // weights are nonnegative, so each interpolated v/q lies between the vertices' v/q (every q positive).
    std::optional<Span> sampled;
    if(textured&&!batchable(bounds.y0,bounds.y1,bounds.x0,bounds.x1)){
        float low=INFINITY,high=-INFINITY;bool positive=true;
        for(auto i=first_triangle;i<last_triangle&&positive;++i)for(const auto* p:{&triangle_arena[i].a,&triangle_arena[i].b,&triangle_arena[i].c}){
            if(!(p->q>0)){positive=false;break;}const auto v=float(double(p->v)/p->q);low=std::min(low,v);high=std::max(high,v);
        }
        if(positive)sampled=texture_rows(low,high);
    }
    const bool apart=independent_rows(bounds.y0,bounds.y1,bounds.x0,bounds.x1,sampled?&*sampled:nullptr);
    raster_rows(bounds.y0,bounds.y1,bounds.x0,bounds.x1,body(&triangle_arena,&row_arena,first_triangle,last_triangle,apart),bounds.work,sampled?&*sampled:nullptr);
}
// Pixels of a line follow the diamond-exit rule, as the PPSSPP reference describes it from hardware probes: a pixel
// is lit when the segment meets its diamond (|ox|+|oy|<8 subpixels from the center; boundary points only with a
// negative minor offset: y for x-major lines, x for y-major ones) and the end point lies outside it. Attributes
// interpolate by the signed distance along the major axis; the GE's fixed-point setup reciprocal is not reproduced.
void GeServices::draw_line(const RasterLine& line,const FragmentState& fragments,const TextureState& textures,int min_x,int min_y,int max_x,int max_y,RasterCounters& counts){
    const auto& s=line.a;const auto& e=line.b;const std::int64_t dx=e.x-s.x,dy=e.y-s.y;
    if(!dx&&!dy)return;  // the end point shares the start's diamond: nothing is lit
    const bool x_major=std::abs(dx)>std::abs(dy),through=registers_[0x12]&(1u<<23),textured=registers_[0x1e]&1;
    const bool fogged=!through&&(registers_[0x1f]&1),gouraud=registers_[0x50]&1,secondary_color=!through&&(registers_[0x17]&1)&&(registers_[0x5e]&1);
    const float near_z=float(registers_[0xd6]&0xffff),far_z=float(registers_[0xd7]&0xffff);
    const unsigned filter=registers_[0xc6],multiplier=textured&&(registers_[0xc9]&0x10000)?2:1;
    const bool derivatives=textured&&(textures.lod||((filter^(filter>>8))&1));
    const std::pair<float,float> behind_q{float((1u<<(registers_[0xb8]&15))-1),float((1u<<((registers_[0xb8]>>8)&15))-1)};
    // A boundary point (|ox|+|oy|==8) is inside only on the negative side of the minor axis.
    auto inside=[&](std::int64_t x,std::int64_t y,int px,int py){
        const auto ox=x-(std::int64_t(px)*16+8),oy=y-(std::int64_t(py)*16+8),d=std::abs(ox)+std::abs(oy);return d<8||(d==8&&(x_major?oy<0:ox<0));
    };
    // The segment meets the closed diamond's four half-planes for t in [lo,hi] (exact fractions). A chord of positive
    // length is interior unless it runs along an edge, whose points share that edge's offset signs; a single contact
    // point is on the boundary and decided by its own minor offset.
    auto crosses=[&](int px,int py){
        const std::int64_t ox0=s.x-(std::int64_t(px)*16+8),oy0=s.y-(std::int64_t(py)*16+8);
        std::int64_t lo_n=0,lo_d=1,hi_n=1,hi_d=1;bool along=false;int edge_x=0,edge_y=0;
        for(const int sx:{1,-1})for(const int sy:{1,-1}){
            const std::int64_t a=sx*dx+sy*dy,b=8-(sx*ox0+sy*oy0);
            if(!a){if(b<0)return false;if(!b){along=true;edge_x=sx;edge_y=sy;}}
            else if(a>0){if(b*hi_d<hi_n*a){hi_n=b;hi_d=a;}}
            else if(-b*lo_d>lo_n*-a){lo_n=-b;lo_d=-a;}
        }
        if(lo_n*hi_d>hi_n*lo_d)return false;
        if(lo_n*hi_d<hi_n*lo_d)return !along||(x_major?edge_y<0:edge_x<0);
        const auto ox=ox0*lo_d+lo_n*dx,oy=oy0*lo_d+lo_n*dy;  // the contact point's offsets times lo_d>0
        return x_major?oy<0:ox<0;
    };
    const std::int64_t a0=x_major?s.x:s.y,a1=x_major?e.x:e.y,b0=x_major?s.y:s.x,b1=x_major?e.y:e.x,length=std::abs(a1-a0);
    const int dir=a1>a0?1:-1;
    auto floor_div=[](std::int64_t n,std::int64_t d){if(d<0){n=-n;d=-d;}return n>=0?n/d:-((-n+d-1)/d);};
    const auto steps=length/16,steps1=std::max<std::int64_t>(steps,1);
    auto uv=[&](double t){
        const double q=s.q+(e.q-s.q)*t;if(q<=0)return behind_q;
        return std::pair{float((s.u+(e.u-s.u)*t)/q),float((s.v+(e.v-s.v)*t)/q)};
    };
    const int last=int(floor_div(a1,16))+dir;
    for(int column=int(floor_div(a0,16))-dir;;column+=dir){
        const std::int64_t center=std::int64_t(column)*16+8;
        const auto minor=floor_div(b0*(a1-a0)+(center-a0)*(b1-b0),a1-a0);const int row=int(floor_div(minor,16));
        for(int m=row-1;m<=row+1;++m){
            const int x=x_major?column:m,y=x_major?m:column;
            if(x<min_x||x>=max_x||y<min_y||y>=max_y)continue;
            if(inside(e.x,e.y,x,y)||(!inside(s.x,s.y,x,y)&&!crosses(x,y)))continue;
            const double t=double(dir>0?center-a0:a0-center)/double(length);
            const auto z=float(std::clamp(s.z+(e.z-s.z)*t,0.0,65535.0));
            if(!through&&(z<near_z||z>far_z))continue;
            unsigned color=0;
            for(unsigned channel=0;channel<4;++channel){const auto component=gouraud?float(s.color[channel]+(e.color[channel]-s.color[channel])*t):line.flat_color[channel];color|=unsigned(std::min(std::max(component,0.0f),255.0f))<<(8*channel);}
            // Fog and through-mode texture coordinates advance in whole steps of 16 subpixels.
            const auto step=std::clamp<std::int64_t>(std::llround(t*double(steps)),0,steps);
            if(textured){
                const auto [u,v]=through?uv(double(step)/double(steps1)):uv(t);
                if(derivatives){
                    const auto [un,vn]=uv(t+16.0/double(length));const float step=std::max(std::abs(un-u),std::abs(vn-v));
                    const double invw=s.invw+(e.invw-s.invw)*t;
                    color=textures.lod?shade_lod(textures,color,u,v,step,invw>0?float(1/invw):1.0f):shade(textures,color,u,v,((filter>>(step>1?0:8))&1)!=0);
                }
                else color=shade(textures,color,u,v,(filter&1)!=0);
            }
            if(secondary_color){
                unsigned result=color&0xff000000;
                for(unsigned channel=0;channel<3;++channel){const auto secondary=gouraud?float(s.secondary[channel]+(e.secondary[channel]-s.secondary[channel])*t):line.flat_secondary[channel];result|=std::min(255u,((color>>(8*channel))&255)+unsigned(std::min(std::max(secondary,0.0f),255.0f))*multiplier)<<(8*channel);}color=result;
            }
            const unsigned fog=fogged?unsigned(std::min(std::max((double(s.fog)*double(steps1-step)+double(e.fog)*double(step))/double(steps1),0.0),255.0)):255;
            fragment(fragments,counts,x,y,z,color,fog);
        }
        if(column==last)break;
    }
}
}
