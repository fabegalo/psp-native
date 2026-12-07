#include "psp_mpeg.hpp"
#include "psprecomp/common.hpp"
#include <array>
#include <algorithm>

namespace pspnative {
void MpegServices::require_ready(bool initialization) {
    if(!modules_.loaded(0x303)||!modules_.loaded(0x300))throw psprecomp::Error("MPEGBASE/AVCODEC module is not resident");
    if(initialization&&!initialized_)throw psprecomp::Error("MPEG environment is not initialized");
}
MpegServices::Context* MpegServices::context() {
    require_ready();const auto address=kernel_.memory.load32(kernel_.arg(0));auto it=contexts_.find(address);
    if(it==contexts_.end()){kernel_.result(0x80610103);return nullptr;}return &it->second;
}
void MpegServices::ring_state(unsigned address,const Ring& ring) {
    auto& m=kernel_.memory;
    m.store32(address,ring.packets);m.store32(address+4,ring.read);m.store32(address+8,ring.written);
    m.store32(address+12,ring.buffered);m.store32(address+16,2048);m.store32(address+20,ring.data);
    m.store32(address+24,ring.callback);m.store32(address+28,ring.argument);
    m.store32(address+32,ring.data+2048*ring.packets);m.store32(address+36,0);m.store32(address+40,ring.mpeg);
    if(kernel_.compiled_sdk>=0x03080000)m.store32(address+44,kernel_.machine.cpu().gpr[28]);
}
MpegServices::MpegServices(Kernel& kernel,UtilityModules& modules):kernel_(kernel),modules_(modules) {
    modules.provide(0x303,"MPEGBASE",[this]{if(!modules_.loaded(0x300))throw psprecomp::Error("MPEGBASE requires AVCODEC");initialized_=false;},[this]{
        if(!contexts_.empty()||!rings_.empty())throw psprecomp::Error("Cannot unload MPEGBASE with live decoder buffers");initialized_=false;
    });
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceMpeg",nid,name,std::move(function));};
    bind(0x682A619B,"sceMpegInit",[this]{require_ready(false);initialized_=true;kernel_.result(0);});
    bind(0x874624D6,"sceMpegFinish",[this]{require_ready(false);if(!contexts_.empty())throw psprecomp::Error("MPEG finish with live contexts");initialized_=false;kernel_.result(0);});
    bind(0xC132E22F,"sceMpegQueryMemSize",[this]{require_ready(false);kernel_.result(65536);});
    bind(0xD7A29F46,"sceMpegRingbufferQueryMemSize",[this]{require_ready(false);const auto count=kernel_.arg(0);kernel_.result(count<=kernel_.memory.size()/2152?count*2152:0x806101fe);});
    bind(0x37295ED8,"sceMpegRingbufferConstruct",[this]{
        require_ready(false);const auto address=kernel_.arg(0),count=kernel_.arg(1),data=kernel_.arg(2),size=kernel_.arg(3);
        const unsigned descriptor=kernel_.compiled_sdk>=0x03080000?48:44;
        if(!count||count>kernel_.memory.size()/2152||size<count*2152||!kernel_.memory.contains(data,count*2152)||!kernel_.memory.contains(address,descriptor)){kernel_.result(0x806101fe);return;}
        if(rings_.contains(address))throw psprecomp::Error("MPEG ring reconstructed without destruction");
        const auto callback=kernel_.arg(4);if(!kernel_.machine.has_function(callback)){kernel_.machine.stop("Unprepared MPEG ring callback");return;}
        auto& ring=rings_[address];ring.packets=count;ring.data=data;ring.callback=callback;ring.argument=kernel_.arg(5);ring_state(address,ring);kernel_.result(0);
    });
    bind(0x13407F13,"sceMpegRingbufferDestruct",[this]{require_ready(false);auto it=rings_.find(kernel_.arg(0));if(it==rings_.end()){kernel_.result(0x80610103);return;}if(it->second.mpeg)throw psprecomp::Error("MPEG ring destroyed while attached to a context");rings_.erase(it);kernel_.result(0);});
    bind(0xB5F6DC87,"sceMpegRingbufferAvailableSize",[this]{require_ready(false);auto it=rings_.find(kernel_.arg(0));kernel_.result(it==rings_.end()?0x80610103:it->second.packets-it->second.buffered);});
    bind(0xD8C5F121,"sceMpegCreate",[this]{
        require_ready();const auto handle=kernel_.arg(0),data=kernel_.arg(1),size=kernel_.arg(2),ring=kernel_.arg(3),stride=kernel_.arg(4);
        auto it=rings_.find(ring);
        if(size<65536||!kernel_.memory.contains(data,size)||!kernel_.memory.contains(handle,4)||it==rings_.end()||!stride||stride>2048){kernel_.result(0x806101fe);return;}
        if(contexts_.contains(data)||it->second.mpeg)throw psprecomp::Error("MPEG context memory already owned");
        kernel_.memory.zero(data,65536);constexpr std::array<std::uint8_t,8> signature{'L','I','B','M','P','E','G',0};kernel_.memory.copy_in(data,signature);
        auto& ctx=contexts_[data];ctx.address=data;ctx.size=size;ctx.ring=ring;ctx.stride=stride;
        it->second.mpeg=data;ring_state(ring,it->second);kernel_.memory.store32(handle,data);kernel_.result(0);
    });
    bind(0x606A4649,"sceMpegDelete",[this]{auto* ctx=context();if(!ctx)return;for(auto [address,size]:ctx->es)kernel_.release(address,size);rings_.at(ctx->ring).mpeg=0;ring_state(ctx->ring,rings_.at(ctx->ring));contexts_.erase(ctx->address);kernel_.result(0);});
    bind(0x42560F23,"sceMpegRegistStream",[this]{auto* ctx=context();if(!ctx)return;const auto type=kernel_.arg(1),channel=kernel_.arg(2);if(type>2||channel>15){kernel_.result(0x806101fe);return;}const auto id=stream_id_++;ctx->streams[id]=(type<<16)|channel;kernel_.result(id);});
    bind(0x591A4AA2,"sceMpegUnRegistStream",[this]{auto* ctx=context();if(!ctx)return;kernel_.result(ctx->streams.erase(kernel_.arg(1))?0:0x80610103);});
    bind(0xA780CF7E,"sceMpegMallocAvcEsBuf",[this]{auto* ctx=context();if(!ctx)return;const auto address=kernel_.allocate(65536,64);if(address)ctx->es[address]=65536;kernel_.result(address);});
    bind(0xCEB870B1,"sceMpegFreeAvcEsBuf",[this]{auto* ctx=context();if(!ctx)return;auto it=ctx->es.find(kernel_.arg(1));if(it==ctx->es.end()){kernel_.result(0x80610103);return;}kernel_.release(it->first,it->second);ctx->es.erase(it);kernel_.result(0);});
    bind(0xF8DCB679,"sceMpegQueryAtracEsSize",[this]{if(!context())return;kernel_.memory.store32(kernel_.arg(1),2112);kernel_.memory.store32(kernel_.arg(2),8192);kernel_.result(0);});
    bind(0x167AFD9E,"sceMpegInitAu",[this]{auto* ctx=context();if(!ctx)return;const auto au=kernel_.arg(2);kernel_.memory.zero(au,24);for(unsigned i=0;i<4;++i)kernel_.memory.store32(au+4*i,UINT32_MAX);kernel_.memory.store32(au+16,kernel_.arg(1));kernel_.result(0);});
    bind(0xA11C7026,"sceMpegAvcDecodeMode",[this]{auto* ctx=context();if(!ctx)return;const auto format=static_cast<int>(kernel_.memory.load32(kernel_.arg(1)+4));if(format<-1||format>3){kernel_.result(0x806101fe);return;}if(format>=0)ctx->pixel_format=format;kernel_.result(0);});
    auto header=[this](unsigned pointer,unsigned output,unsigned field) {
        std::array<std::uint8_t,16> bytes{};kernel_.memory.copy_out(pointer,bytes);
        if(!std::equal(bytes.begin(),bytes.begin()+4,"PSMF")){kernel_.result(0x806101fe);return;}
        unsigned value=0;for(unsigned i=0;i<4;++i)value=(value<<8)|bytes[field+i];kernel_.memory.store32(output,value);kernel_.result(0);
    };
    bind(0x21FF80E4,"sceMpegQueryStreamOffset",[this,header]{if(context())header(kernel_.arg(1),kernel_.arg(2),8);});
    bind(0x611E9E11,"sceMpegQueryStreamSize",[this,header]{require_ready(false);header(kernel_.arg(0),kernel_.arg(1),12);});
}
}
