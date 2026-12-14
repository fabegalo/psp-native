#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace pspnative {
// Register units and fixed presets from PSX-SPX, SPU Reverb.
// PSP room taps, echo control and send/return scaling checked against
// Core/HW/SasReverb.cpp. No host interpolation on the half-rate return.
class SasReverb {
    using Pair=std::array<int,2>;
    struct Comb { int gain; Pair read; };
    struct Diffuser { int gain,length; Pair write; };
    struct Room {
        int span,damping,feedback;
        Pair same,local,cross,remote;
        Comb early[4];
        Diffuser late[2];
    };
    static constexpr Room rooms[]{
        {9920,28032,-17792,{1238,819},{822,439},{821,438},{820,437},
         {{21688,{1008,551}},{-16688,{884,495}},{0,{820,437}},{0,{820,437}}},
         {{22528,125,{436,310}},{21248,91,{184,92}}}},
        {8000,28912,-25600,{996,795},{796,605},{604,398},{399,181},
         {{20392,{932,687}},{-17184,{882,614}},{17424,{559,309}},{-16144,{466,183}}},
         {{21120,51,{180,128}},{20160,37,{76,38}}}},
        {18496,28912,-19264,{2308,1899},{1900,1517},{1516,1070},{1071,613},
         {{20392,{2084,1631}},{-17184,{1954,1558}},{17680,{1295,773}},{-16656,{1122,695}}},
         {{21120,177,{612,434}},{20160,127,{256,128}}}},
        {28640,28512,-22912,{3579,2904},{2905,2266},{2265,1513},{1514,797},
         {{20392,{3337,2620}},{-17184,{3033,2419}},{17680,{2028,1200}},{-16656,{1775,978}}},
         {{22144,227,{796,568}},{21184,169,{340,170}}}},
        {44512,24576,-16384,{5562,4539},{4544,3523},{3520,2497},{2498,1473},
         {{20480,{5314,4285}},{19456,{4540,3521}},{-18432,{3012,1985}},{-17408,{2560,1741}}},
         {{24576,421,{1472,1050}},{23552,313,{628,314}}}},
        {63168,32256,-20480,{7894,6705},{6706,5615},{5614,4181},{4182,2785},
         {{20480,{7444,6203}},{-19456,{7106,5810}},{-20480,{4916,3885}},{19456,{4598,3165}}},
         {{24576,829,{2784,1954}},{21504,561,{1124,562}}}},
        {15360,28912,-31488,{881,687},{856,618},{470,286},{416,227},
         {{20392,{741,479}},{-17184,{688,471}},{17680,{301,177}},{-16656,{287,89}}},
         {{24448,23,{88,64}},{21696,19,{40,20}}}},
    };
    int type_=-1;
    unsigned head_{};
    std::vector<std::int16_t> history_;
    static int limit(int value){return std::clamp(value,-32768,32767);}
    static int scale(int value,int gain){return int((std::int64_t(value)*gain)>>15);}
    std::int16_t& tap(unsigned offset){
        const auto index=head_+offset;
        return history_[index<history_.size()?index:index-history_.size()];
    }
    static Room preset(int type,int delay,int feedback){
        if(type<6)return rooms[type];
        if(type==8)return rooms[6];
        const int step=16*(delay+1);
        return {98368,32767,-256*feedback,{2*step-3,step-3},{step+9,9},
                {8191,8191},{8190,8190},{{32767,{step+9,9}},{},{},{}},
                {{0,3,{step+8,step+4}},{0,3,{8,4}}}};
    }
public:
    void reset(){type_=-1;head_=0;history_.clear();}
    void process(int type,int delay,int feedback,Pair volume,const int* send,int* out,unsigned frames){
        if(type==-1){
            for(unsigned i=0;i<2*frames;++i)out[i]+=(limit(send[i])*volume[i%2])>>12;
            return;
        }
        const auto room=preset(type,delay,feedback);
        if(type_!=type){type_=type;history_.assign(room.span,0);head_=0;}
        for(unsigned i=0;i<frames*2;i+=4){
            for(unsigned side=0;side<2;++side){
                auto reflect=[&](int dest,int src){
                    const int prior=tap(dest-1);
                    const int incident=(limit(send[i+2+side])>>2)+scale(tap(src),room.feedback);
                    tap(dest)=static_cast<std::int16_t>(limit(incident+prior-scale(prior,room.damping)));
                };
                reflect(room.same[side],room.local[side]);
                reflect(room.cross[side],room.remote[side^1]);
            }
            for(unsigned side=0;side<2;++side){
                std::int64_t energy=0;
                for(auto& comb:room.early)energy+=std::int64_t(comb.gain)*tap(comb.read[side]);
                int value=int(energy>>15);
                for(auto& stage:room.late){
                    const auto dest=stage.write[side];
                    const int old=tap(dest-stage.length);
                    const auto next=limit(value-scale(old,stage.gain));
                    tap(dest)=static_cast<std::int16_t>(next);
                    value=old+scale(next,stage.gain);
                }
                out[i+side]+=limit(int((std::int64_t(value)*volume[side])>>11));
            }
            if(++head_==history_.size())head_=0;
        }
    }
};
}
