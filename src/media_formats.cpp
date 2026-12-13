#include "media_formats.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <string_view>

namespace pspnative {
namespace {
// A PES packet's timestamp goes to the first unit commencing in its payload range [offset,end); later units carry none.
template<class Stamp> const Stamp* take_stamp(std::vector<Stamp>& stamps,std::size_t start) {
    for(auto& stamp:stamps)if(stamp.offset<=start&&start<stamp.end){stamp.end=0;return &stamp;}
    return nullptr;
}
template<class Stamp> void retire_stamps(std::vector<Stamp>& stamps,std::size_t consumed) {
    std::erase_if(stamps,[&](const Stamp& stamp){return stamp.end<=consumed;});
    for(auto& stamp:stamps){stamp.offset=stamp.offset>consumed?stamp.offset-consumed:0;stamp.end-=consumed;}
}
unsigned le16(std::span<const std::uint8_t> b,unsigned p) {return b[p]|(unsigned(b[p+1])<<8);}
unsigned le32(std::span<const std::uint8_t> b,unsigned p) {return le16(b,p)|(le16(b,p+2)<<16);}
unsigned be16(std::span<const std::uint8_t> b,unsigned p) {return (unsigned(b[p])<<8)|b[p+1];}
bool magic(std::span<const std::uint8_t> b,std::string_view word) {return b.size()>=word.size()&&std::equal(word.begin(),word.end(),b.begin());}
}
AtracFormat atrac_format(std::span<const std::uint8_t> bytes) {
    if(bytes.size()<12||!magic(bytes,"RIFF")||!magic(bytes.subspan(8),"WAVE"))throw psprecomp::Error("ATRAC requires a RIFF WAVE header");
    const std::uint64_t length=std::uint64_t(le32(bytes,4))+8;
    AtracFormat format;bool found=false;std::optional<AtracFormat::Loop> raw_loop;
    unsigned loop_origin=0;
    for(std::uint64_t at=12;at+8<=bytes.size()&&at+8<=length;) {
        const auto tag=bytes.subspan(static_cast<std::size_t>(at),4);const auto size=le32(bytes,static_cast<unsigned>(at+4));
        const auto start=at+8,end=start+size;
        if(end>length)throw psprecomp::Error("ATRAC chunk exceeds RIFF length");
        if(magic(tag,"data")) {
            if(!found)throw psprecomp::Error("ATRAC data precedes its format");
            format.data_offset=static_cast<unsigned>(start);format.data_bytes=size;
            if(end>UINT32_MAX||size%format.block_bytes)throw psprecomp::Error("ATRAC data range/frame alignment is invalid");
            const auto decoded=std::uint64_t(size/format.block_bytes)*(format.codec?2048:1024),skip=std::uint64_t(format.delay)+(format.codec?368:69);
            if(decoded<=skip||decoded-skip>UINT32_MAX)throw psprecomp::Error("ATRAC sample range is invalid");
            if(!format.samples)format.samples=static_cast<unsigned>(decoded-skip);
            if(format.samples>decoded-skip)throw psprecomp::Error("ATRAC fact samples exceed encoded frames");
            if(raw_loop){
                if(raw_loop->start<loop_origin||raw_loop->end<raw_loop->start)throw psprecomp::Error("Invalid ATRAC loop range");
                format.loop=AtracFormat::Loop{raw_loop->start-loop_origin,raw_loop->end-loop_origin};
                if(format.loop->end>=format.samples)throw psprecomp::Error("ATRAC loop exceeds sample count");
            }
            return format;
        }
        if(end>bytes.size())throw psprecomp::Error("Incomplete ATRAC stream header");
        const auto data=bytes.subspan(static_cast<std::size_t>(start),size);
        if(magic(tag,"fmt ")) {
            if(size<18)throw psprecomp::Error("Truncated ATRAC format");
            const auto codec=le16(data,0),extra=le16(data,16);
            if(extra>size-18)throw psprecomp::Error("Truncated ATRAC format extension");
            format.channels=le16(data,2);format.sample_rate=le32(data,4);format.block_bytes=le16(data,12);
            if(format.channels<1||format.channels>2||format.sample_rate!=44100||!format.block_bytes||format.block_bytes>4096)throw psprecomp::Error("Unsupported PSP ATRAC format");
            if(codec==0x270)format.codec=0;
            else if(codec==0xfffe) {
                constexpr std::uint8_t guid[]={0xbf,0xaa,0x23,0xe9,0x58,0xcb,0x71,0x44,0xa1,0x19,0xff,0xfa,0x01,0xe4,0xce,0x62};
                if(size<40||!std::equal(std::begin(guid),std::end(guid),data.begin()+24))throw psprecomp::Error("Unsupported RIFF codec GUID");
                format.codec=1;
            } else throw psprecomp::Error("RIFF stream is not ATRAC3/ATRAC3+");
            format.extra.assign(data.begin()+18,data.begin()+18+extra);found=true;
        } else if(magic(tag,"fact")&&size>=4) {
            format.samples=le32(data,0);
            // Extended fact separates the encoder delay from the origin of smpl coordinates.
            format.delay=size>=8?le32(data,4):0;
            loop_origin=size>=12?le32(data,8):format.delay;
        } else if(magic(tag,"smpl")) {
            if(size<36)throw psprecomp::Error("Truncated ATRAC sample-loop header");
            const auto count=le32(data,28);if(std::uint64_t(count)*24>size-36)throw psprecomp::Error("Truncated ATRAC loop entries");
            if(count){if(le32(data,40)!=0||le32(data,52)!=0)throw psprecomp::Error("Unsupported non-forward/fractional ATRAC loop");raw_loop=AtracFormat::Loop{le32(data,44),le32(data,48)};}
        }
        at=end+(size&1);
    }
    throw psprecomp::Error("ATRAC data chunk is absent from the supplied header");
}
std::vector<MpegPacket> MpegDemux::push(std::span<const std::uint8_t> bytes) {
    if(bytes.size()>4*1024*1024 || pending_.size()+bytes.size()>8*1024*1024)throw psprecomp::Error("MPEG packet buffer budget exceeded");
    pending_.insert(pending_.end(),bytes.begin(),bytes.end());std::size_t at=0;std::vector<MpegPacket> packets;
    while(pending_.size()-at>=4) {
        const auto b=std::span(pending_).subspan(at);
        if(b[0]||b[1]||b[2]!=1)throw psprecomp::Error("Invalid MPEG program-stream packet prefix");
        const unsigned id=b[3];
        if(id==0xb9){ended_=true;at+=4;continue;}
        if(id==0xba) {
            if(b.size()<14)break;
            if((b[4]&0xc0)!=0x40)throw psprecomp::Error("Unsupported MPEG-1 pack header");
            const auto size=14+(b[13]&7);if(b.size()<size)break;at+=size;continue;
        }
        if(b.size()<6)break;
        if(id<0xbb)throw psprecomp::Error("Invalid MPEG program-stream identifier");
        const auto size=6+be16(b,4);if(size==6)throw psprecomp::Error("Unbounded MPEG PES packet");if(b.size()<size)break;
        if((id>=0xe0&&id<=0xef)||id==0xbd) {
            if(size<9||(b[6]&0xc0)!=0x80||9u+b[8]>size)throw psprecomp::Error("Invalid MPEG-2 PES header");
            MpegPacket packet;packet.stream=id;
            if(b[7]&0x80) {
                if(b[8]<5 || !(b[9]&1) || !(b[11]&1) || !(b[13]&1))throw psprecomp::Error("Invalid MPEG PES timestamp");
                packet.pts=(std::uint64_t((b[9]>>1)&7)<<30)|(std::uint64_t(b[10])<<22)|(std::uint64_t(b[11]>>1)<<15)|(std::uint64_t(b[12])<<7)|(b[13]>>1);
            }
            if((b[7]&0xc0)==0xc0){if(b[8]<10||!(b[14]&1)||!(b[16]&1)||!(b[18]&1))throw psprecomp::Error("Invalid MPEG decode timestamp");packet.dts=(std::uint64_t((b[14]>>1)&7)<<30)|(std::uint64_t(b[15])<<22)|(std::uint64_t(b[16]>>1)<<15)|(std::uint64_t(b[17])<<7)|(b[18]>>1);}
            packet.payload.assign(b.begin()+9+b[8],b.begin()+size);packets.push_back(std::move(packet));
        }
        at+=size;
    }
    pending_.erase(pending_.begin(),pending_.begin()+at);return packets;
}
std::vector<AvcUnit> AvcAssembler::push(const MpegPacket& packet,bool finish) {
    if(pending_.size()+packet.payload.size()>8*1024*1024)throw psprecomp::Error("AVC access-unit buffer budget exceeded");
    if(packet.pts)timestamps_.push_back({pending_.size(),pending_.size()+packet.payload.size(),*packet.pts,packet.dts});
    pending_.insert(pending_.end(),packet.payload.begin(),packet.payload.end());
    std::vector<std::size_t> starts;
    for(std::size_t i=0;i+3<pending_.size();++i) {
        unsigned prefix=0;
        if(!pending_[i]&&!pending_[i+1]) {
            if(pending_[i+2]==1)prefix=3;
            else if(i+4<pending_.size()&&!pending_[i+2]&&pending_[i+3]==1)prefix=4;
        }
        if(prefix) {if((pending_[i+prefix]&31)==9)starts.push_back(i);i+=prefix-1;}
    }
    if(finish&&!pending_.empty())starts.push_back(pending_.size());
    std::vector<AvcUnit> units;std::size_t consumed=0;
    for(std::size_t i=1;i<starts.size();++i) {
        AvcUnit unit{std::vector<std::uint8_t>(pending_.begin()+consumed,pending_.begin()+starts[i]),{},{}};
        if(const auto* stamp=take_stamp(timestamps_,starts[i-1])){unit.pts=stamp->pts;unit.dts=stamp->dts;}
        units.push_back(std::move(unit));consumed=starts[i];
    }
    if(consumed){retire_stamps(timestamps_,consumed);pending_.erase(pending_.begin(),pending_.begin()+consumed);}
    return units;
}
std::vector<AvcUnit> PsmfAudioAssembler::push(const MpegPacket& packet) {
    if(packet.stream!=0xbd||packet.payload.size()<4)throw psprecomp::Error("Invalid PSMF audio PES header");
    if(pending_.size()+packet.payload.size()-4>65536)throw psprecomp::Error("PSMF audio assembly budget exceeded");
    if(packet.pts)timestamps_.push_back({pending_.size(),pending_.size()+packet.payload.size()-4,*packet.pts});
    pending_.insert(pending_.end(),packet.payload.begin()+4,packet.payload.end());
    std::vector<AvcUnit> units;std::size_t consumed=0;
    while(pending_.size()-consumed>=8){
        const auto b=std::span(pending_).subspan(consumed);
        if(b[0]!=15||b[1]!=208)throw psprecomp::Error("Invalid PSMF ATRAC sync header");
        const unsigned bytes=((((b[2]&3)<<8)|b[3])+1)*8,total=bytes+8;
        if(total>2112)throw psprecomp::Error("PSMF ATRAC access unit exceeds ES capacity");if(b.size()<total)break;
        AvcUnit unit{std::vector<std::uint8_t>(b.begin(),b.begin()+total),{},{}};
        if(const auto* stamp=take_stamp(timestamps_,consumed))unit.pts=stamp->pts;
        units.push_back(std::move(unit));consumed+=total;
    }
    if(consumed){retire_stamps(timestamps_,consumed);pending_.erase(pending_.begin(),pending_.begin()+consumed);}
    return units;
}
}
