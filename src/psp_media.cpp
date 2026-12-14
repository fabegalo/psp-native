#include "pcm_trace.hpp"
#include "psp_media.hpp"
#include "atrac_decoder.h"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace pspnative {
struct MediaServices::Atrac {
    unsigned codec{},buffer{},capacity{},read{},write{},buffered{},loaded{},position{},skip{},offer{};
    int loops{};
    AtracFormat format;
    void* decoder{};
    std::array<float,2048> left{},right{};
    int decoded{};
    bool resident{};
    ~Atrac() {psp_atrac_destroy(decoder);}
};
MediaServices::~MediaServices()=default;
MediaServices::MediaServices(Kernel& kernel,UtilityModules& modules):kernel_(kernel),modules_(modules) {
    modules.provide(0x300,"AVCODEC",[this]{video_=std::make_unique<H264Decoder>(480,272);},[this]{video_.reset();});
    modules.provide(0x302,"ATRAC3PLUS",[this]{if(!modules_.audio_codec())throw psprecomp::Error("ATRAC requires an audio codec");},[this]{atrac_.clear();});
    register_atrac();
}
void MediaServices::require_module(unsigned id) {
    if(!modules_.loaded(id))throw psprecomp::Error("Required HLE media module is not resident: "+psprecomp::hex32(id));
}
MediaServices::Atrac* MediaServices::find_atrac(unsigned id) {
    require_module(0x302);auto it=atrac_.find(id);
    if(it==atrac_.end()){kernel_.result(0x80630005);return nullptr;}return it->second.get();
}
bool MediaServices::audio_frame(Atrac& stream) {
    if(stream.buffered<stream.format.block_bytes){kernel_.result(0x80630023);return false;}
    std::vector<std::uint8_t> bytes(stream.format.block_bytes);
    const auto first=std::min(stream.format.block_bytes,stream.capacity-stream.read);
    kernel_.memory.dcache_range(stream.buffer+stream.read,first,true,false);
    kernel_.memory.device_copy_out(stream.buffer+stream.read,std::span(bytes).first(first));
    if(first<bytes.size()){kernel_.memory.dcache_range(stream.buffer,bytes.size()-first,true,false);kernel_.memory.device_copy_out(stream.buffer,std::span(bytes).subspan(first));}
    const auto status=psp_atrac_decode(stream.decoder,bytes.data(),bytes.size(),stream.left.data(),stream.right.data(),2048,&stream.decoded);
    if(status<0){kernel_.result(status==-0x183?0x80630008:0x80630002);return false;}
    stream.read=(stream.read+stream.format.block_bytes)%stream.capacity;stream.buffered-=stream.format.block_bytes;return true;
}
unsigned MediaServices::remaining(const Atrac& stream) const {
    if(stream.resident)return UINT32_MAX;
    if(stream.loaded==stream.format.data_offset+stream.format.data_bytes)return stream.loops?UINT32_MAX-2:UINT32_MAX-1;
    return stream.buffered/stream.format.block_bytes;
}
void MediaServices::restart_loop(Atrac& stream) {
    const auto sample=stream.format.loop->start,frame_samples=stream.codec?2048u:1024u;
    const auto raw=std::uint64_t(sample)+stream.format.delay+(stream.codec?368:69);
    // Two prior frames warm the decoder's overlap/history; checked against sequential original-media decoding.
    const auto frame=raw/frame_samples,first=frame>2?frame-2:0;
    const auto offset=stream.format.data_offset+static_cast<unsigned>(first)*stream.format.block_bytes;
    void* decoder=psp_atrac_create(stream.format.codec,stream.format.channels,stream.format.block_bytes,stream.format.extra.data(),stream.format.extra.size());
    if(!decoder)throw psprecomp::Error("ATRAC loop decoder reset failed");
    psp_atrac_destroy(stream.decoder);stream.decoder=decoder;stream.position=sample;stream.skip=static_cast<unsigned>(raw-first*frame_samples);stream.offer=0;
    if(stream.resident){stream.read=offset;stream.buffered=stream.format.data_offset+stream.format.data_bytes-offset;}
    else{stream.read=stream.write=stream.buffered=0;stream.loaded=offset;}
    if(stream.loops>0)--stream.loops;
}
void MediaServices::register_atrac() {
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel_.bind("sceAtrac3plus",nid,name,std::move(function));};
    auto free_id=[this](unsigned codec) {
        for(unsigned id=0;id<atrac_slots_.size();++id)if(atrac_slots_[id]==codec&&!atrac_.contains(id))return id;
        return 0x80630003u;
    };
    // libatrac3plus+0x0: IDs are assigned ATRAC3plus first, then ATRAC3, each reserving its codec
    // memory from a 0x19000-byte eDRAM area; the first that does not fit ends the assignment with
    // 0x80000022, keeping the earlier IDs. An ATRAC3plus context needs twice an ATRAC3 one, so the
    // area holds six ATRAC3 units. (0,0) releases the area. IDs in use fail with 0x80000021.
    bind(0x132F1ECA,"sceAtracReinit",[this]{
        require_module(0x302);
        if(!atrac_.empty()){kernel_.result(0x80000021);return;}
        const auto at3=static_cast<int>(kernel_.arg(0)),at3plus=static_cast<int>(kernel_.arg(1));
        atrac_slots_.fill(0xff);
        int space=int(atrac_slots_.size());unsigned next=0;
        for(int i=0;i<at3plus;++i){space-=2;if(space>=0)atrac_slots_[next++]=1;else break;}
        for(int i=0;i<at3;++i){space-=1;if(space>=0)atrac_slots_[next++]=0;else break;}
        kernel_.result(space>=0?0:0x80000022);
    });
    bind(0x780F88D1,"sceAtracGetAtracID",[this,free_id]{
        require_module(0x302);const auto type=kernel_.arg(0);
        if(type!=0x1000&&type!=0x1001){kernel_.result(0x80630004);return;}
        const unsigned codec=type==0x1000,id=free_id(codec);
        if(id<6){auto stream=std::make_unique<Atrac>();stream->codec=codec;atrac_[id]=std::move(stream);}
        kernel_.result(id);
    });
    auto set_data=[this,free_id](bool allocate) {
        require_module(0x302);
        auto* stream=allocate?nullptr:find_atrac(kernel_.arg(0));
        if(!allocate&&!stream)return;
        const auto address=kernel_.arg(allocate?0:1),size=kernel_.arg(allocate?1:2);
        if((address&3)||!size||!kernel_.memory.contains(address,size)){kernel_.result(0x80630001);return;}
        std::vector<std::uint8_t> header(std::min(size,65536u));kernel_.memory.copy_out(address,header);
        AtracFormat format;
        try{format=atrac_format(header);}catch(const std::exception&){kernel_.result(0x80630006);return;}
        const auto id=allocate?free_id(format.codec):kernel_.arg(0);
        if(allocate&&id>=6){kernel_.result(id);return;}
        std::unique_ptr<Atrac> pending;
        if(allocate){pending=std::make_unique<Atrac>();stream=pending.get();stream->codec=format.codec;}
        if(format.codec!=stream->codec){kernel_.result(0x80630007);return;}
        if(size<format.data_offset+format.block_bytes*2 && size<std::uint64_t(format.data_offset)+format.data_bytes){kernel_.result(0x80630011);return;}
        void* decoder=psp_atrac_create(format.codec,format.channels,format.block_bytes,format.extra.data(),format.extra.size());
        if(!decoder){kernel_.result(0x80630008);return;}
        psp_atrac_destroy(stream->decoder);stream->decoder=decoder;stream->format=std::move(format);
        stream->buffer=address;stream->capacity=size;stream->read=stream->format.data_offset;
        stream->loaded=static_cast<unsigned>(std::min<std::uint64_t>(size,std::uint64_t(stream->format.data_offset)+stream->format.data_bytes));
        stream->write=stream->loaded%size;stream->buffered=stream->loaded-stream->read;stream->position=0;stream->loops=0;
        stream->resident=size>=std::uint64_t(stream->format.data_offset)+stream->format.data_bytes;
        stream->skip=stream->format.delay+(stream->codec?368:69);
        const unsigned frame_samples=stream->codec?2048:1024;
        while(stream->skip>=frame_samples){if(!audio_frame(*stream))return;stream->skip-=frame_samples;}
        stream->offer=0;
        if(allocate)atrac_[id]=std::move(pending);
        kernel_.result(allocate?id:0);
    };
    bind(0x0E2A73AB,"sceAtracSetData",[set_data]{set_data(false);});
    bind(0x7A20E7AF,"sceAtracSetDataAndGetID",[set_data]{set_data(true);});
    bind(0x83E85EA0,"sceAtracGetSecondBufferInfo",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto& format=stream->format;
        const bool trailer=!stream->resident&&format.loop&&format.loop->end+1<format.samples;
        unsigned offset=0,bytes=0;
        if(trailer) {
            const auto frame=(std::uint64_t(format.loop->end)+format.delay+(stream->codec?368:69))/(stream->codec?2048:1024);
            offset=format.data_offset+static_cast<unsigned>(frame)*format.block_bytes;
            bytes=format.data_offset+format.data_bytes-offset;
        }
        kernel_.memory.store32(kernel_.arg(1),offset);kernel_.memory.store32(kernel_.arg(2),bytes);
        kernel_.result(trailer?0:0x80630022);
    });
    bind(0x36FAABFB,"sceAtracGetNextSample",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto frame=stream->codec?2048u:1024u;
        const auto end=stream->loops?stream->format.loop->end+1:stream->format.samples;
        const auto count=stream->position<end?std::min(frame-stream->skip%frame,end-stream->position):0;
        kernel_.memory.store32(kernel_.arg(1),count);kernel_.result(0);
    });
    bind(0x5D268707,"sceAtracGetStreamDataInfo",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const unsigned remaining=stream->format.data_offset+stream->format.data_bytes-stream->loaded;
        const auto free=stream->capacity-stream->buffered;
        stream->offer=std::min({free,stream->capacity-stream->write,remaining});
        kernel_.memory.store32(kernel_.arg(1),stream->buffer+stream->write);kernel_.memory.store32(kernel_.arg(2),stream->offer);kernel_.memory.store32(kernel_.arg(3),stream->loaded);kernel_.result(0);
    });
    bind(0x7DB31251,"sceAtracAddStreamData",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto size=kernel_.arg(1);
        if(size>stream->offer){kernel_.result(0x80630018);return;}
        stream->write=(stream->write+size)%stream->capacity;stream->buffered+=size;stream->loaded+=size;stream->offer=0;kernel_.result(0);
    });
    bind(0x6A8C3CD5,"sceAtracDecodeData",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        if(stream->format.samples&&stream->position>=stream->format.samples){kernel_.result(0x80630024);return;}
        if(stream->loops&&!stream->resident&&stream->format.loop->end+1<stream->format.samples){kernel_.result(0x80630012);return;}
        const unsigned frame_samples=stream->codec?2048:1024;
        while(stream->skip>=frame_samples){if(!audio_frame(*stream))return;stream->skip-=frame_samples;}
        if(stream->buffered<stream->format.block_bytes){kernel_.result(0x80630023);return;}
        const auto output=kernel_.arg(1);
        if(output&&!kernel_.memory.contains(output,8192)){kernel_.result(0x80630001);return;}
        if(!audio_frame(*stream))return;
        auto count=static_cast<unsigned>(stream->decoded)-stream->skip;
        const auto end_sample=stream->loops?stream->format.loop->end+1:stream->format.samples;
        count=std::min(count,end_sample-stream->position);
        if(output)kernel_.memory.dcache_range(output,count*4,true,true);
        static thread_local std::array<PcmTrace,8> taps;
        const auto id=kernel_.arg(0);
        const bool record=id<taps.size()&&taps[id].begin("atrac",id);
        for(unsigned i=0;output&&i<count;++i) {
            const auto source=i+stream->skip;
            const int left=static_cast<int>(std::lrint(std::clamp(stream->left[source],-1.0f,1.0f)*32768));
            const int right=stream->format.channels==1?left:static_cast<int>(std::lrint(std::clamp(stream->right[source],-1.0f,1.0f)*32768));
            if(record)taps[id].put(left,right);
            kernel_.memory.device_store16(output+4*i,static_cast<std::uint16_t>(std::clamp(left,-32768,32767)));
            kernel_.memory.device_store16(output+4*i+2,static_cast<std::uint16_t>(std::clamp(right,-32768,32767)));
        }
        stream->skip=0;stream->position+=count;
        const bool looping=stream->loops&&stream->position==end_sample;
        const bool end=!looping&&stream->position>=stream->format.samples;
        if(looping)restart_loop(*stream);
        kernel_.memory.store32(kernel_.arg(2),count);kernel_.memory.store32(kernel_.arg(3),end?1:0);
        kernel_.memory.store32(kernel_.arg(4),remaining(*stream));kernel_.result(0);
    });
    bind(0xE23E3A35,"sceAtracGetNextDecodePosition",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        if(stream->position>=stream->format.samples){kernel_.result(0x80630024);return;}
        kernel_.memory.store32(kernel_.arg(1),stream->position);kernel_.result(0);
    });
    bind(0x9AE849A7,"sceAtracGetRemainFrame",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        kernel_.memory.store32(kernel_.arg(1),remaining(*stream));kernel_.result(0);
    });
    bind(0x868120B5,"sceAtracSetLoopNum",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        if(!stream->format.loop){kernel_.result(0x80630021);return;}
        const auto loops=static_cast<int>(kernel_.arg(1));
        stream->loops=loops;kernel_.result(0);
    });
    bind(0xFAA4F89B,"sceAtracGetLoopStatus",[this]{auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;if(!stream->decoder){kernel_.result(0x80630010);return;}kernel_.memory.store32(kernel_.arg(1),static_cast<unsigned>(stream->loops));kernel_.memory.store32(kernel_.arg(2),stream->format.loop?1:0);kernel_.result(0);});
    bind(0xA2BBA8BE,"sceAtracGetSoundSample",[this]{auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;if(!stream->decoder){kernel_.result(0x80630010);return;}kernel_.memory.store32(kernel_.arg(1),stream->format.samples-1);kernel_.memory.store32(kernel_.arg(2),stream->format.loop?stream->format.loop->start:UINT32_MAX);kernel_.memory.store32(kernel_.arg(3),stream->format.loop?stream->format.loop->end:UINT32_MAX);kernel_.result(0);});
    bind(0x61EB33F5,"sceAtracReleaseAtracID",[this]{require_module(0x302);kernel_.result(atrac_.erase(kernel_.arg(0))?0:0x80630005);});
}
}
