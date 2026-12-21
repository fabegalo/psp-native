#include "pcm_trace.hpp"
#include "psp_media.hpp"
#include "atrac_decoder.h"
#include "psprecomp/common.hpp"
#include "psp_pixels.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <optional>
#include <set>

namespace pspnative {
struct MediaServices::Atrac {
    unsigned codec{},buffer{},capacity{},read{},write{},buffered{},loaded{},position{},skip{},offer{};
    int loops{};
    AtracFormat format;
    void* decoder{};
    std::array<float,2048> left{},right{};
    int decoded{};
    bool resident{};
    // The buffer can hold the whole file (libatrac3plus+0x2A04 status 2, or 3 while halfway loaded).
    bool linear() const {return capacity>=std::uint64_t(format.data_offset)+format.data_bytes;}
    ~Atrac() {psp_atrac_destroy(decoder);}
};
// ---- avcodec.prx boundary (A4 extension): sceVideocodec, sceAudiocodec and sceMpegbase ----
// The CPU half (argument checks, cache maintenance, me_wrapper RPC framing and error tables) follows
// the 6.61 avcodec.prx and me_wrapper.prx code; the Media Engine half runs on the host decoders.
// Values only the ME firmware computes and that were not derived from it are marked "observed":
// they are hardware results reported by the PPSSPP behaviour reference and its pspautotests.
namespace {
constexpr unsigned codec_magic=0x05100601;
// The ME firmware's own data starts near 0x188000 (meimg gp-relative data); decoded pictures are kept
// below it, in the eDRAM the H.264 decoder works in.
constexpr unsigned picture_store_end=0x188000;
// Media Engine eDRAM as the ME sees it. meimg+0x131a4 starts one first-fit list of blocks with a
// 16-byte header {next,prev,used,size} at 0x18EA80 running to the end of the 2 MiB eDRAM;
// meimg+0x12f34 (malloc, RPC 0x180), +0x131c8 (calloc, 0x182) and +0x13018 (free, 0x181) manage it.
// avcodec treats every address whose low 29 bits are at most 0x3FFFFF as an ME address.
struct MediaEngine {
    static constexpr unsigned local_size=0x200000,heap_base=0x18EA80;
    std::vector<std::uint8_t> local=std::vector<std::uint8_t>(local_size);
    std::map<unsigned,std::pair<unsigned,bool>> blocks;  // header address -> {size with header, used}
    unsigned mode{};
    static bool address(unsigned value) {return (value&0x1fffffffu)<=0x3fffffu;}
    bool live() const {for(const auto& [at,block]:blocks)if(block.second)return true;return false;}
    // meimg entry: the image clears its eDRAM and starts the heap.
    void boot(unsigned new_mode) {std::fill(local.begin(),local.end(),0);blocks={{heap_base,{local_size-heap_base,false}}};mode=new_mode;}
    unsigned malloc(unsigned bytes) {
        const unsigned need=((bytes+3)&~3u)+16;
        for(auto& [at,block]:blocks) {
            if(block.second||block.first<need)continue;
            const auto rest=block.first-need;block.second=true;
            if(rest>=0x11){block.first=need;blocks.emplace(at+need,std::pair{rest,false});}
            return at+16;
        }
        return 0;
    }
    unsigned calloc(unsigned count,unsigned bytes) {
        const auto product=std::uint64_t(count)*bytes;if(product>>32)return 0;
        const unsigned size=(static_cast<unsigned>(product)+3)&~3u,at=malloc(size);
        if(at)std::fill_n(local.begin()+at,size,std::uint8_t{});return at;
    }
    unsigned free(unsigned at) {
        if(!at)return 0;
        auto it=blocks.find(at-16);if(it==blocks.end()||!it->second.second)return 0x80000103;
        it->second.second=false;
        if(it!=blocks.begin()){auto previous=std::prev(it);if(!previous->second.second){previous->second.first+=it->second.first;blocks.erase(it);it=previous;}}
        if(auto next=std::next(it);next!=blocks.end()&&!next->second.second){it->second.first+=next->second.first;blocks.erase(next);}
        return 0;
    }
    std::uint8_t* span(unsigned at,std::size_t bytes) {
        at&=0x1fffffffu;
        if(at>=local_size||bytes>local_size-at)throw psprecomp::Error("Media Engine eDRAM access outside its 2 MiB: "+psprecomp::hex32(at));
        return local.data()+at;
    }
};
// Picture planes as the ME leaves them (observed layout, as sceMpegBaseCscAvc and YCrCbCopy read them):
// luma in 32-pixel bands split into 16-pixel halves, buffers 0..3 = left/right of even rows, then
// left/right of odd rows, each band's rows in turn as 16-byte pieces; buffers 4..7 the same for the
// interleaved Cb,Cr samples of the half-size chroma plane.
struct PictureLayout {
    std::array<unsigned,8> size{},offset{};unsigned total{};
    PictureLayout(unsigned width,unsigned height) {
        const unsigned left=((width+16)>>5)*(height>>1)*16,right=(width>>5)*(height>>1)*16;
        size={left,right,left,right,left/2,right/2,left/2,right/2};
        for(unsigned i=0;i<8;++i){offset[i]=total;total+=(size[i]+63)&~63u;}
    }
};
// Byte position of luma (plane 0) or interleaved chroma (plane 1) sample x,y in its buffer.
std::pair<unsigned,unsigned> planar_position(unsigned plane,unsigned x,unsigned y,unsigned height) {
    const unsigned band=plane?16:32,half=band/2,rows=(plane?height/2:height)/2;
    const unsigned right=(x%band)>=half,odd=y&1;
    const unsigned buffer=(plane?4:0)+odd*2+right,column=x%half;
    return {buffer,((x/band)*rows+y/2)*16+column*(plane?2:1)};
}
bool idr_unit(std::span<const std::uint8_t> bytes) {
    for(std::size_t i=0;i+3<bytes.size();++i)if(bytes[i]==0&&bytes[i+1]==0&&bytes[i+2]==1&&(bytes[i+3]&0x1f)==5)return true;
    return false;
}
}
struct MediaServices::Avcodec {
    MediaEngine engine;
    struct Video {
        unsigned context{};bool initialized{};std::unique_ptr<H264Decoder> decoder;
        std::int64_t stamp{};std::set<std::int64_t> keyframes;std::deque<VideoFrame> pending;
        unsigned width{},height{},next{};std::array<unsigned,4> pictures{};
    };
    std::array<Video,2> video;  // me_wrapper+0x40: one initialized decoder per codec type
    struct Audio {unsigned codec{},frame{},channels{},output{};std::shared_ptr<void> decoder;bool primed{};};
    std::map<unsigned,Audio> audio;
    std::uint64_t me_busy{};
    std::array<std::optional<unsigned>,2> clock_ratio;  // last accepted ME commands 0x186/0x187
    bool avc_power{};  // sysreg 0xBC100070 bit 2
    unsigned csc_width{512},csc_mode{};std::array<std::uint8_t,22> csc_matrix{};
    static constexpr std::array<std::uint8_t,22> builtin_matrix{0x95,0,0,0,0xcc,0,0x95,0,0xce,3,0x98,3,0x95,0,2,1,0,0x10,0,1,0,0};
    Avcodec() {engine.boot(2);csc_matrix=builtin_matrix;}  // me_wrapper module_start boots mode 2
    void clear() {
        for(auto& v:video)v=Video{};audio.clear();
        if(engine.live())engine.boot(engine.mode);
    }
};
void MediaServices::bind_media_engine(const std::filesystem::path& flash0){
    // me_wrapper sceMeBootStart: modes 1-4 select me_sdimg, meimg (2 and 3 share it and switch
    // without a reload), meimg and me_blimg. The 01g Tachyon keeps mode 2 (newer ones map it to 3
    // and boot me_t2img). The original's 0x64000-byte limit applies to the encrypted image;
    // flash0 here holds the decrypted one, so only its presence is checked.
    kernel_.bind("sceMeCore_driver",0x5DFF5C50,"sceMeBootStart",[this,flash0]{
        auto& me=avcodec_->engine;const auto mode=kernel_.arg(0);
        if(mode-1>=4){kernel_.result(0x80000102);return;}
        if(mode==me.mode){kernel_.result(0);return;}
        const bool shared=(mode==3&&me.mode==2)||(mode==2&&me.mode==3);
        if(!shared){
            const char* image=mode==1?"me_sdimg.img":mode==4?"me_blimg.img":"meimg.img";
            if(!std::filesystem::is_regular_file(flash0/"kd"/"resource"/image)){kernel_.result(0x80010002);return;}
            if(me.live())throw psprecomp::Error("Media Engine reboot with live codec memory");
            if(mode!=2&&mode!=3)throw psprecomp::Error("Media Engine image without a modelled heap: "+std::string(image));
            me.boot(mode);kernel_.result(0);return;
        }
        me.mode=mode;kernel_.result(0);
    });
    // sceMePower_driver 0x1862B784/0xE9F69ACF (me_wrapper+0x1478/+0x149C) send ME commands 0x186/0x187 with
    // (numerator, denominator) through the mailbox RPC (+0x1778): one semaphore serializes the RPCs, so a call
    // waits for the ME's earlier job, and the result is the ME's word at 0xBFC00628. The meimg clock setters
    // (+0x1B48 for the CPU ratio register 0xBC200000; +0x53C via +0x1B90 for the bus ratio 0xBC200004, which
    // also retunes DDR refresh) both reject numerator >= 0x200, denominator < numerator or denominator 0 with
    // 0x800001FE and otherwise store (numerator<<16)|denominator and return 0. The command table pairing them
    // with 0x186/0x187 lives in meimg's second KL4E stream, which the decrypted flash image lacks, so the
    // ratio is kept per command; the host decoders do not depend on ME clocks.
    auto ratio=[this](unsigned command,unsigned nid,const char* name){
        kernel_.bind("sceMePower_driver",nid,name,[this,command]{
            auto& a=*avcodec_;const auto numerator=kernel_.arg(0),denominator=kernel_.arg(1);
            unsigned value=0x800001FE;
            if(numerator<0x200&&denominator&&denominator>=numerator){
                a.clock_ratio[command-0x186]=((numerator&0x1ff)<<16)|(denominator&0x1ff);value=0;
            }
            const auto done=a.me_busy;
            if(done<=kernel_.now()||!kernel_.interrupts_enabled||!kernel_.dispatch_enabled()){kernel_.result(value);return;}
            kernel_.wait_device([this,done,value]()->std::optional<unsigned>{if(kernel_.now()>=done)return value;return std::nullopt;});
        });
    };
    // me_wrapper+0x1340 (sceMePowerControlAvcPower, also used by vshbridge+0x1834): under its semaphore,
    // a request matching sysreg 0xBC100070 bit 2 changes nothing; powering on calls syscon's AVC power,
    // sets the bit, sends ME command 8 and releases the AVC reset; powering off resets the AVC, clears the
    // bit and switches syscon's power off. The result is the semaphore signal's 0. The host decoders have
    // no power to switch, so the bit is the state; the ME command waits for the ME's earlier job.
    kernel_.bind("sceMePower_driver",0xB37562AA,"sceMePowerControlAvcPower",[this]{
        auto& a=*avcodec_;const bool on=kernel_.arg(0)!=0;
        if(on==a.avc_power){kernel_.result(0);return;}
        a.avc_power=on;
        const auto done=a.me_busy;
        if(!on||done<=kernel_.now()||!kernel_.interrupts_enabled||!kernel_.dispatch_enabled()){kernel_.result(0);return;}
        kernel_.wait_device([this,done]()->std::optional<unsigned>{if(kernel_.now()>=done)return 0u;return std::nullopt;});
    });
    ratio(0x186,0x1862B784,"sceMePower_driver_1862B784");
    ratio(0x187,0xE9F69ACF,"sceMePower_driver_E9F69ACF");
}
void MediaServices::register_avcodec() {
    auto& a=*avcodec_;
    // k1-shifted pointer check of avcodec: user callers may not pass kernel addresses (0x80000023).
    auto user_range=[this](unsigned address,unsigned bytes) {
        if(kernel_.user_level()==8)return true;
        return !((address|(address+bytes)|bytes)&0x80000000u);
    };
    // ME jobs queue on one busy timeline; Init and Delete only hold the caller (observed timings at 222 MHz).
    auto me_result=[this,&a](unsigned value,std::uint64_t usec,bool queue=true) {
        const auto now=kernel_.now();std::uint64_t done=now+usec;
        if(queue){a.me_busy=std::max(a.me_busy,now)+usec;done=a.me_busy;}
        if(!usec||!kernel_.interrupts_enabled||!kernel_.dispatch_enabled()){kernel_.result(value);return;}
        kernel_.wait_device([this,done,value]()->std::optional<unsigned>{if(kernel_.now()>=done)return value;return std::nullopt;});
    };
    auto video_error=[](int code)->unsigned{  // avcodec+0x49ac: me_wrapper video results
        static constexpr std::array<unsigned,5> table{0x80628002,0x80628001,0x80620002,0x806201fe,0};
        return table[code<-4||code>0?0:code+4];
    };
    auto audio_error=[](int code)->unsigned{  // avcodec+0x4998
        static constexpr std::array<unsigned,5> table{0x807f00fc,0x807f00fd,0x80000002,0x807f00ff,0x807f0001};
        return table[code<-4||code>=0?4:code+4];
    };
    auto read_bytes=[this,&a](unsigned address,std::span<std::uint8_t> bytes) {
        if(MediaEngine::address(address)){const auto* p=a.engine.span(address,bytes.size());std::copy_n(p,bytes.size(),bytes.begin());}
        else kernel_.memory.device_copy_out(address,bytes);
    };
    auto video_bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel_.bind("sceVideocodec",nid,name,std::move(function));};
    // avcodec+0x16dc: context (0x60) and output-information (0x28 for type 0, 0x100 for 1 and 2) checks.
    auto video_context=[this,user_range](unsigned ctx,unsigned type)->unsigned{
        if(!user_range(ctx,0x60))return 0x80000023;
        if(type>=3)return 0x806201fe;
        const unsigned info=type?0x100:0x28;
        return user_range(kernel_.memory.load32(ctx+0x10),info)?0:0x80000023;
    };
    auto require_type0=[](unsigned type,const char* name){if(type)throw psprecomp::Error(std::string(name)+" for AVC type "+std::to_string(type)+" is not modelled");};
    video_bind(0xC01EC829,"sceVideocodecOpen",[this,&a,video_context,require_type0,video_error,me_result]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=video_context(ctx,type)){kernel_.result(status);return;}
        m.store32(ctx,codec_magic);m.dcache_range(m.load32(ctx+0x10),type?0x100:0x28,true,true);
        // me_wrapper C441994C: magic above 0x05100601 is -2, no output information -1.
        require_type0(type,"sceVideocodecOpen");
        if(!m.load32(ctx+0x10)){kernel_.result(video_error(-1));return;}
        // ME command 0 returns the decoder's eDRAM need (observed 0x3C2C for H.264); me_wrapper keeps it
        // at +0x18, marks +0x08 and copies the work size the ME left at output-information +4 to +0x20.
        m.store32(ctx+0x18,0x3c2c);m.store32(ctx+0x08,1);m.store32(ctx+0x20,m.load32(m.load32(ctx+0x10)+4));
        a.video[type].context=ctx;me_result(0,96);
    });
    video_bind(0x2D31F5B1,"sceVideocodecGetEDRAM",[this,&a,user_range,me_result]{
        const auto ctx=kernel_.arg(0);auto& m=kernel_.memory;
        if(!user_range(ctx,0x60)){kernel_.result(0x80000023);return;}
        if(m.load32(ctx+0x5c)){kernel_.result(0x806201fe);return;}
        const auto raw=a.engine.calloc(1,(m.load32(ctx+0x18)+0x3f)|0x3f);
        if(!raw){me_result(0x806201fe,146);return;}
        m.store32(ctx+0x5c,raw);m.store32(ctx+0x14,(raw+0x3f)&~0x3fu);me_result(0,146);
    });
    video_bind(0x4F160BF4,"sceVideocodecReleaseEDRAM",[this,&a,user_range,me_result]{
        const auto ctx=kernel_.arg(0);auto& m=kernel_.memory;
        if(!user_range(ctx,0x60)){kernel_.result(0x80000023);return;}
        const auto raw=m.load32(ctx+0x5c);if(!raw){kernel_.result(0x806201fe);return;}
        a.engine.free(raw);m.store32(ctx+0x14,0);m.store32(ctx+0x5c,0);me_result(0,66);
    });
    video_bind(0x17099F0A,"sceVideocodecInit",[this,&a,user_range,require_type0,video_error,me_result]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        // avcodec+0x1740: context, eDRAM, work area and output information.
        if(!user_range(ctx,0x60)||!user_range(m.load32(ctx+0x14),m.load32(ctx+0x18))||!user_range(m.load32(ctx+0x1c),m.load32(ctx+0x20))){kernel_.result(0x80000023);return;}
        if(type>=3){kernel_.result(0x806201fe);return;}
        if(!user_range(m.load32(ctx+0x10),type?0x100:0x28)){kernel_.result(0x80000023);return;}
        m.dcache_range(m.load32(ctx+0x10),type?0x100:0x28,true,true);
        if(!MediaEngine::address(m.load32(ctx+0x14)))m.dcache_range(m.load32(ctx+0x14),m.load32(ctx+0x18),true,true);
        m.dcache_range(m.load32(ctx+0x1c),m.load32(ctx+0x20),true,true);
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        m.store32(ctx+0x08,0);
        // me_wrapper E8CD3C75: one decoder per type; firmware SDKs after 5.x allow only one at all.
        const bool other=a.video[type^1].initialized;
        if(a.video[type].initialized||(kernel_.compiled_sdk>0x05ffffff&&other)){kernel_.result(video_error(-4));return;}
        require_type0(type,"sceVideocodecInit");
        auto& v=a.video[type];v=Avcodec::Video{};v.context=ctx;v.initialized=true;
        v.decoder=std::make_unique<H264Decoder>(480,272);
        m.store32(ctx+0x0c,m.load32(ctx+0x14)+8);  // observed: the ME's instance memory inside the eDRAM
        me_result(0,26600,false);
    });
    video_bind(0x26927D19,"sceVideocodecGetVersion",[this,user_range,require_type0,video_error,me_result]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        if(!user_range(ctx,0x60)){kernel_.result(0x80000023);return;}
        if(type>=3){kernel_.result(0x806201fe);return;}
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        require_type0(type,"sceVideocodecGetVersion");
        m.store32(ctx+4,0x78);me_result(0,94);  // observed H.264 decoder version
    });
    video_bind(0x745A7B7A,"sceVideocodecSetMemory",[this,&a,video_context,require_type0,video_error,me_result,user_range]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=video_context(ctx,type)){kernel_.result(status);return;}
        if(!user_range(m.load32(ctx+0x0c),0)){kernel_.result(0x80000023);return;}
        if(type){kernel_.result(video_error(-1));return;}  // avcodec only forwards type 0
        m.dcache_range(m.load32(ctx+0x10),0x28,true,true);
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        // ME command 5 takes the picture geometry the caller left at +0x40..+0x4c.
        auto& v=a.video[0];if(!v.initialized||v.context!=ctx)throw psprecomp::Error("sceVideocodecSetMemory without an initialized decoder");
        v.width=m.load32(ctx+0x40);v.height=m.load32(ctx+0x44);
        if(!v.width||!v.height||v.width>720||v.height>576||(v.width&15)||(v.height&15)||m.load32(ctx+0x48)!=2||m.load32(ctx+0x4c))
            throw psprecomp::Error("sceVideocodecSetMemory geometry is not modelled: "+std::to_string(v.width)+"x"+std::to_string(v.height));
        const PictureLayout layout(v.width,v.height);
        // The decoder's four picture buffers live in the eDRAM below the ME data and heap.
        if(layout.total*4>picture_store_end)throw psprecomp::Error("AVC picture store exceeds Media Engine eDRAM");
        for(unsigned i=0;i<4;++i)v.pictures[i]=picture_store_end-(4-i)*layout.total;
        m.store32(ctx+0x08,0);me_result(0,0);
    });
    // Publishes decoded pictures to the caller's descriptors and output information (ME command 2/3).
    auto publish=[this,&a](unsigned ctx,bool drain){
        auto& m=kernel_.memory;auto& v=a.video[0];
        const auto info=m.load32(ctx+0x10),descriptors=m.load32(ctx+0x2c),count=m.load32(ctx+0x3c);
        if(!v.width)throw psprecomp::Error("AVC decode before sceVideocodecSetMemory");
        if(drain)for(auto& frame:v.decoder->drain())v.pending.push_back(std::move(frame));
        unsigned published=0;unsigned width=v.width,height=v.height;
        // A decode call outputs at most one picture (one access unit in, H.264 DPB bumping out); only Stop
        // drains the remaining pictures, up to the descriptor count. mpeg_vsh+0x1290 converts every
        // published picture into its own output list sized by that rule.
        const unsigned limit=drain?count:std::min(count,1u);
        while(published<limit&&!v.pending.empty()) {
            auto frame=std::move(v.pending.front());v.pending.pop_front();
            if(frame.width>v.width||frame.height>v.height)throw psprecomp::Error("Decoded AVC picture exceeds the configured geometry");
            // The slots are sized by the geometry of sceVideocodecSetMemory, but each picture's planes follow its own
            // macroblock size: the CSC receives only the plane pointers and the size published here (mpeg_vsh+0x140C
            // builds its picture struct from info +0x08/+0x0C), so a 144x80 XMB icon decoded with a 480x272
            // configuration is laid out as 144x80.
            const unsigned picture_height=(frame.height+15)&~15u;
            const PictureLayout layout((frame.width+15)&~15u,picture_height);const auto base=v.pictures[v.next];v.next=(v.next+1)%4;
            auto* store=a.engine.span(base,PictureLayout(v.width,v.height).total);std::fill_n(store,layout.total,std::uint8_t{});
            const auto chroma=std::size_t(frame.stride)*frame.height;
            for(unsigned y=0;y<frame.height;++y)for(unsigned x=0;x<frame.width;++x){
                const auto [buffer,offset]=planar_position(0,x,y,picture_height);store[layout.offset[buffer]+offset]=frame.nv12[y*frame.stride+x];
            }
            for(unsigned y=0;y<frame.height/2;++y)for(unsigned x=0;x<frame.width/2;++x){
                const auto [buffer,offset]=planar_position(1,x,y,picture_height);
                store[layout.offset[buffer]+offset]=frame.nv12[chroma+y*frame.stride+2*x];store[layout.offset[buffer]+offset+1]=frame.nv12[chroma+y*frame.stride+2*x+1];
            }
            const auto descriptor=descriptors+published*0x2c;
            for(unsigned i=0;i<8;++i)m.device_store32(descriptor+4*i,base+layout.offset[i]);
            m.device_store32(descriptor+0x20,v.keyframes.erase(frame.timestamp)?1:0);
            if(!published){width=frame.width;height=frame.height;}
            ++published;
        }
        m.device_store32(info+0x08,width);m.device_store32(info+0x0c,height);m.device_store32(info+0x1c,1);
        m.device_store32(info+0x20,published);m.device_store32(info+0x24,published?0:1);
    };
    auto decode_checks=[this,user_range](unsigned ctx,unsigned type)->unsigned{  // avcodec+0x17e4
        auto& m=kernel_.memory;auto load=[&](unsigned o){return m.load32(ctx+o);};
        if(!user_range(ctx,0x60)||!user_range(load(0x0c),0)||!user_range(load(0x14),load(0x18))||!user_range(load(0x1c),load(0x20))||!user_range(load(0x24),load(0x28)))return 0x80000023;
        if(type>=3)return 0x806201fe;
        if(!user_range(load(0x10),type?0x100:0x28))return 0x80000023;
        if(type)return 0;
        const auto count=load(0x3c);
        if(!user_range(load(0x2c),count*0x2c)||!user_range(load(0x30),0x64)||(load(0x38)&&!user_range(load(0x38),count*0x148)))return 0x80000023;
        const auto flags=load(0x34);
        if((flags&0x80000000u)&&load(0x50)&&!user_range(load(0x50),0xa4))return 0x80000023;
        if((flags&0x40000000u)&&load(0x54)&&!user_range(load(0x54),0x10))return 0x80000023;
        return 0;
    };
    // avcodec+0x1a4c and me_wrapper: descriptor SEI links, then cache maintenance before the ME writes.
    auto prepare_pictures=[this](unsigned ctx)->bool{
        auto& m=kernel_.memory;const auto count=m.load32(ctx+0x3c),descriptors=m.load32(ctx+0x2c),records=m.load32(ctx+0x38);
        m.dcache_range(descriptors,(count*0x2c+0x3f)&~0x3fu,false,true);m.dcache_range(m.load32(ctx+0x30),0x40,false,true);
        if(records)m.dcache_range(records,(count*0x148+0x3f)&~0x3fu,false,true);
        if(count-1>=4)return false;
        for(unsigned i=0;i<count;++i){m.store32(descriptors+i*0x2c+0x24,records?records+i*0x148:0);m.store32(descriptors+i*0x2c+0x28,records?records+i*0x148+0xa4:0);}
        m.dcache_range(descriptors,count*0x2c,true,true);m.dcache_range(ctx+0x2c,0x30,true,true);return true;
    };
    video_bind(0xDBA273FA,"sceVideocodecDecode",[this,&a,decode_checks,prepare_pictures,publish,require_type0,video_error,me_result,read_bytes]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=decode_checks(ctx,type)){kernel_.result(status);return;}
        const auto au=m.load32(ctx+0x24),size=m.load32(ctx+0x28);
        if(!MediaEngine::address(au))m.dcache_range(au,size,true,true);
        require_type0(type,"sceVideocodecDecode");
        m.dcache_range(m.load32(ctx+0x10),0x28,true,true);
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        m.store32(ctx+0x08,0);
        if(!prepare_pictures(ctx)){kernel_.result(video_error(-1));return;}
        auto& v=a.video[0];if(!v.initialized||v.context!=ctx)throw psprecomp::Error("sceVideocodecDecode without an initialized decoder");
        if(!size){kernel_.result(0x80628002);return;}  // observed: an empty access unit is a fatal decode
        std::vector<std::uint8_t> bytes(size);read_bytes(au,bytes);
        const auto stamp=v.stamp++;if(idr_unit(bytes))v.keyframes.insert(stamp);
        for(auto& frame:v.decoder->submit(bytes,stamp))v.pending.push_back(std::move(frame));
        if(v.pending.size()>16)throw psprecomp::Error("AVC decoder picture queue exceeded");
        publish(ctx,false);
        me_result(0,3400ull*v.width*v.height/(480*272));
    });
    video_bind(0xA2F0564E,"sceVideocodecStop",[this,&a,user_range,publish,prepare_pictures,require_type0,video_error,me_result]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        // avcodec+0x1b24
        if(!user_range(ctx,0x60)||!user_range(m.load32(ctx+0x0c),0)){kernel_.result(0x80000023);return;}
        if(type>=3){kernel_.result(0x806201fe);return;}
        if(!user_range(m.load32(ctx+0x10),type?0x100:0x28)){kernel_.result(0x80000023);return;}
        require_type0(type,"sceVideocodecStop");
        const auto count=m.load32(ctx+0x3c);
        if(!user_range(m.load32(ctx+0x2c),count*0x2c)||!user_range(m.load32(ctx+0x30),0x64)||(m.load32(ctx+0x38)&&!user_range(m.load32(ctx+0x38),count*0x148))){kernel_.result(0x80000023);return;}
        m.dcache_range(m.load32(ctx+0x10),0x28,true,true);
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        m.store32(ctx+0x08,0);
        if(!prepare_pictures(ctx)){kernel_.result(video_error(-1));return;}
        auto& v=a.video[0];if(!v.initialized||v.context!=ctx)throw psprecomp::Error("sceVideocodecStop without an initialized decoder");
        publish(ctx,true);me_result(0,132);
    });
    video_bind(0x307E6E1C,"sceVideocodecDelete",[this,&a,video_context,require_type0,video_error,me_result,user_range]{
        const auto ctx=kernel_.arg(0),type=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=video_context(ctx,type)){kernel_.result(status);return;}
        if(!user_range(m.load32(ctx+0x0c),0)){kernel_.result(0x80000023);return;}
        m.dcache_range(m.load32(ctx+0x10),type?0x100:0x28,true,true);
        if(m.load32(ctx)>codec_magic){kernel_.result(video_error(-2));return;}
        auto& v=a.video[type];
        if(!v.initialized){kernel_.result(video_error(-4));return;}  // me_wrapper 8DD56014: not initialized
        require_type0(type,"sceVideocodecDelete");
        m.store32(ctx+0x08,0);v=Avcodec::Video{};me_result(0,21000,false);
    });
    for(auto [nid,name]:{std::pair{0x627B7D42u,"sceVideocodecGetSEI"},{0x17CF7D2Cu,"sceVideocodecGetFrameCrop"},{0x893B32B1u,"sceVideocodecSetMode"},{0x2F385E7Fu,"sceVideocodecScanHeader"}})
        video_bind(nid,name,[name=std::string(name)]{throw psprecomp::Error(name+": the ME result is not modelled");});
    video_bind(0xD95C24D5,"sceVideocodecCopyYCbCr",[]{throw psprecomp::Error("sceVideocodecCopyYCbCr: the ME result is not modelled");});

    // ---- sceAudiocodec ----
    auto audio_bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel_.bind("sceAudiocodec",nid,name,std::move(function));};
    // avcodec: the context must lie in RAM (address segments of mask 0x00220202, else 0x807F0002) and the
    // codec in 0x1000..0x1005 (else 0x80000004).
    auto audio_front=[this,user_range](unsigned ctx,unsigned codec,unsigned bytes)->unsigned{
        if(!((0x00220202u>>(ctx>>27))&1))return 0x807f0002;
        if(codec-0x1000>=6)return 0x80000004;
        return user_range(ctx,bytes)?0:0x80000023;
    };
    auto atrac3plus_format=[this](unsigned ctx,unsigned& channels,unsigned& rate,unsigned& frame){
        const auto word=(unsigned(kernel_.memory.load8(ctx+0x28))<<8)|kernel_.memory.load8(ctx+0x29);
        channels=(word>>10)&7;frame=((word&0x3ff)+1)*8;const auto index=word>>13;
        rate=index==0?32000:index==1?44100:index==2?48000:0;
    };
    auto require_atrac3plus=[](unsigned codec,const char* name){if(codec!=0x1000)throw psprecomp::Error(std::string(name)+" for codec "+psprecomp::hex32(codec)+" is not modelled");};
    audio_bind(0x9D3F790C,"sceAudiocodecCheckNeedMem",[this,audio_front,atrac3plus_format,require_atrac3plus,me_result,audio_error]{
        const auto ctx=kernel_.arg(0),codec=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=audio_front(ctx,codec,0x68)){kernel_.result(status);return;}
        m.store32(ctx,codec_magic);
        require_atrac3plus(codec,"sceAudiocodecCheckNeedMem");
        unsigned channels,rate,frame;atrac3plus_format(ctx,channels,rate,frame);
        if(!channels||!rate){m.store32(ctx+0x08,0x20f);me_result(audio_error(-3),147);return;}
        // Observed ATRAC3plus need: 0xC0 + 0xA00 per extra unit + 0x3880 per channel block.
        static constexpr std::array<unsigned,8> blocks{0,1,2,3,4,6,7,8},extras{0,1,1,2,3,4,5,5};
        m.store32(ctx+0x10,0xc0+0xa00*extras[channels]+0x3880*blocks[channels]);m.store32(ctx+0x08,0);me_result(0,147);
    });
    audio_bind(0x3A20A200,"sceAudiocodecGetEDRAM",[this,&a,audio_front,me_result]{
        const auto ctx=kernel_.arg(0),codec=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=audio_front(ctx,codec,0x6c)){kernel_.result(status);return;}
        const auto raw=a.engine.malloc((m.load32(ctx+0x10)+0x3f)|0x3f);m.store32(ctx+0x68,raw);
        if(!raw||!MediaEngine::address(raw)){a.engine.free(raw);m.store32(ctx+0x68,0);m.store32(ctx+0x0c,0);me_result(0x807f0003,56);return;}
        m.store32(ctx+0x0c,(raw+0x3f)&~0x3fu);me_result(0,56);
    });
    audio_bind(0x29681260,"sceAudiocodecReleaseEDRAM",[this,&a,user_range,me_result]{
        const auto ctx=kernel_.arg(0);auto& m=kernel_.memory;
        if(!user_range(ctx,0x6c)||!user_range(m.load32(ctx+0x0c),m.load32(ctx+0x10))){kernel_.result(0x80000023);return;}
        const auto raw=m.load32(ctx+0x68);
        if(!raw||!MediaEngine::address(raw)){kernel_.result(0x807f0004);return;}
        a.engine.free(raw);a.audio.erase(ctx);m.store32(ctx+0x68,0);m.store32(ctx+0x0c,0);me_result(0,56);
    });
    auto audio_init=[this,&a,audio_front,user_range,atrac3plus_format,require_atrac3plus,me_result,audio_error](bool mono){
        const auto ctx=kernel_.arg(0),codec=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=audio_front(ctx,codec,0x68)){kernel_.result(status);return;}
        if(!user_range(m.load32(ctx+0x0c),m.load32(ctx+0x10))){kernel_.result(0x80000023);return;}
        if(codec==0x1002)m.store32(ctx+0x38,9999);
        if((0x00220202u>>(m.load32(ctx+0x0c)>>27))&1)m.dcache_range(m.load32(ctx+0x0c),m.load32(ctx+0x10),true,true);
        m.store32(ctx,codec_magic);
        require_atrac3plus(codec,mono?"sceAudiocodecInitMono":"sceAudiocodecInit");
        m.store32(ctx+0x08,0);
        if(m.load32(ctx+0x14)!=1){m.store32(ctx+0x08,0x8001);me_result(audio_error(-3),646);return;}
        unsigned channels,rate,frame;atrac3plus_format(ctx,channels,rate,frame);
        m.store32(ctx+0x3c,channels);
        if(!rate){me_result(audio_error(-3),646);return;}
        m.store32(ctx+0x34,rate);m.store32(ctx+0x40,frame);
        if(!channels){m.store32(ctx+0x08,0x202);me_result(audio_error(-3),646);return;}
        if(mono&&channels!=1){me_result(audio_error(-1),56);return;}
        static constexpr std::array<unsigned,8> outputs{0,2,2,3,4,6,7,8};
        const unsigned output=mono?1:outputs[channels];m.store32(ctx+0x48,output);
        m.store32(ctx+0x44,frame*8*rate/2048/1000);
        if(rate!=44100&&rate!=48000){m.store32(ctx+0x08,0x201);me_result(audio_error(-3),646);return;}
        if(frame>0x1000){m.store32(ctx+0x08,0x203);me_result(audio_error(-3),646);return;}
        if(channels>2)throw psprecomp::Error("ATRAC3plus with more than two channels is not modelled");
        std::shared_ptr<void> decoder(psp_atrac_create(1,int(channels),int(frame),nullptr,0),&psp_atrac_destroy);
        if(!decoder.get())throw psprecomp::Error("ATRAC3plus decoder creation failed");
        a.audio[ctx]=Avcodec::Audio{codec,frame,channels,output,std::move(decoder),false};
        me_result(0,channels==1?524:646);
    };
    audio_bind(0x5B37EB1D,"sceAudiocodecInit",[audio_init]{audio_init(false);});
    audio_bind(0x3DD7EE1A,"sceAudiocodecInitMono",[audio_init]{audio_init(true);});
    audio_bind(0x70A703F8,"sceAudiocodecDecode",[this,&a,audio_front,user_range,require_atrac3plus,me_result,audio_error,read_bytes]{
        const auto ctx=kernel_.arg(0),codec=kernel_.arg(1);auto& m=kernel_.memory;
        if(const auto status=audio_front(ctx,codec,0x68)){kernel_.result(status);return;}
        if(!user_range(m.load32(ctx+0x0c),m.load32(ctx+0x10))||!user_range(m.load32(ctx+0x18),0x10000)||!user_range(m.load32(ctx+0x20),0x10000)){kernel_.result(0x80000023);return;}
        require_atrac3plus(codec,"sceAudiocodecDecode");
        const bool header=m.load32(ctx+0x30)!=0;
        const auto input=m.load32(ctx+0x18),output=m.load32(ctx+0x20);
        m.dcache_range(input,header?0x100a:m.load32(ctx+0x40)+2,true,false);
        const auto output_bytes=m.load32(ctx+0x48)<<12;m.dcache_range(output,output_bytes,true,true);
        auto it=a.audio.find(ctx);if(it==a.audio.end())throw psprecomp::Error("sceAudiocodecDecode without an initialized ATRAC3plus context");
        auto& s=it->second;
        auto fail=[&](unsigned error,unsigned usec){m.store32(ctx+0x08,error);m.store32(ctx+0x1c,0);m.store32(ctx+0x24,0);me_result(audio_error(-3),usec);};
        std::vector<std::uint8_t> bytes(s.frame+(header?8:0));read_bytes(input,bytes);
        if(header){
            if(bytes[0]!=0x0f||bytes[1]!=0xd0){fail(0x211,142);return;}
            if(((bytes[2]>>2)&7)!=s.channels){fail(0x213,142);return;}
        }
        std::array<float,2048> left{},right{};int samples=0;
        if(psp_atrac_decode(s.decoder.get(),bytes.data()+(header?8:0),int(s.frame),left.data(),right.data(),2048,&samples)<0){fail(0x20a,214);return;}
        // Observed: the first frame after Init primes the decoder and yields no samples.
        if(!s.primed){s.primed=true;samples=0;}
        auto pcm=[](float value){return static_cast<std::uint16_t>(std::clamp(static_cast<int>(std::lrint(std::clamp(value,-1.0f,1.0f)*32768)),-32768,32767));};
        for(int i=0;i<samples;++i){
            if(s.output==1)m.device_store16(output+2*i,pcm(left[i]));
            else{m.device_store16(output+4*i,pcm(left[i]));m.device_store16(output+4*i+2,pcm(s.channels==1?left[i]:right[i]));}
        }
        m.store32(ctx+0x08,0);m.store32(ctx+0x1c,s.frame+(header?8:0));m.store32(ctx+0x24,unsigned(samples)*s.output*2);
        me_result(0,s.channels==1?1500+bytes.size()*84/100:1815+bytes.size()*158/100);
    });
    for(auto [nid,name]:{std::pair{0x8ACA11D5u,"sceAudiocodecGetInfo"},{0x59176A0Fu,"sceAudiocodecAlcExtendParameter"}})
        audio_bind(nid,name,[name=std::string(name)]{throw psprecomp::Error(name+" is not modelled");});

    // ---- sceMpegbase (user) / sceMpegbase_driver ----
    auto base_bind=[&](unsigned nid,const char* name,std::function<void()> function){
        kernel_.bind("sceMpegbase",nid,name,function);kernel_.bind("sceMpegbase_driver",nid,name,std::move(function));
    };
    // avcodec+0x3af0: buffer width and the 22-byte CSC matrix; the pixel mode returns to 0.
    auto csc_init=[this,&a,user_range](unsigned width,unsigned matrix,bool user_matrix){
        if(user_matrix&&!user_range(matrix,0x16)){kernel_.result(0x80000023);return;}
        a.csc_width=width;a.csc_mode=0;
        if(user_matrix)for(unsigned i=0;i<22;++i)a.csc_matrix[i]=kernel_.memory.load8(matrix+i);else a.csc_matrix=Avcodec::builtin_matrix;
        kernel_.result(0);
    };
    base_bind(0x492B5E4B,"sceMpegBaseCscInit",[this,csc_init]{csc_init(kernel_.arg(0),0,false);});
    base_bind(0xAC9E717E,"sceMpegBaseCscInitMatrix",[this,csc_init]{csc_init(kernel_.arg(0),kernel_.arg(1),true);});
    base_bind(0x0530BE4E,"sceMpegBaseCscSetPixelMode",[this,&a]{a.csc_mode=kernel_.arg(0)&0xffff;kernel_.result(0);});
    // Converts one picture (struct: height and width in macroblocks, then eight plane buffers) to
    // RGB lines of `width` pixels; rows [top,bottom) and columns [left,right) of the picture.
    auto csc=[this,&a,read_bytes](unsigned rgb,unsigned rgb2,unsigned width,unsigned picture,unsigned left,unsigned top,unsigned right,unsigned bottom){
        auto& m=kernel_.memory;
        if(a.csc_matrix!=Avcodec::builtin_matrix)throw psprecomp::Error("Custom AVC CSC matrix is not modelled");
        if(a.csc_mode>3)throw psprecomp::Error("AVC CSC pixel mode is not modelled: "+std::to_string(a.csc_mode));
        if(rgb2||m.load32(picture+8))throw psprecomp::Error("Field AVC CSC output is not modelled");
        const unsigned rows=m.load32(picture)*16,columns=m.load32(picture+4)*16;
        if(!rows||!columns||rows>1024||columns>1024)throw psprecomp::Error("AVC CSC picture size is not modelled");
        const PictureLayout layout(columns,rows);std::array<std::vector<std::uint8_t>,8> planes;
        for(unsigned i=0;i<8;++i){planes[i].resize(layout.size[i]);read_bytes(m.load32(picture+0x10+4*i),planes[i]);}
        static constexpr std::array<unsigned,4> formats{3,0,1,2};const auto format=formats[a.csc_mode];
        const unsigned bytes=format==3?4:2;
        right=std::min(right,columns);bottom=std::min(bottom,rows);
        for(unsigned y=top;y<bottom;++y)for(unsigned x=left;x<right&&x-left<width;++x){
            const auto [lb,lo]=planar_position(0,x,y,rows);const auto [cb,co]=planar_position(1,x/2,y/2,rows);
            // Observed: the CSC leaves alpha clear.
            const auto value=pixel_from_rgb(rgb_from_ycbcr(planes[lb][lo],planes[cb][co],planes[cb][co+1]),format,false);
            const auto at=rgb+((y-top)*width+(x-left))*bytes;
            if(bytes==4)m.device_store32(at,value);else m.device_store16(at,static_cast<std::uint16_t>(value));
        }
    };
    base_bind(0x91929A21,"sceMpegBaseCscAvc",[this,&a,user_range,csc,me_result]{
        const auto rgb=kernel_.arg(0),rgb2=kernel_.arg(1),picture=kernel_.arg(3);auto& m=kernel_.memory;
        auto width=kernel_.arg(2);
        // avcodec sceMpegBaseCscAvc checks: picture struct, planes, then the output lines.
        if(!user_range(picture,0x30)){kernel_.result(0x80000023);return;}
        const auto blocks=m.load32(picture)*m.load32(picture+4),luma=blocks*64,chroma=blocks*32;
        if(!width)width=a.csc_width;
        const auto out=width*m.load32(picture+4)*4;
        for(unsigned i=0;i<8;++i)if(!user_range(m.load32(picture+0x10+4*i),i<4?luma:chroma)){kernel_.result(0x80000023);return;}
        if(!user_range(rgb,out)||(rgb2&&!user_range(rgb2,out))){kernel_.result(0x80000023);return;}
        csc(rgb,rgb2,width,picture,0,0,UINT32_MAX,UINT32_MAX);
        const auto rows=m.load32(picture)*16,columns=m.load32(picture+4)*16;
        me_result(0,std::max<std::uint64_t>(1,2400ull*columns*rows/(480*272)),false);
    });
    base_bind(0x304882E1,"sceMpegBaseCscAvcRange",[this,&a,user_range,csc,me_result]{
        const auto rgb=kernel_.arg(0),rgb2=kernel_.arg(1),range=kernel_.arg(2),picture=kernel_.arg(4);auto& m=kernel_.memory;
        auto width=kernel_.arg(3);if(!width)width=a.csc_width;
        if(!user_range(picture,0x30)||!user_range(range,0x10)){kernel_.result(0x80000023);return;}
        const auto x=m.load32(range)*16,y=m.load32(range+4)*16,w=m.load32(range+8)*16,h=m.load32(range+12)*16;
        csc(rgb,rgb2,width,picture,x,y,x+w,y+h);
        me_result(0,std::max<std::uint64_t>(1,2400ull*w*h/(480*272)),false);
    });
    base_bind(0x7AC0321A,"sceMpegBaseYCrCbCopy",[this,user_range,read_bytes,&a]{
        const auto destination=kernel_.arg(0),source=kernel_.arg(1),flags=kernel_.arg(2);auto& m=kernel_.memory;
        if(!user_range(destination,0x30)||!user_range(source,0x30)){kernel_.result(0x80000023);return;}
        // Unlike the CSC structs, these hold the picture height and width in pixels.
        const unsigned rows=m.load32(source),columns=m.load32(source+4);
        if(!rows||!columns||rows>1024||columns>1024)throw psprecomp::Error("YCrCb copy size is not modelled");
        const PictureLayout layout(columns,rows);
        if(layout.size[0]>0xbff40){kernel_.result(0x80000104);return;}
        for(unsigned i=0;i<8;++i){
            if(!((flags&1)&&(i==0||i==1||i==4||i==5))&&!((flags&2)&&(i==2||i==3||i==6||i==7)))continue;
            std::vector<std::uint8_t> bytes(layout.size[i]);read_bytes(m.load32(source+0x10+4*i),bytes);
            const auto to=m.load32(destination+0x10+4*i);
            if(MediaEngine::address(to)){auto* p=a.engine.span(to,bytes.size());std::copy(bytes.begin(),bytes.end(),p);}
            else m.device_copy_in(to,bytes);
        }
        kernel_.result(0);
    });
    base_bind(0xBEA18F91,"sceMpegBasePESpacketCopy",[this,&a]{
        // List of {source, destination, next, size} packets (sceMpegLLI), copied by DMA until next is 0.
        auto& m=kernel_.memory;
        for(unsigned node=kernel_.arg(0),count=0;node;node=m.load32(node+8)){
            if(++count>4096)throw psprecomp::Error("PES packet list does not terminate");
            const auto from=m.load32(node),to=m.load32(node+4),size=m.load32(node+12)&0xfff;
            std::vector<std::uint8_t> bytes(size);m.dcache_range(from,size,true,false);m.device_copy_out(from,bytes);
            if(MediaEngine::address(to)){auto* p=a.engine.span(to,size);std::copy(bytes.begin(),bytes.end(),p);}
            else m.device_copy_in(to,bytes);
        }
        kernel_.result(0);
    });
    for(auto [nid,name]:{std::pair{0xBE45C284u,"sceMpegBaseYCrCbCopyVme"},{0xCE8EB837u,"sceMpegBaseCscVme"}})
        base_bind(nid,name,[name=std::string(name)]{throw psprecomp::Error(name+" is not modelled");});
}
MediaServices::~MediaServices()=default;
MediaServices::MediaServices(Kernel& kernel,UtilityModules& modules):kernel_(kernel),modules_(modules),avcodec_(std::make_unique<Avcodec>()) {
    // Loading or unloading AVCODEC drops every codec instance and the ME memory they held.
    modules.provide(0x300,"AVCODEC",[this]{avcodec_->clear();},[this]{avcodec_->clear();});
    modules.provide(0x302,"ATRAC3PLUS",[this]{if(!modules_.audio_codec())throw psprecomp::Error("ATRAC requires an audio codec");},[this]{atrac_.clear();});
    register_atrac();
    register_avcodec();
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
    if(stream.linear()){stream.read=offset;stream.buffered=stream.loaded>offset?stream.loaded-offset:0;}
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
    // libatrac3plus+0x32C: SetData is the halfway setup with readSize == bufferSize. A buffer that holds the
    // whole file but only readSize of it loaded is status 3 (+0x2A04); AddStreamData then appends the rest.
    auto set_data=[this,free_id](bool allocate,bool halfway) {
        require_module(0x302);
        auto* stream=allocate?nullptr:find_atrac(kernel_.arg(0));
        if(!allocate&&!stream)return;
        const auto address=kernel_.arg(allocate?0:1),read_size=kernel_.arg(allocate?1:2),size=halfway?kernel_.arg(allocate?2:3):read_size;
        if(size<read_size){kernel_.result(0x80630013);return;}
        if((address&3)||!read_size||!kernel_.memory.contains(address,size)){kernel_.result(0x80630001);return;}
        std::vector<std::uint8_t> header(std::min(read_size,65536u));kernel_.memory.copy_out(address,header);
        AtracFormat format;
        try{format=atrac_format(header);}catch(const std::exception&){kernel_.result(0x80630006);return;}
        const auto id=allocate?free_id(format.codec):kernel_.arg(0);
        if(allocate&&id>=6){kernel_.result(id);return;}
        std::unique_ptr<Atrac> pending;
        if(allocate){pending=std::make_unique<Atrac>();stream=pending.get();stream->codec=format.codec;}
        if(format.codec!=stream->codec){kernel_.result(0x80630007);return;}
        const auto end=std::uint64_t(format.data_offset)+format.data_bytes;
        if(size<end&&read_size<format.data_offset+format.block_bytes*2){kernel_.result(0x80630011);return;}
        void* decoder=psp_atrac_create(format.codec,format.channels,format.block_bytes,format.extra.data(),format.extra.size());
        if(!decoder){kernel_.result(0x80630008);return;}
        psp_atrac_destroy(stream->decoder);stream->decoder=decoder;stream->format=std::move(format);
        stream->buffer=address;stream->capacity=size;stream->read=stream->format.data_offset;
        stream->loaded=static_cast<unsigned>(std::min<std::uint64_t>(read_size,end));
        stream->write=stream->loaded%size;stream->buffered=stream->loaded-stream->read;stream->position=0;stream->loops=0;
        stream->resident=read_size>=end;
        stream->skip=stream->format.delay+(stream->codec?368:69);
        const unsigned frame_samples=stream->codec?2048:1024;
        while(stream->skip>=frame_samples){if(!audio_frame(*stream))return;stream->skip-=frame_samples;}
        stream->offer=0;
        if(allocate)atrac_[id]=std::move(pending);
        kernel_.result(allocate?id:0);
    };
    bind(0x0E2A73AB,"sceAtracSetData",[set_data]{set_data(false,false);});
    bind(0x7A20E7AF,"sceAtracSetDataAndGetID",[set_data]{set_data(true,false);});
    bind(0x0FAE370E,"sceAtracSetHalfwayBufferAndGetID",[set_data]{set_data(true,true);});
    bind(0x83E85EA0,"sceAtracGetSecondBufferInfo",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto& format=stream->format;
        const bool trailer=!stream->linear()&&format.loop&&format.loop->end+1<format.samples;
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
        // libatrac3plus+0x9B4: nothing to add once all data is loaded; a halfway buffer takes the rest of the
        // file without a prior GetStreamDataInfo and becomes all-loaded when it is complete.
        if(stream->resident){kernel_.result(0x80630009);return;}
        if(stream->linear()){
            const auto rest=stream->format.data_offset+stream->format.data_bytes-stream->loaded;
            if(size>rest){kernel_.result(0x80630018);return;}
            stream->write+=size;stream->buffered+=size;stream->loaded+=size;stream->offer=0;stream->resident=size==rest;kernel_.result(0);return;
        }
        if(size>stream->offer){kernel_.result(0x80630018);return;}
        stream->write=(stream->write+size)%stream->capacity;stream->buffered+=size;stream->loaded+=size;stream->offer=0;kernel_.result(0);
    });
    bind(0x6A8C3CD5,"sceAtracDecodeData",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        if(stream->format.samples&&stream->position>=stream->format.samples){kernel_.result(0x80630024);return;}
        if(stream->loops&&!stream->linear()&&stream->format.loop->end+1<stream->format.samples){kernel_.result(0x80630012);return;}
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
    // libatrac3plus+0xF3C/+0x101C: a seek counts from the delayed sample (sample + fact and codec delay, +0x298C).
    // +0x32B4 fills SceAtracBufferInfo {first: write pointer, writable, minimum, file offset; second: the same}.
    // Status 6 (a loop before the end while streaming) needs the second buffer, which is never set here.
    struct Seek {std::array<unsigned,8> info{};int first{};};
    auto seek_info=[this](Atrac& stream,unsigned sample)->std::optional<Seek>{
        const auto& format=stream.format;
        if(!stream.linear()&&format.loop&&format.loop->end+1<format.samples){kernel_.result(0x80630012);return {};}
        if(sample>=format.samples){kernel_.result(0x80630015);return {};}
        const unsigned shift=stream.codec?11:10,codec_delay=stream.codec?368:69,block=format.block_bytes,end=format.data_offset+format.data_bytes;
        const unsigned delayed=sample+format.delay+codec_delay,frame=delayed>>shift;const bool early=(delayed&((1u<<shift)-1))<codec_delay;
        // +0x2348: decoding restarts one frame before the sample's, or two inside the codec delay (+0x23D4).
        Seek seek;seek.first=int(frame)-1-(early&&frame!=1?1:0);
        const unsigned offset=format.data_offset+static_cast<unsigned>(seek.first)*block;
        seek.info[0]=seek.info[4]=stream.buffer;
        if(stream.resident)return seek;
        if(stream.linear()) {  // +0x3308: the rest of the file is appended at the loaded end
            const auto need=format.data_offset+(frame+1)*block;
            seek.info[0]=stream.buffer+stream.loaded;seek.info[1]=end-stream.loaded;seek.info[2]=need>stream.loaded?need-stream.loaded:0;seek.info[3]=stream.loaded;
            return seek;
        }
        seek.info[1]=std::min(end-offset,stream.capacity/block*block);seek.info[2]=(early?3:2)*block;seek.info[3]=offset;  // +0x33BC
        return seek;
    };
    bind(0x2DD3E298,"sceAtracGetBufferInfoForResetting",[this,seek_info]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto seek=seek_info(*stream,kernel_.arg(1));if(!seek)return;
        for(unsigned i=0;i<8;++i)kernel_.memory.store32(kernel_.arg(2)+4*i,seek->info[i]);kernel_.result(0);
    });
    // +0x3540: the written sizes must lie within the reported minimum and writable bytes.
    bind(0x644E5607,"sceAtracResetPlayPosition",[this,seek_info]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const auto sample=kernel_.arg(1),first_bytes=kernel_.arg(2),second_bytes=kernel_.arg(3);
        const auto seek=seek_info(*stream,sample);if(!seek)return;
        if(first_bytes<seek->info[2]||first_bytes>seek->info[1]){kernel_.result(0x80630016);return;}
        if(second_bytes<seek->info[6]||second_bytes>seek->info[5]){kernel_.result(0x80630017);return;}
        auto& format=stream->format;const unsigned frame_samples=stream->codec?2048:1024,block=format.block_bytes,end=format.data_offset+format.data_bytes;
        void* decoder=psp_atrac_create(format.codec,format.channels,block,format.extra.data(),format.extra.size());
        if(!decoder)throw psprecomp::Error("ATRAC reset decoder creation failed");
        psp_atrac_destroy(stream->decoder);stream->decoder=decoder;
        // Before the first frame there is no history to rebuild: decoding starts at frame 0, as after SetData.
        const auto first=static_cast<unsigned>(std::max(seek->first,0)),start=format.data_offset+first*block;
        stream->position=sample;stream->skip=sample+format.delay+(stream->codec?368:69)-first*frame_samples;stream->offer=0;
        if(stream->linear()) {
            if(!stream->resident){stream->loaded+=first_bytes;stream->write+=first_bytes;stream->resident=stream->loaded>=end;}
            stream->read=start;stream->buffered=stream->loaded>start?stream->loaded-start:0;
        } else {
            const auto skipped=start-seek->info[3];  // bytes of the reported range before the decoding start
            stream->read=skipped;stream->buffered=first_bytes-skipped;stream->write=first_bytes%stream->capacity;stream->loaded=seek->info[3]+first_bytes;
        }
        kernel_.result(0);
    });
    // libatrac3plus+0x170C: kbit/s from the block size (352.8 = 44100*8/1000 per 1024-sample unit); ATRAC3plus
    // rounds to a multiple of 16, ATRAC3 to the nearest kbit/s.
    bind(0xA554A158,"sceAtracGetBitrate",[this]{
        auto* stream=find_atrac(kernel_.arg(0));if(!stream)return;
        if(!stream->decoder){kernel_.result(0x80630010);return;}
        const unsigned rate=stream->format.block_bytes*352800u/1000u;
        kernel_.memory.store32(kernel_.arg(1),stream->codec?((rate>>11)+8)&~15u:(rate+511)>>10);kernel_.result(0);
    });
    bind(0x61EB33F5,"sceAtracReleaseAtracID",[this]{require_module(0x302);kernel_.result(atrac_.erase(kernel_.arg(0))?0:0x80630005);});
}
}
