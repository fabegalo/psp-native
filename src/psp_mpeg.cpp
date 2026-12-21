#include "pcm_trace.hpp"
#include "psp_mpeg.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include "atrac_decoder.h"
#include <array>
#include <algorithm>
#include <cmath>

namespace pspnative {
void MpegServices::require_ready(bool initialization) {
    if(!modules_.loaded(0x303)||!modules_.loaded(0x300))throw psprecomp::Error("MPEGBASE/AVCODEC module is not resident");
    if(initialization&&!initialized_)throw psprecomp::Error("MPEG environment is not initialized");
}
MpegServices::Context* MpegServices::context(bool allow_detached) {
    require_ready();const auto address=kernel_.memory.load32(kernel_.arg(0));auto it=contexts_.find(address);
    if(it==contexts_.end()||(!allow_detached&&!it->second.ring)){kernel_.result(0x80610103);return nullptr;}return &it->second;
}
void MpegServices::ring_state(unsigned address,const Ring& ring) {
    auto& m=kernel_.memory;
    m.store32(address,ring.packets);m.store32(address+4,ring.read);m.store32(address+8,ring.written);
    m.store32(address+12,ring.buffered);m.store32(address+16,2048);m.store32(address+20,ring.data);
    m.store32(address+24,ring.callback);m.store32(address+28,ring.argument);
    m.store32(address+32,ring.data+2048*ring.packets);m.store32(address+36,0);m.store32(address+40,ring.mpeg);
    if(kernel_.compiled_sdk>=0x03080000)m.store32(address+44,ring.gp);
}
void MpegServices::put(unsigned address,unsigned requested,unsigned total) {
    auto& ring=rings_.at(address);const auto room=ring.packets-ring.buffered;
    const auto count=std::min({requested,room,ring.packets-ring.written%ring.packets});
    if(!count){ring.putting=false;kernel_.result(total);return;}
    const auto destination=ring.data+(ring.written%ring.packets)*2048;
    kernel_.machine.cpu().pc=kernel_.machine.cpu().gpr[31];
    kernel_.invoke(ring.callback,destination,count,ring.argument,[this,address,requested,total,count](unsigned result){
        auto& ring=rings_.at(address);const int read=static_cast<int>(result);
        if(read<0){ring.putting=false;kernel_.result(total?total:result);return;}
        if(result>count||result>UINT32_MAX-ring.written)throw psprecomp::Error("MPEG callback returned an invalid packet count");
        ring.written+=result;ring.buffered+=result;
        auto& ctx=contexts_.at(ring.mpeg);
        if((ctx.expected_packets&&ring.written-ctx.stream_base>=ctx.expected_packets)||(!ctx.expected_packets&&!result))ctx.eof=true;
        ring_state(address,ring);
        if(result==count&&requested>count&&!ctx.eof)put(address,requested-count,total+result);
        else{ring.putting=false;kernel_.result(total+result);}
    });
    kernel_.machine.cpu().gpr[28]=ring.gp;
}
void MpegServices::release_packets(Context& ctx) {
    auto& ring=rings_.at(ctx.ring);auto consumed=ctx.parsed;
    for(auto& [id,stream]:ctx.streams){if(stream.units.empty()&&(ctx.flushed||(stream.avc.empty()&&stream.atrac.empty())))stream.consumed=ctx.parsed;consumed=std::min(consumed,stream.consumed);}
    if(consumed<ring.read||consumed>ring.written)throw psprecomp::Error("MPEG packet ownership is inconsistent");
    ring.read=consumed;ring.buffered=ring.written-ring.read;ring_state(ctx.ring,ring);
}
void MpegServices::parse(Context& ctx) {
    auto& ring=rings_.at(ctx.ring);
    if(ctx.parsed<ring.written){
        std::array<std::uint8_t,2048> bytes{};kernel_.memory.device_copy_out(ring.data+(ctx.parsed%ring.packets)*2048,bytes);++ctx.parsed;
        for(const auto& packet:ctx.demux.push(bytes))for(auto& [id,stream]:ctx.streams){
            std::vector<AvcUnit> units;
            if(stream.type==0&&packet.stream==0xe0+stream.channel)units=stream.avc.push(packet);
            else if(stream.type==1&&packet.stream==0xbd&&!packet.payload.empty()&&packet.payload[0]==stream.channel)units=stream.atrac.push(packet);
            for(auto& unit:units){if(stream.units.size()>=1024)throw psprecomp::Error("MPEG queued access-unit budget exceeded");stream.units.push_back({std::move(unit),ctx.parsed});}
        }
        if(ctx.demux.ended())ctx.eof=true;
    }
    if(ctx.eof&&ctx.parsed==ring.written&&!ctx.flushed){
        if(!ctx.demux.empty())throw psprecomp::Error("Truncated MPEG program-stream packet");
        for(auto& [id,stream]:ctx.streams){if(stream.type==0){for(auto& unit:stream.avc.push({},true))stream.units.push_back({std::move(unit),ctx.parsed});}else if(!stream.atrac.empty())throw psprecomp::Error("Truncated PSMF audio access unit");}
        ctx.flushed=true;
    }
    release_packets(ctx);
}
void MpegServices::get_au(unsigned type) {
    auto* ctx=context();if(!ctx)return;const auto stream_id=kernel_.arg(1),au=kernel_.arg(2),attribute=kernel_.arg(3);auto found=ctx->streams.find(stream_id);
    if(found==ctx->streams.end()||found->second.type!=type||!kernel_.memory.contains(au,24)||(attribute&&!kernel_.memory.contains(attribute,4))){kernel_.result(0x806101fe);return;}
    auto& stream=found->second;auto& ring=rings_.at(ctx->ring);
    while(stream.units.empty()&&(ctx->parsed<ring.written||(ctx->eof&&!ctx->flushed)))parse(*ctx);
    if(stream.units.empty()){kernel_.result(0x80618001);return;}
    const auto destination=kernel_.memory.load32(au+16);const auto& item=stream.units.front();
    const auto capacity=type==0?(ctx->es.contains(destination)?ctx->es.at(destination):0):2112u;
    if(item.unit.bytes.size()>capacity||!kernel_.memory.contains(destination,item.unit.bytes.size()))throw psprecomp::Error("MPEG access unit exceeds its guest ES buffer");
    kernel_.memory.copy_in(destination,item.unit.bytes);
    auto timestamp=[&](unsigned offset,std::uint64_t value){kernel_.memory.store32(au+offset,static_cast<unsigned>(value>>32));kernel_.memory.store32(au+offset+4,static_cast<unsigned>(value));};
    // -1: the AU carries no PES timestamp of its own.
    timestamp(0,item.unit.pts.value_or(UINT64_MAX));timestamp(8,item.unit.dts.value_or(UINT64_MAX));kernel_.memory.store32(au+20,static_cast<unsigned>(item.unit.bytes.size()));
    if(attribute)kernel_.memory.store32(attribute,type==0?1:0);
    if(type==0){++avc_units;if(item.unit.pts)video_pts=*item.unit.pts;}else ++atrac_units;
    stream.consumed=item.packet_end;stream.units.pop_front();release_packets(*ctx);kernel_.result(0);
}
void MpegServices::write_picture(Context& ctx,unsigned output,unsigned stride,unsigned status) {
    if(!kernel_.memory.contains(status,4))throw psprecomp::Error("Invalid MPEG picture status pointer");
    if(ctx.pictures.empty()){kernel_.memory.store32(status,0);return;}
    const auto& picture=ctx.pictures.front();const unsigned bytes=ctx.pixel_format==3?4:2;
    if(stride<picture.width||stride>2048||!kernel_.memory.contains(output,((picture.height-1)*stride+picture.width)*bytes))throw psprecomp::Error("MPEG picture exceeds guest output buffer");
    const auto extent=((picture.height-1)*stride+picture.width)*bytes;kernel_.memory.dcache_range(output,extent,true,true);
    // One physical view for the whole picture, as the GE uses for its targets; per-pixel device stores re-resolved each byte.
    auto* view=kernel_.memory.raw_pointer(psprecomp::GuestMemory::canonical(output)|0x40000000u,extent);
    const auto chroma=std::size_t(picture.stride)*picture.height;
    for(unsigned y=0;y<picture.height;++y)for(unsigned x=0;x<picture.width;++x){
        const auto rgb=rgb_from_ycbcr(picture.nv12[y*picture.stride+x],picture.nv12[chroma+(y/2)*picture.stride+(x&~1u)],picture.nv12[chroma+(y/2)*picture.stride+(x&~1u)+1],picture.matrix==1);
        const auto offset=(y*stride+x)*bytes;
        const unsigned packed=pixel_from_rgb(rgb,ctx.pixel_format,true);
        if(view)for(unsigned i=0;i<bytes;++i)view[offset+i]=static_cast<std::uint8_t>(packed>>(8*i));
        else if(bytes==4)kernel_.memory.device_store32(output+offset,packed);else kernel_.memory.device_store16(output+offset,packed);
    }
    ctx.pictures.pop_front();kernel_.memory.store32(status,1);++avc_pictures;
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
        auto& ring=rings_[address];ring.packets=count;ring.data=data;ring.callback=callback;ring.argument=kernel_.arg(5);ring.gp=kernel_.machine.cpu().gpr[28];ring_state(address,ring);kernel_.result(0);
    });
    bind(0x13407F13,"sceMpegRingbufferDestruct",[this]{
        require_ready(false);auto it=rings_.find(kernel_.arg(0));
        if(it==rings_.end()){kernel_.result(0x80610103);return;}
        if(it->second.putting)throw psprecomp::Error("MPEG ring destroyed during refill callback");
        if(it->second.mpeg)contexts_.at(it->second.mpeg).ring=0;
        rings_.erase(it);kernel_.result(0);
    });
    bind(0xB5F6DC87,"sceMpegRingbufferAvailableSize",[this]{require_ready(false);auto it=rings_.find(kernel_.arg(0));kernel_.result(it==rings_.end()?0x80610103:it->second.packets-it->second.buffered);});
    bind(0xB240A59E,"sceMpegRingbufferPut",[this]{
        require_ready();const auto address=kernel_.arg(0),requested=kernel_.arg(1),available=kernel_.arg(2);auto it=rings_.find(address);
        if(it==rings_.end()||!it->second.mpeg||static_cast<int>(requested)<0||static_cast<int>(available)<0){kernel_.result(0x806101fe);return;}
        if(it->second.putting)throw psprecomp::Error("Concurrent MPEG ring refill requires serialization");
        it->second.putting=true;put(address,std::min(requested,available));
    });
    bind(0xD8C5F121,"sceMpegCreate",[this]{
        require_ready();const auto handle=kernel_.arg(0),data=kernel_.arg(1),size=kernel_.arg(2),ring=kernel_.arg(3),stride=kernel_.arg(4);
        auto it=rings_.find(ring);
        if(size<65536||!kernel_.memory.contains(data,size)||!kernel_.memory.contains(handle,4)||it==rings_.end()||!stride||stride>2048){kernel_.result(0x806101fe);return;}
        if(contexts_.contains(data)||it->second.mpeg)throw psprecomp::Error("MPEG context memory already owned");
        if(contexts_.size()>=4||kernel_.arg(5)||kernel_.arg(6))throw psprecomp::Error("Unsupported MPEG context count/create flags");
        kernel_.memory.zero(data,65536);constexpr std::array<std::uint8_t,8> signature{'L','I','B','M','P','E','G',0};kernel_.memory.copy_in(data,signature);
        auto& ctx=contexts_[data];ctx.address=data;ctx.size=size;ctx.ring=ring;ctx.stride=stride;
        it->second.mpeg=data;ring_state(ring,it->second);kernel_.memory.store32(handle,data);kernel_.result(0);
    });
    bind(0x606A4649,"sceMpegDelete",[this]{
        auto* ctx=context(true);if(!ctx)return;
        if(ctx->ring){
            auto& ring=rings_.at(ctx->ring);
            if(ring.putting)throw psprecomp::Error("MPEG context deleted during ring callback");
            ring.mpeg=0;ring_state(ctx->ring,ring);
        }
        for(auto [address,size]:ctx->es)kernel_.release(address,size);
        contexts_.erase(ctx->address);kernel_.result(0);
    });
    bind(0x42560F23,"sceMpegRegistStream",[this]{auto* ctx=context();if(!ctx)return;const auto type=kernel_.arg(1),channel=kernel_.arg(2);if(type>2||channel>15){kernel_.result(0x806101fe);return;}if(type==2)throw psprecomp::Error("MPEG PCM stream contract requires implementation");
        // Registering again after a finished stream (all streams unregistered) starts the next stream of the same
        // context: a fresh demux and decoders counted from the current ring position. A stream stopped early (a
        // skipped intro movie) leaves its unread tail in the ring; those packets were put before its last stream
        // was unregistered, have no owner and are dropped. Packets put after that are not supported here.
        if(ctx->streams.empty()&&(ctx->eof||ctx->drained)){
            auto& ring=rings_.at(ctx->ring);
            if(ring.putting)throw psprecomp::Error("MPEG stream registered during a ring refill");
            if(ctx->parsed<ctx->released){ctx->parsed=ctx->released;release_packets(*ctx);}
            if(ctx->parsed!=ring.written)throw psprecomp::Error("MPEG stream registered over packets put after the previous stream");
            ctx->stream_base=ring.written;ctx->demux={};ctx->eof=ctx->flushed=ctx->drained=false;
            ctx->video.reset();ctx->audio.reset();ctx->pictures.clear();
        }
        const auto id=stream_id_++;auto& stream=ctx->streams[id];stream.type=type;stream.channel=channel;stream.consumed=rings_.at(ctx->ring).read;kernel_.result(id);});
    bind(0x591A4AA2,"sceMpegUnRegistStream",[this]{auto* ctx=context();if(!ctx)return;const auto removed=ctx->streams.erase(kernel_.arg(1));if(removed&&ctx->streams.empty())ctx->released=rings_.at(ctx->ring).written;release_packets(*ctx);kernel_.result(removed?0:0x80610103);});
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
    bind(0x21FF80E4,"sceMpegQueryStreamOffset",[this,header]{auto* ctx=context();if(!ctx)return;header(kernel_.arg(1),kernel_.arg(2),8);if(kernel_.machine.cpu().gpr[2])return;std::array<std::uint8_t,4> bytes{};kernel_.memory.copy_out(kernel_.arg(1)+12,bytes);unsigned size=0;for(auto byte:bytes)size=(size<<8)|byte;if(size&2047)throw psprecomp::Error("PSMF stream size is not packet aligned");ctx->expected_packets=size/2048;});
    bind(0x611E9E11,"sceMpegQueryStreamSize",[this,header]{require_ready(false);header(kernel_.arg(0),kernel_.arg(1),12);});
    bind(0xFE246728,"sceMpegGetAvcAu",[this]{get_au(0);});
    bind(0xE1CE83A7,"sceMpegGetAtracAu",[this]{get_au(1);});
    bind(0x4571CC64,"sceMpegAvcDecodeFlush",[this]{
        auto* ctx=context();if(!ctx)return;
        ctx->video.reset();ctx->pictures.clear();ctx->drained=false;
        kernel_.result(0);
    });
    bind(0x0E3C2E9D,"sceMpegAvcDecode",[this]{
        auto* ctx=context();if(!ctx)return;const auto au=kernel_.arg(1),stride=kernel_.arg(2),output=kernel_.memory.load32(kernel_.arg(3)),status=kernel_.arg(4);
        const auto source=kernel_.memory.load32(au+16),size=kernel_.memory.load32(au+20);
        if(!size||size>65536||!ctx->es.contains(source)||!kernel_.memory.contains(source,size)){kernel_.result(0x806101fe);return;}
        if(ctx->drained)throw psprecomp::Error("MPEG decoder must be flushed after draining");
        kernel_.memory.dcache_range(source,size,true,false);std::vector<std::uint8_t> bytes(size);kernel_.memory.device_copy_out(source,bytes);
        if(!ctx->video)ctx->video=std::make_unique<H264Decoder>(480,272);
        const auto pts=(std::uint64_t(kernel_.memory.load32(au))<<32)|kernel_.memory.load32(au+4);
        for(auto& frame:ctx->video->submit(bytes,pts==UINT64_MAX?0:static_cast<std::int64_t>(pts*1000/9)))ctx->pictures.push_back(std::move(frame));
        if(ctx->pictures.size()>64)throw psprecomp::Error("MPEG decoded-picture budget exceeded");write_picture(*ctx,output,stride,status);kernel_.result(0);
    });
    bind(0x740FCCD1,"sceMpegAvcDecodeStop",[this]{auto* ctx=context();if(!ctx)return;if(ctx->video&&!ctx->drained){for(auto& frame:ctx->video->drain())ctx->pictures.push_back(std::move(frame));ctx->drained=true;}write_picture(*ctx,kernel_.memory.load32(kernel_.arg(2)),kernel_.arg(1),kernel_.arg(3));kernel_.result(0);});
    bind(0x800C44DF,"sceMpegAtracDecode",[this]{
        auto* ctx=context();if(!ctx)return;const auto au=kernel_.arg(1),output=kernel_.arg(2),init=kernel_.arg(3),source=kernel_.memory.load32(au+16),size=kernel_.memory.load32(au+20);
        if(size<8||size>2112||!kernel_.memory.contains(source,size)||!kernel_.memory.contains(output,8192)){kernel_.result(0x806101fe);return;}
        kernel_.memory.dcache_range(source,size,true,false);std::vector<std::uint8_t> bytes(size);kernel_.memory.device_copy_out(source,bytes);
        if(bytes[0]!=15||bytes[1]!=208)throw psprecomp::Error("Invalid MPEG ATRAC frame header");
        const unsigned block=((((bytes[2]&3)<<8)|bytes[3])+1)*8,channels=(bytes[2]>>2)&7,rate=bytes[2]>>5;
        if(block+8!=size||channels<1||channels>2||rate!=1)throw psprecomp::Error("Unsupported MPEG ATRAC format");
        if(init||!ctx->audio){ctx->audio.reset(psp_atrac_create(1,channels,block,nullptr,0),&psp_atrac_destroy);ctx->audio_bytes=block;ctx->audio_channels=channels;}
        if(!ctx->audio||ctx->audio_bytes!=block||ctx->audio_channels!=channels)throw psprecomp::Error("MPEG ATRAC decoder initialization/format change failed");
        std::array<float,2048> left{},right{};int count=0;if(psp_atrac_decode(ctx->audio.get(),bytes.data()+8,block,left.data(),right.data(),2048,&count)<0||count!=2048){kernel_.result(0x80618002);return;}
        kernel_.memory.dcache_range(output,8192,true,true);
        auto pcm=[](float value){return static_cast<std::uint16_t>(std::clamp(static_cast<int>(std::lrint(std::clamp(value,-1.0f,1.0f)*32768)),-32768,32767));};
        static thread_local PcmTrace tap;
        const bool record=tap.begin("mpeg");
        for(unsigned i=0;i<2048;++i){
            const auto l=pcm(left[i]),r=pcm(channels==1?left[i]:right[i]);
            if(record)tap.put(static_cast<std::int16_t>(l),static_cast<std::int16_t>(r));
            kernel_.memory.device_store16(output+i*4,l);
            kernel_.memory.device_store16(output+i*4+2,r);
        }
        kernel_.result(0);
    });
    bind(0x707B7629,"sceMpegFlushAllStream",[this]{auto* ctx=context();if(!ctx)return;auto& ring=rings_.at(ctx->ring);if(ring.putting)throw psprecomp::Error("MPEG flush during refill callback");ctx->parsed=ring.written;ctx->demux={};ctx->eof=ctx->flushed=ctx->drained=false;ctx->video.reset();ctx->audio.reset();ctx->pictures.clear();for(auto& [id,stream]:ctx->streams){stream.units.clear();stream.avc={};stream.atrac={};stream.consumed=ctx->parsed;}release_packets(*ctx);kernel_.result(0);});
}
}
