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
    AudioChannel ch;
    ch.reserved=true;ch.address=4;ch.stride=4;ch.pending=ch.samples=1024;
    auto sample=[](unsigned a){return (a&2)?-30001:30000;};
    AudioGrain first;
    first.add(ch,sample);
    require(ch.rest(true)==960&&ch.rest(false)==960,"First DMA must consume 64");
    auto waiter=std::make_shared<int>();
    ch.waiter=waiter;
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
    std::cout<<"Channel DMA, rest lengths, release, contention and Q15 accumulation passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
