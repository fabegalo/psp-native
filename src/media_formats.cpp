#include "media_formats.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <string_view>

namespace pspnative {
namespace {
unsigned le16(std::span<const std::uint8_t> b,unsigned p) {return b[p]|(unsigned(b[p+1])<<8);}
unsigned le32(std::span<const std::uint8_t> b,unsigned p) {return le16(b,p)|(le16(b,p+2)<<16);}
unsigned be16(std::span<const std::uint8_t> b,unsigned p) {return (unsigned(b[p])<<8)|b[p+1];}
bool magic(std::span<const std::uint8_t> b,std::string_view word) {return b.size()>=word.size()&&std::equal(word.begin(),word.end(),b.begin());}
}
AtracFormat atrac_format(std::span<const std::uint8_t> bytes) {
    if(bytes.size()<12||!magic(bytes,"RIFF")||!magic(bytes.subspan(8),"WAVE"))throw psprecomp::Error("ATRAC requires a RIFF WAVE header");
    const std::uint64_t length=std::uint64_t(le32(bytes,4))+8;
    AtracFormat format;bool found=false;
    for(std::uint64_t at=12;at+8<=bytes.size()&&at+8<=length;) {
        const auto tag=bytes.subspan(static_cast<std::size_t>(at),4);const auto size=le32(bytes,static_cast<unsigned>(at+4));
        const auto start=at+8,end=start+size;
        if(end>length)throw psprecomp::Error("ATRAC chunk exceeds RIFF length");
        if(magic(tag,"data")) {
            if(!found)throw psprecomp::Error("ATRAC data precedes its format");
            format.data_offset=static_cast<unsigned>(start);format.data_bytes=size;
            if(size%format.block_bytes)throw psprecomp::Error("ATRAC data is not a whole number of frames");return format;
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
            format.samples=le32(data,0);if(size>=8)format.delay=le32(data,4);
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
        if(id==0xb9){at+=4;continue;}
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
            packet.payload.assign(b.begin()+9+b[8],b.begin()+size);packets.push_back(std::move(packet));
        }
        at+=size;
    }
    pending_.erase(pending_.begin(),pending_.begin()+at);return packets;
}
std::vector<AvcUnit> AvcAssembler::push(const MpegPacket& packet,bool finish) {
    if(pending_.size()+packet.payload.size()>8*1024*1024)throw psprecomp::Error("AVC access-unit buffer budget exceeded");
    if(packet.pts)timestamps_.emplace_back(pending_.size(),*packet.pts);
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
        std::optional<std::uint64_t> time;
        for(const auto& [offset,pts]:timestamps_) {if(offset>starts[i-1])break;time=pts;}
        if(!time)throw psprecomp::Error("AVC access unit has no presentation timestamp");
        units.push_back({std::vector<std::uint8_t>(pending_.begin()+consumed,pending_.begin()+starts[i]),*time});consumed=starts[i];
    }
    if(consumed) {
        std::optional<std::uint64_t> previous;
        std::vector<std::pair<std::size_t,std::uint64_t>> kept;
        for(auto [offset,pts]:timestamps_) {if(offset<=consumed)previous=pts;else kept.emplace_back(offset-consumed,pts);}
        if(previous)kept.insert(kept.begin(),{0,*previous});timestamps_=std::move(kept);
        pending_.erase(pending_.begin(),pending_.begin()+consumed);
    }
    return units;
}
}
