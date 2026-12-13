#include "psp_ge.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace pspnative {
namespace {
using Vector=std::array<float,3>;
// Per-vertex helpers: MSVC left these (and std::bit_cast inside them) as calls.
PSP_NATIVE_FORCEINLINE float f24(float value){const auto bits=std::bit_cast<unsigned>(value);return std::bit_cast<float>((bits&0x7f800000)?bits&0xffffff00u:bits&0x80000000u);}
PSP_NATIVE_FORCEINLINE float dot(const Vector& a,const Vector& b){return f24(float(double(a[0])*b[0]+double(a[1])*b[1]+double(a[2])*b[2]));}
PSP_NATIVE_FORCEINLINE Vector normalized(const Vector& v){
    const auto squared=dot(v,v);if(squared==0)return {};
    if(!finite(squared)||squared<0)throw psprecomp::Error("Unsupported nonfinite GE lighting vector");
    // shortcut: host rsqrt approximates GE's measured tables; qualify independently before bit-exact lighting claims.
    const auto inverse=1.0f/std::sqrt(squared);return {f24(v[0]*inverse),f24(v[1]*inverse),f24(v[2]*inverse)};
}
PSP_NATIVE_FORCEINLINE unsigned product(unsigned a,unsigned b){return ((2*a+1)*(2*b+1))>>10;}
PSP_NATIVE_FORCEINLINE unsigned scale(unsigned color,float factor){const auto s=factor>=1?256u:factor>0?unsigned(factor*256):0u;return ((2*color+1)*(2*s+1))>>10;}
PSP_NATIVE_FORCEINLINE float power(float base,float exponent){
    if(exponent<=0)return 1;
    if(!finite(exponent)||exponent>=512)exponent=496;
    exponent=std::bit_cast<float>(std::bit_cast<unsigned>(exponent)&0xfff80000u);
    base=f24(base);if(base<=0)return 0;if(base>=1)return 1;
    const auto logarithm=std::int64_t(std::bit_cast<unsigned>(base))-0x3f800000ll;
    const auto delta=std::int64_t(std::trunc(double(exponent)*double(logarithm)/16))*16;
    const auto bits=0x3f800000ll+delta;
    if(bits<0x00800000)return 0;if(bits>=0x3f800000)return 1;
    return std::bit_cast<float>(static_cast<unsigned>(bits));
}
}
std::pair<unsigned,unsigned> GeServices::light(const DrawContext& draw,const Vertex& input,LightCache& cache,Transformed* shade) const {
    auto reg=[&](unsigned index){return std::bit_cast<float>(draw.r[index]<<8);};
    auto channel=[](unsigned color,unsigned c){return (color>>(8*c))&255;};
    Vector model_normal{input.nx,input.ny,input.nz};
    if(model_normal==Vector{})model_normal.fill(zero_normal_sign_);
    if(draw.r[0x51]&1)for(auto& value:model_normal)value=-value;
    Vector normal{};for(unsigned row=0;row<3;++row)for(unsigned col=0;col<3;++col)normal[row]+=draw.m[96+col*3+row]*model_normal[col];
    const auto normal_squared=dot(normal,normal);
    if(!finite(normal_squared)||normal_squared<0)fail(draw,"Invalid GE transformed normal");
    const auto inverse_normal=normal_squared?1.0f/std::sqrt(normal_squared):0.0f;
    if(!(cache.ready&1)){cache.view=normalized({draw.m[114],draw.m[115],draw.m[116]});cache.ready|=1;}
    const auto& view=cache.view;
    const unsigned flags=draw.r[0x53];
    const unsigned ambient=(flags&1)?input.color:draw.r[0x55],diffuse=(flags&2)?input.color:draw.r[0x56],specular=(flags&4)?input.color:draw.r[0x57];
    std::array<unsigned,3> primary{},secondary{};
    for(unsigned c=0;c<3;++c)primary[c]=channel(draw.r[0x54],c)+product(channel(ambient,c),channel(draw.r[0x5c],c));
    const unsigned u_light=draw.r[0xc1]&3,v_light=(draw.r[0xc1]>>8)&3;
    for(unsigned id=0;id<4;++id) {
        const bool enabled=(draw.r[0x17]&draw.r[0x18+id]&1)!=0;
        const bool selected=shade&&(id==u_light||id==v_light);
        if(!enabled&&!selected)continue;
        const auto mode=draw.r[0x5f+id],type=(mode>>8)&3,computation=mode&3;
        if(type>2||computation>2)fail(draw,"Unimplemented GE light type/computation");
        // Directional lights (type 0) point the same way for every vertex.
        const unsigned directional=2u<<id;Vector l;float length_squared=0;
        if(type) {
            Vector direction{};
            for(unsigned c=0;c<3;++c)direction[c]=f24(float(double(reg(0x63+id*3+c))-draw.m[105+c]-double(input.x)*draw.m[96+c]-double(input.y)*draw.m[99+c]-double(input.z)*draw.m[102+c]));
            length_squared=dot(direction,direction);l=normalized(direction);
        } else {
            if(!(cache.ready&directional)){cache.direction[id]=normalized({reg(0x63+id*3),reg(0x64+id*3),reg(0x65+id*3)});cache.ready|=directional;}
            l=cache.direction[id];
        }
        // Environment mapping uses both selected vectors even with lighting disabled.
        if(selected){
            Vector axis=l;
            if(computation==1)axis=normalized({f24(l[0]+view[0]),f24(l[1]+view[1]),f24(l[2]+view[2])});
            const auto uv=f24(1.0f+f24(dot(normal,axis)*inverse_normal))*0.5f;
            if(id==u_light)shade->u=uv;
            if(id==v_light)shade->v=uv;
        }
        if(!enabled)continue;
        float attenuation=1,spot=1;
        if(type) {
            const auto length=length_squared?std::sqrt(length_squared):0.0f;
            const auto denominator=reg(0x7b+id*3)+reg(0x7c+id*3)*length+reg(0x7d+id*3)*length_squared;
            if(!finite(denominator))fail(draw,"Nonfinite GE light attenuation");
            attenuation=denominator==0?1:std::clamp(1.0f/denominator,0.0f,1.0f);
        }
        if(type==2) {
            Vector spot_direction{reg(0x6f+id*3),reg(0x70+id*3),reg(0x71+id*3)};
            if(std::any_of(spot_direction.begin(),spot_direction.end(),[](float v){return !finite(v);}))for(auto& v:spot_direction)v=finite(v)?0.0f:std::copysign(1.0f,v);
            const unsigned spot_ready=0x200u<<id;
            if(!(cache.ready&spot_ready)){cache.spot[id]=normalized(spot_direction);cache.ready|=spot_ready;}
            const auto cosine=dot(cache.spot[id],l);
            spot=cosine<reg(0x8b+id)?0:power(cosine,reg(0x87+id));
        }
        const auto nl=f24(dot(normal,l)*inverse_normal);
        const auto diffuse_factor=computation==2?power(nl,reg(0x5b)):std::max(nl,0.0f);
        float specular_factor=0;
        if(computation==1&&nl>=0) {
            const unsigned halfway_ready=0x20u<<id;
            if(type||!(cache.ready&halfway_ready)){cache.halfway[id]=normalized({f24(l[0]+view[0]),f24(l[1]+view[1]),f24(l[2]+view[2])});if(!type)cache.ready|=halfway_ready;}
            const auto& halfway=cache.halfway[id];
            specular_factor=power(f24(dot(normal,halfway)*inverse_normal),reg(0x5b));
        }
        for(unsigned c=0;c<3;++c) {
            const auto a=scale(scale(product(channel(ambient,c),channel(draw.r[0x8f+id*3],c)),attenuation),spot);
            const auto d=scale(scale(scale(product(channel(diffuse,c),channel(draw.r[0x90+id*3],c)),diffuse_factor),attenuation),spot);
            const auto s=scale(scale(scale(product(channel(specular,c),channel(draw.r[0x91+id*3],c)),specular_factor),attenuation),spot);
            primary[c]+=a+d;if(draw.r[0x5e]&1)secondary[c]+=s;else primary[c]+=s;
        }
    }
    const auto material_alpha=(flags&1)?input.color>>24:draw.r[0x58]&255;
    unsigned p=product(material_alpha,draw.r[0x5d]&255)<<24,s=0;
    for(unsigned c=0;c<3;++c){p|=std::min(primary[c],255u)<<(8*c);s|=std::min(secondary[c],255u)<<(8*c);}return {p,s};
}
}
