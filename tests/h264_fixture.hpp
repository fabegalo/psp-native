#pragma once
#include <cstdint>
#include <utility>
#include <vector>

// Owned Annex B H.264 streams made only of I_PCM macroblocks, so every sample is known exactly.
struct PcmStream {
    unsigned width{48},height{48};  // multiples of 16; the Windows decoder needs at least 48x48
    unsigned order_type{2};         // 0 sends each picture's position, 2 is decoding order
    int reorder{-1};                // stated reorder depth, or -1 for none
    bool full_range{},bt709{};
};
enum class PcmPicture {idr,reference,between};  // I slice, P slice, non-reference B slice
template<class Write> void pcm_unit(std::vector<std::uint8_t>& out,std::uint8_t header,Write write) {
    std::vector<std::uint8_t> bits;unsigned used=0;
    auto bit=[&](unsigned b){if(!used)bits.push_back(0);if(b)bits.back()|=0x80>>used;used=(used+1)&7;};
    auto u=[&](unsigned n,unsigned v){while(n--)bit((v>>n)&1);};
    auto ue=[&](unsigned v){unsigned n=0;while((v+1)>>(n+1))++n;u(n,0);u(n+1,v+1);};
    auto align=[&]{while(used)bit(0);};
    write(u,ue,align);bit(1);align();
    for(auto b:{0,0,0,1})out.push_back(static_cast<std::uint8_t>(b));out.push_back(header);
    unsigned zeros=0;
    for(auto b:bits){if(zeros>=2&&b<=3){out.push_back(3);zeros=0;}out.push_back(b);zeros=b?0:zeros+1;}
}
// One access unit. `order` and `frame` are taken modulo 16; the left 16 columns hold `left`, the rest `right`.
inline std::vector<std::uint8_t> pcm_picture(const PcmStream& stream,PcmPicture kind,unsigned frame,unsigned order,unsigned left,unsigned right,unsigned cb=128,unsigned cr=128) {
    std::vector<std::uint8_t> out;const bool idr=kind==PcmPicture::idr;
    if(idr) {
        pcm_unit(out,0x67,[&](auto u,auto ue,auto) {
            u(8,77);u(8,0x40);u(8,30);ue(0);ue(0);ue(stream.order_type);if(!stream.order_type)ue(0);
            ue(2);u(1,0);ue(stream.width/16-1);ue(stream.height/16-1);u(1,1);u(1,1);u(1,0);
            const bool vui=stream.reorder>=0||stream.full_range||stream.bt709;u(1,vui);if(!vui)return;
            u(1,0);u(1,0);u(1,1);u(3,5);u(1,stream.full_range);u(1,stream.bt709);if(stream.bt709){u(8,1);u(8,1);u(8,1);}
            u(1,0);u(1,0);u(1,0);u(1,0);u(1,0);u(1,stream.reorder>=0);
            if(stream.reorder>=0){u(1,1);ue(0);ue(0);ue(10);ue(10);ue(static_cast<unsigned>(stream.reorder));ue(2);}
        });
        pcm_unit(out,0x68,[&](auto u,auto ue,auto){ue(0);ue(0);u(1,0);u(1,0);ue(0);ue(0);ue(0);u(1,0);u(2,0);ue(0);ue(0);ue(0);u(1,1);u(1,0);u(1,0);});
    }
    pcm_unit(out,idr?0x65:kind==PcmPicture::reference?0x41:0x01,[&](auto u,auto ue,auto align) {
        ue(0);ue(idr?7:kind==PcmPicture::reference?5:6);ue(0);u(4,frame&15);if(idr)ue(0);
        if(!stream.order_type)u(4,order&15);
        if(kind==PcmPicture::between)u(1,1);
        if(!idr){u(1,0);u(1,0);if(kind==PcmPicture::between)u(1,0);}
        if(idr){u(1,0);u(1,0);}else if(kind==PcmPicture::reference)u(1,0);
        ue(0);ue(1);
        for(unsigned mb=0;mb<(stream.width/16)*(stream.height/16);++mb) {
            if(!idr)ue(0);
            ue(idr?25:kind==PcmPicture::reference?30:48);align();
            for(unsigned i=0;i<256;++i)u(8,mb%(stream.width/16)==0?left:right);
            for(unsigned i=0;i<64;++i)u(8,cb);
            for(unsigned i=0;i<64;++i)u(8,cr);
        }
    });
    return out;
}
