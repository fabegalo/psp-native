#include "h264_headers.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <utility>

namespace pspnative {
namespace {
class Bits {
public:
    // Drops the NAL header and the emulation prevention bytes of the part that is read.
    explicit Bits(std::span<const std::uint8_t> unit) {
        unsigned zeros=0;
        for(auto byte:unit.subspan(std::min<std::size_t>(1,unit.size()),std::min<std::size_t>(unit.size()?unit.size()-1:0,512))) {
            if(zeros>=2&&byte==3){zeros=0;continue;}
            bytes_.push_back(byte);zeros=byte?0:zeros+1;
        }
    }
    unsigned u(unsigned count) {
        unsigned value=0;
        while(count--) {
            if(at_>=bytes_.size()*8)throw psprecomp::Error("Truncated H.264 header");
            value=(value<<1)|((bytes_[at_/8]>>(7-at_%8))&1);++at_;
        }
        return value;
    }
    bool flag() {return u(1)!=0;}
    unsigned ue() {
        unsigned zeros=0;while(!u(1))if(++zeros>31)throw psprecomp::Error("Invalid H.264 Exp-Golomb code");
        return zeros?((1u<<zeros)-1+u(zeros)):0;
    }
    int se() {const auto code=ue();return code&1?static_cast<int>(code/2+1):-static_cast<int>(code/2);}
private:
    std::vector<std::uint8_t> bytes_;
    std::size_t at_{};
};
// Table A-1: MaxDpbMbs of each level.
unsigned picture_buffer(unsigned level,bool constrained,unsigned macroblocks) {
    static constexpr std::pair<unsigned,unsigned> limits[]{{10,396},{11,900},{13,2376},{20,2376},{21,4752},{30,8100},{31,18000},{32,20480},{41,32768},{42,34816},{50,110400}};
    unsigned limit=184320;
    if(level==11&&constrained)limit=396;
    else for(const auto& [last,size]:limits)if(level<=last){limit=size;break;}
    return std::min(limit/macroblocks,16u);
}
void skip_hrd(Bits& bits) {
    const auto count=bits.ue()+1;if(count>32)throw psprecomp::Error("Invalid H.264 HRD parameters");
    bits.u(8);for(unsigned i=0;i<count;++i){bits.ue();bits.ue();bits.u(1);}bits.u(20);
}
}
std::vector<std::span<const std::uint8_t>> h264_units(std::span<const std::uint8_t> bytes) {
    std::vector<std::span<const std::uint8_t>> units;std::size_t start=0;bool open=false;
    auto close=[&](std::size_t end){while(end>start&&!bytes[end-1])--end;if(open&&end>start)units.push_back(bytes.subspan(start,end-start));};
    for(std::size_t i=0;i+2<bytes.size();++i)if(!bytes[i]&&!bytes[i+1]&&bytes[i+2]==1){close(i);open=true;start=i+3;i+=2;}
    close(bytes.size());return units;
}
H264Sequence h264_sequence(std::span<const std::uint8_t> unit) {
    Bits bits(unit);H264Sequence out;
    const auto profile=bits.u(8),constraints=bits.u(8),level=bits.u(8);out.id=bits.ue();
    if(profile==100||profile==110||profile==122||profile==244||profile==44) {
        const auto chroma=bits.ue();if(chroma==3)bits.u(1);
        if(chroma!=1||bits.ue()||bits.ue())throw psprecomp::Error("H.264 sample format is not 8-bit 4:2:0");
        bits.u(1);
        if(bits.flag())for(unsigned list=0;list<8;++list)if(bits.flag())
            for(int i=0,last=8,next=8;i<(list<6?16:64);++i){if(next)next=(last+bits.se()+256)%256;last=next?next:last;}
    }
    out.frame_num_bits=bits.ue()+4;out.order_type=bits.ue();
    if(out.frame_num_bits>16||out.order_type>2)throw psprecomp::Error("Invalid H.264 sequence parameters");
    if(!out.order_type)out.order_bits=bits.ue()+4;
    else if(out.order_type==1){bits.u(1);bits.se();bits.se();const auto count=bits.ue();if(count>255)throw psprecomp::Error("Invalid H.264 order cycle");for(unsigned i=0;i<count;++i)bits.se();}
    if(out.order_bits>16)throw psprecomp::Error("Invalid H.264 picture order size");
    bits.ue();bits.u(1);
    const auto columns=bits.ue()+1,rows=bits.ue()+1;out.frames_only=bits.flag();
    if(columns>128||rows>128)throw psprecomp::Error("Invalid PSP H.264 dimensions");
    out.width=columns*16;out.height=rows*16*(out.frames_only?1:2);if(!out.frames_only)bits.u(1);
    bits.u(1);
    if((out.cropped=bits.flag()))for(unsigned i=0;i<4;++i)bits.ue();
    // Order type 2 means output order is decoding order, so no picture waits.
    out.reorder=out.order_type==2?0:picture_buffer(level,(constraints&0x10)!=0,columns*rows*(out.frames_only?1:2));
    if(!bits.flag())return out;
    if(bits.flag()&&bits.u(8)==255)bits.u(32);
    if(bits.flag())bits.u(1);
    if(bits.flag()){bits.u(3);out.full_range=bits.flag();if(bits.flag()){bits.u(16);out.matrix=bits.u(8)==1?1:2;}}
    if(bits.flag()){bits.ue();bits.ue();}
    if(bits.flag()){bits.u(32);bits.u(32);bits.u(1);}
    const bool nal=bits.flag();if(nal)skip_hrd(bits);
    const bool vcl=bits.flag();if(vcl)skip_hrd(bits);
    if(nal||vcl)bits.u(1);
    bits.u(1);
    if(bits.flag()){bits.u(1);for(unsigned i=0;i<4;++i)bits.ue();out.reorder=std::min(bits.ue(),16u);}
    return out;
}
H264PictureSet h264_picture_set(std::span<const std::uint8_t> unit) {Bits bits(unit);H264PictureSet out;out.id=bits.ue();out.sequence=bits.ue();return out;}
unsigned h264_slice_picture_set(std::span<const std::uint8_t> unit) {Bits bits(unit);bits.ue();bits.ue();return bits.ue();}
H264Slice h264_slice(std::span<const std::uint8_t> unit,const H264Sequence& sequence) {
    Bits bits(unit);H264Slice out;out.idr=(unit[0]&31)==5;out.reference=(unit[0]&0x60)!=0;
    bits.ue();bits.ue();out.picture_set=bits.ue();bits.u(sequence.frame_num_bits);
    if(!sequence.frames_only&&bits.flag())throw psprecomp::Error("H.264 field pictures are not modelled on this host");
    if(out.idr)bits.ue();
    if(!sequence.order_type)out.order_lsb=bits.u(sequence.order_bits);
    return out;
}
}
