#include "psp_audio_mixer.hpp"
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
}
int main(){try{
    using namespace pspnative;
    {
        constexpr std::array<std::int16_t,6> original{-32768,32767,-9,9,0,-1};
        auto output=original;
        apply_playback_volume(output,0);
        require(output==decltype(output){},"Host mute leaked PCM");
        output=original;
        apply_playback_volume(output,100);
        require(output==original,"Muted session affected the next full-volume buffer");
        apply_playback_volume(output,50);
        require(output==decltype(output){-16384,16383,-4,4,0,0},"Stereo volume changed sign or clipped");
    }
    std::array<AudioChannel,8> playing{};
    playing[0].address=4;playing[0].pending=1024;
    require(AudioGrain::due(1451,1,2048,playing)==0&&AudioGrain::due(1452,1,2048,playing)==1,"Early DMA");
    require(AudioGrain::due(10000,1,2048,playing)==6,"Late poll lost due DMA blocks");
    require(AudioGrain::due(10000,1,128,playing)==2&&AudioGrain::due(10000,1,0,playing)==0,"Queue bound");
    playing[7].address=8;playing[7].pending=128;
    require(AudioGrain::due(10000,1,2048,playing)==2,"Read past a channel completion");
    playing[0].address=playing[7].address=0;
    require(AudioGrain::due(10000,1,2048,playing)==1,"Idle transition repeated");
    AudioChannel ch;
    require(ch.set_length(63)==0x80260006&&ch.set_length(64)==0x80260001,"Length validation order");
    require(ch.reserve(0x10000,0)==0x80260006&&ch.reserve(64,1)==0x80260007&&!ch.reserved,"Invalid reserve");
    require(ch.reserve(0xffc0,0x10)==0&&ch.reserve(1,0)==0x80260003,"Reserve error priority");
    require(ch.set_length(64)==0&&ch.samples==64&&ch.format==0x10,"Valid resize");
    ch={};
    require(ch.valid_gain(65535)&&!ch.valid_gain(65536)&&ch.valid_gain(0xfffffffe),"Signed gain bounds");
    ch.set_gain(65535,0xfffffffe);
    require(ch.left==65535&&ch.right==32768,"Negative gain changed the other side");
    require(ch.configure(0)==0x80260008,"Unreserved channel");
    ch.address=4;ch.pending=64;ch.stride=2;
    require(ch.configure(0x10)==0x80260002&&ch.format==0,"DMA format changed in flight");
    AudioGrain loud;
    loud.add(ch,[](unsigned){return -32768;});
    require(loud.sum[0]==-65535&&loud.pcm(0)==-32768&&loud.sum[1]==-32768,"Full gain before saturation");
    ch.set_gain(32768,32768);
    ch.reserved=true;ch.address=4;ch.stride=4;ch.pending=ch.samples=1024;
    auto sample=[](unsigned a){return (a&2)?-30001:30000;};
    AudioGrain first;
    first.add(ch,sample);
    require(ch.rest(true)==960&&ch.rest(false)==960,"First DMA must consume 64");
    auto waiter=std::make_shared<int>();
    ch.waiter=waiter;
    require(ch.set_length(128)==0x80260002&&ch.samples==1024,"Parked writer resized");
    require(ch.rest(true)==1984&&!ch.waiter.expired(),"One waiting block counts toward rest");
    waiter.reset();
    require(ch.rest(true)==960,"Cancelled output retained");
    ch.reserved=false;
    require(!ch.available(),"Released draining channel reused");
    for(unsigned i=1;i<16;++i){AudioGrain out;out.add(ch,sample);}
    require(ch.available()&&ch.rest(false)==0,"Drain did not release channel");
    ch.pending=1024;
    require(ch.rest(false)==0&&ch.rest(true)==1024,"Null buffer rest");
    ch.stride=2;ch.address=4;ch.pending=64;
    first.add(ch,[](unsigned){return 30000;});
    require(first.sum[0]==60000&&first.pcm(0)==32767&&first.pcm(1)==-1,"Wide summation");
    ch.address=4;ch.pending=64;ch.right=16384;
    first.add(ch,[](unsigned){return -30001;});
    require(first.pcm(0)==29999&&first.pcm(1)==-15002,"Premature clip or bad Q15 rounding");
    for(unsigned size:{64u,256u,2048u}){
        ch.stride=4;ch.right=32768;
        for(unsigned i=0;i<7000;++i){
            if(!ch.address){ch.address=4;ch.pending=size;}
            AudioGrain out;out.add(ch,sample);
            require(out.pcm(0)==30000&&out.pcm(127)==-30001,"Gap at block boundary");
        }
    }
    {   // SRC (sceAudioOutput2): audio.prx limits, two DMA slots, and buffers that end inside a 64-frame grain.
        AudioSrc src;
        require(src.release()==0x80260008&&src.reserve(16)==0x80000104&&src.reserve(4112)==0x80000104,"SRC reserve bounds");
        require(src.reserve(100)==0&&src.reserve(100)==0x80268002&&src.samples==100,"SRC reserve twice");
        src.buffers.push_back({0x1000,100,0x8000});
        require(src.release()==0x80268002&&!src.full(),"SRC release while playing");
        src.buffers.push_back({0x2000,100,0x10000});
        require(src.full()&&AudioGrain::due(10000,1,2048,playing,src.front_frames())==2,"SRC DMA stops at the playing buffer");
        // Left reads the buffer's frame index, right its negation: the second grain crosses into the next buffer.
        auto read=[](unsigned a){const int frame=int((a&0xfff)/4);return static_cast<std::int16_t>((a&2)?-frame-1:frame+1);};
        AudioGrain one,two;one.add(src,read);
        require(one.sum[0]==1&&one.sum[1]==-1&&one.sum[126]==64&&src.front_frames()==36,"SRC unity volume and first grain");
        two.add(src,read);
        require(two.sum[70]==100&&two.sum[71]==-100&&two.sum[72]==2&&two.sum[73]==-2&&src.front_frames()==72,"SRC gap at buffer boundary or gain");
        AudioGrain rest;rest.add(src,read);rest.add(src,read);
        require(src.buffers.empty()&&src.release()==0&&!src.reserved,"SRC drain and release");
    }
    std::cout<<"Channel DMA, rest lengths, release, contention, SRC buffers and Q15 accumulation passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
