#include "pcm_trace.hpp"
#include "psp_sas.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace pspnative {
SasServices::Core* SasServices::core() {
    if(!modules_.loaded(0x301))throw psprecomp::Error("SASCORE utility module is not resident");
    const auto it=cores_.find(kernel_.arg(0));
    if(it==cores_.end()){kernel_.result(0x80420100);return nullptr;}return &it->second;
}
SasServices::Voice* SasServices::voice() {
    auto* state=core();if(!state)return nullptr;
    const auto index=kernel_.arg(1);if(index>=state->voices){kernel_.result(0x80420010);return nullptr;}return &state->voice[index];
}
int SasServices::next_sample(Voice& v) {
    if(v.source_ended)return 0;
    if(v.pcm) {
        if(v.offset>=v.size){if(v.loop)v.offset=v.loop_offset;else{v.source_ended=true;return 0;}}
        const auto value=static_cast<std::int16_t>(kernel_.memory.load16(v.source+v.offset));v.offset+=2;return value;
    }
    if(v.sample==28) {
        if(v.offset>=v.size){v.source_ended=true;return 0;}
        const auto address=v.source+v.offset;
        const auto control=kernel_.memory.load8(address),flags=kernel_.memory.load8(address+1);
        const unsigned predictor=control>>4,shift=control&15;
        if(flags==7){v.source_ended=true;return 0;}
        if(flags>7||predictor>4||shift>12){
            static const bool trace=std::getenv("PSP_NATIVE_TRACE_VAG")!=nullptr;
            static thread_local unsigned count=0;
            if(trace&&count<65536&&((++count&1023)==0||count<=8))
                std::fprintf(stderr,"VAG unusual block count=%u source=%x offset=%x control=%x flags=%x\n",
                             count,v.source,v.offset,unsigned(control),unsigned(flags));
        }
        if(flags==6)v.loop_offset=v.offset;
        // Signed Q6 taps. Indices beyond the five standard filters reflect
        // PSP hardware reads documented in PPSSPP's Core/HW/SasAudio.cpp.
        constexpr int coefficients[16][2]={
            {0,0},{60,0},{115,-52},{98,-55},{122,-60},{0,0},{0,0},{52,0},
            {55,-2},{60,-125},{0,0},{0,-91},{0,0},{2,-216},{125,-6},{0,-151}
        };
        const auto& taps=coefficients[predictor];
        static thread_local std::array<PcmTrace,32> decoded;
        auto& tap=decoded[v.index];
        const bool record=tap.begin("vag",v.index);
        for(unsigned i=0;i<28;++i) {
            int nibble=(kernel_.memory.load8(address+2+i/2)>>(4*(i&1)))&15;if(nibble&8)nibble-=16;
            const int value=(nibble*4096>>shift)+((v.previous*taps[0]+v.older*taps[1])>>6);
            v.decoded[i]=std::clamp(value,-32768,32767);if(record)tap.put(value,value);
            v.older=v.previous;v.previous=v.decoded[i];
        }
        v.offset=(flags==3&&v.loop)?v.loop_offset:v.offset+16;
        v.sample=0;
    }
    return v.decoded[v.sample++];
}
int SasServices::resample(Voice& v) {
    if(!v.primed) {
        v.startup=v.pcm&&v.pitch>4096?32:(32*v.pitch)>>12;
        if(!v.pcm)++v.startup;
        v.current=next_sample(v);v.following=next_sample(v);
        v.following_valid=!v.source_ended;v.primed=true;
    }
    if(v.startup){--v.startup;return 0;}
    // PSP SAS uses two adjacent samples and a 12-bit phase, not PS1 Gaussian filtering.
    const int value=v.current+((std::int64_t(v.following-v.current)*v.fraction+4095)>>12);
    v.fraction+=v.pitch;
    while(v.fraction>=4096) {
        v.fraction-=4096;
        if(!v.following_valid){v.active=false;break;}
        v.current=v.following;v.following=next_sample(v);v.following_valid=!v.source_ended;
    }
    return value;
}
void SasServices::envelope(Voice& v) {
    if(v.key_delay){--v.key_delay;return;}
    const auto rate=v.rate[v.phase],curve=v.curve[v.phase];
    std::int64_t height=v.envelope;
    if(curve==0)height+=rate;
    else if(curve==1)height-=rate;
    else if(curve==2)height+=height>0x30000000?rate/4:rate;
    else if(curve==3) {
        // Round the Q32 decay step up, including the quarter-rate rounding at full scale.
        const auto rounding=std::int64_t((0u-rate)&3u)<<30;
        height-=(height*rate+rounding+0xffffffffLL)>>32;
    }
    else if(curve==4)height+=0x4000+(((0x40000000LL-height)*rate)>>32);
    else if(curve==5)height=rate;
    else throw psprecomp::Error("Invalid SAS envelope mode");
    v.envelope=static_cast<unsigned>(std::clamp<std::int64_t>(height,0,0x40000000));
    if(v.phase==0&&v.envelope==0x40000000)v.phase=1;
    else if(v.phase==1&&height<v.sustain)v.phase=2;
    else if(v.phase==2&&!v.envelope)v.phase=3;
    else if(v.phase==3&&!v.envelope)v.active=false;
}
void SasServices::mix(bool with_mix) {
    auto* state=core();if(!state)return;
    if(!kernel_.dispatch_enabled()){kernel_.result(0x800201a7);return;}
    if(state->mode!=0)throw psprecomp::Error("SAS multichannel output contract requires implementation");

    const auto output=kernel_.arg(1);
    if(!kernel_.memory.contains(output,state->grain*4)){kernel_.result(0x80420005);return;}
    const int mix_left=with_mix?static_cast<int>(kernel_.arg(2)):0,mix_right=with_mix?static_cast<int>(kernel_.arg(3)):0;
    if(mix_left<0||mix_left>4096||mix_right<0||mix_right>4096){kernel_.result(0x80420018);return;}
    const auto started=kernel_.now();
    // PSP measurements at 222 MHz documented by PPSSPP (SasAudio.cpp).
    // Accumulate half-nanoseconds per sample in Q12, including source pitch.
    std::uint64_t work=980ull*4096;
    std::array<int,4096> stereo,send;
    if(state->wet)std::fill_n(send.begin(),state->grain*2,0);
    std::fill_n(stereo.begin(),state->grain*2,0);
    for(unsigned index=0;index<state->voices;++index){
        auto& v=state->voice[index];
        if(!v.active||(state->paused&(1u<<index)))continue;
        if(v.noise>=0)throw psprecomp::Error("SAS noise generator contract requires implementation");
        v.index=index;
        work+=(v.pcm?810u:890u)*4096+135u*v.pitch;
        for(unsigned sample=0;sample<state->grain&&v.active;++sample){
            const int source=resample(v);
            const int gain=(v.envelope+0x4000u)>>15;
            envelope(v);
            const int level=(source*gain+0x4000)>>15;
            if(state->wet){
                send[2*sample]+=(level*v.volume[2])>>12;
                send[2*sample+1]+=(level*v.volume[3])>>12;
            }
            if(!state->dry)continue;
            stereo[2*sample]+=(level*v.volume[0])>>12;
            stereo[2*sample+1]+=(level*v.volume[1])>>12;
        }
        if(!v.active)v.envelope=0;
    }
    static thread_local PcmTrace dry,wet;
    if(dry.begin("dry"))for(unsigned i=0;i<state->grain*2;i+=2)dry.put(stereo[i],stereo[i+1]);
    if(state->wet)state->reverb.process(state->effect,state->delay,state->feedback,state->effect_volume,
                                         send.data(),stereo.data(),state->grain);
    if(wet.begin("postfx"))for(unsigned i=0;i<state->grain*2;i+=2)wet.put(stereo[i],stereo[i+1]);
    // Finish all source reads before publishing the grain, even when an
    // input shares memory with the destination. Clip only the final sum.
    for(unsigned i=0;i<state->grain*2;++i){
        const auto address=output+2*i;
        if(with_mix){
            const auto input=static_cast<std::int16_t>(kernel_.memory.load16(address));
            stereo[i]+=(input*(i&1?mix_right:mix_left))>>12;
        }
        kernel_.memory.store16(address,static_cast<std::uint16_t>(std::clamp(stereo[i],-32768,32767)));
    }
    static thread_local PcmTrace tap;
    if(tap.begin("sas"))for(unsigned i=0;i<state->grain*2;i+=2)tap.put(stereo[i],stereo[i+1]);
    const auto duration=110+work*state->grain/(2000ull*4096);
    mix_ready_us_=std::max(started,mix_ready_us_)+duration*222/kernel_.pll_mhz;
    const auto now=kernel_.now();
    if(kernel_.interrupts_enabled&&mix_ready_us_>now)kernel_.delay(mix_ready_us_-now);
    else kernel_.result(0);
}
SasServices::SasServices(Kernel& kernel,UtilityModules& modules):kernel_(kernel),modules_(modules) {
    modules.provide(0x301,"SASCORE",[this]{cores_.clear();},[this]{cores_.clear();});
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceSasCore",nid,name,std::move(function));};
    bind(0x42778A9F,"__sceSasInit",[this]{
        if(!modules_.loaded(0x301))throw psprecomp::Error("SASCORE utility module is not resident");
        const auto address=kernel_.arg(0),grain=kernel_.arg(1),voices=kernel_.arg(2),mode=kernel_.arg(3);
        if((address&63)||!kernel_.memory.contains(address,0xe20)){kernel_.result(0x80420005);return;}
        if(cores_.contains(address)){kernel_.result(0x80420101);return;}
        if(grain<64||grain>2048||(grain&31)||!voices||voices>32||mode>1||kernel_.arg(4)!=44100){kernel_.result(0x80420016);return;}
        if(cores_.size()>=32)throw psprecomp::Error("SAS core allocation budget exceeded");
        auto& state=cores_[address];state.grain=grain;state.voices=voices;state.mode=mode;kernel_.memory.zero(address,0xe20);kernel_.result(0);
    });
    bind(0xA3589D81,"__sceSasCore",[this]{mix(false);});
    bind(0x50A14DFC,"__sceSasCoreWithMix",[this]{mix(true);});
    bind(0x99944089,"__sceSasSetVoice",[this]{
        auto* v=voice();if(!v)return;const auto source=kernel_.arg(2),size=kernel_.arg(3),loop=kernel_.arg(4);
        if(!size||(size&15)){kernel_.result(0x80420014);return;}if(loop>1){kernel_.result(0x80420015);return;}
        if((source&15)||!kernel_.memory.contains(source,size)){kernel_.result(0x80420005);return;}
        if(v->pcm||v->source!=source||v->size!=size||v->loop!=(loop!=0)){
            v->offset=v->loop_offset=0;v->sample=28;v->previous=v->older=0;
            v->source_ended=false;
        }
        v->source=source;v->size=size;v->loop=loop!=0;v->pcm=false;v->noise=-1;kernel_.result(0);
    });
    bind(0xE1CD9561,"__sceSasSetVoicePCM",[this]{
        auto* v=voice();if(!v)return;const auto source=kernel_.arg(2),samples=kernel_.arg(3);const auto loop=static_cast<int>(kernel_.arg(4));
        if(!samples||samples>65536){kernel_.result(0x8042001a);return;}
        if((source&1)||!kernel_.memory.contains(source,samples*2)){kernel_.result(0x80420005);return;}
        if(loop<-1||loop>=static_cast<int>(samples)){kernel_.result(0x80420015);return;}
        v->source=source;v->size=samples*2;v->loop=loop>=0;v->loop_offset=loop>=0?loop*2:0;v->pcm=true;v->noise=-1;kernel_.result(0);
    });
    bind(0x76F01ACA,"__sceSasSetKeyOn",[this]{
        auto* v=voice();if(!v)return;
        if((core()->paused&(1u<<kernel_.arg(1)))||(v->active&&v->phase!=3)){
            kernel_.result(0x80420016);return;
        }
        v->offset=0;if(!v->pcm)v->loop_offset=0;v->sample=28;v->previous=0;v->older=0;v->active=true;v->key_delay=32;v->envelope=0;v->phase=0;
        v->source_ended=false;v->primed=false;v->following_valid=false;v->fraction=0;
        kernel_.result(0);
    });
    bind(0xA0CF2FA4,"__sceSasSetKeyOff",[this]{
        auto* v=voice();if(!v)return;
        if((core()->paused&(1u<<kernel_.arg(1)))||!v->active||v->phase==3){kernel_.result(0x80420016);return;}
        v->key_delay=0;v->phase=3;kernel_.result(0);
    });
    bind(0xAD84D37F,"__sceSasSetPitch",[this]{auto* v=voice();if(!v)return;const auto pitch=kernel_.arg(2);if(pitch>16384){kernel_.result(0x80420012);return;}v->pitch=pitch;kernel_.result(0);});
    bind(0x440CA7D8,"__sceSasSetVolume",[this]{auto* v=voice();if(!v)return;std::array<int,4> volume;for(unsigned i=0;i<4;++i){volume[i]=static_cast<int>(kernel_.arg(2+i));if(volume[i]<-4096||volume[i]>4096){kernel_.result(0x80420018);return;}}v->volume=volume;kernel_.result(0);});
    bind(0x019B25EB,"__sceSasSetADSR",[this]{auto* v=voice();if(!v)return;const auto mask=kernel_.arg(2);for(unsigned i=0;i<4;++i)if((mask&(1u<<i))&&kernel_.arg(3+i)>0x7fffffff){kernel_.result(0x80420019);return;}for(unsigned i=0;i<4;++i)if(mask&(1u<<i))v->rate[i]=kernel_.arg(3+i);kernel_.result(0);});
    bind(0x9EC3676A,"__sceSasSetADSRmode",[this]{
        auto* v=voice();if(!v)return;
        auto curves=v->curve;
        constexpr unsigned allowed[]{0x15,0x2a,0x3f,0x2a};
        for(unsigned i=0;i<4;++i)if(kernel_.arg(2)&(1u<<i)){
            const auto mode=kernel_.arg(3+i)&0x7fffffffu;
            if(mode>5||!(allowed[i]&(1u<<mode))){kernel_.result(0x80420013);return;}
            curves[i]=mode;
        }
        v->curve=curves;kernel_.result(0);
    });
    bind(0xCBCD4F79,"__sceSasSetSimpleADSR",[this]{
        auto* v=voice();if(!v)return;
        const unsigned first=kernel_.arg(2)&65535,second=kernel_.arg(3)&65535;
        if(second&0x2000){kernel_.result(0x80420013);return;}
        // The rate code encodes four mantissas per power of two.
        auto rate=[](unsigned code,unsigned shift){
            if(code==127)return 0u;
            const auto mantissa=7-(code%4);
            return std::max(1u,(mantissa<<shift)>>(code/4));
        };
        auto fall=[](unsigned power){return power?(0x80000000u>>power):0x7fffffffu;};
        const unsigned sustain_mode=second>>14,release=second&31;
        unsigned release_rate=0;
        if(release<31){
            if(second&32)release_rate=fall(release);
            else if(release==30)release_rate=0x40000000;
            else release_rate=std::max(1u,0x10000000u>>release);
        }
        v->curve={first>>15?2u:0u,3u,sustain_mode,second&32?3u:1u};
        v->sustain=((first&15)+1)<<26;
        v->rate={rate((first>>8)&127,26),fall((first>>4)&15),
                 rate((second>>6)&127,sustain_mode==3?24:26),release_rate};
        kernel_.result(0);
    });
    bind(0x5F9529F6,"__sceSasSetSL",[this]{auto* v=voice();if(!v)return;if(kernel_.arg(2)>0x40000000){kernel_.result(0x80420019);return;}v->sustain=kernel_.arg(2);kernel_.result(0);});
    bind(0x74AE582A,"__sceSasGetEnvelopeHeight",[this]{auto* v=voice();if(v)kernel_.result(v->envelope);});
    bind(0x07F58C24,"__sceSasGetAllEnvelopeHeights",[this]{auto* state=core();if(!state)return;for(unsigned i=0;i<32;++i)kernel_.memory.store32(kernel_.arg(1)+4*i,state->voice[i].envelope);kernel_.result(0);});
    bind(0x68A46B95,"__sceSasGetEndFlag",[this]{
        auto* state=core();if(!state)return;
        unsigned ended=0;
        for(unsigned i=0;i<state->voices;++i)if(!state->voice[i].active)ended|=1u<<i;
        kernel_.result(ended);
    });
    bind(0x787D04D5,"__sceSasSetPause",[this]{auto* state=core();if(!state)return;if(kernel_.arg(2))state->paused|=kernel_.arg(1);else state->paused&=~kernel_.arg(1);kernel_.result(0);});
    bind(0x2C8E6AB3,"__sceSasGetPauseFlag",[this]{auto* state=core();if(state)kernel_.result(state->paused);});
    bind(0xBD11B7C2,"__sceSasGetGrain",[this]{auto* state=core();if(state)kernel_.result(state->grain);});
    bind(0xD1E0A01E,"__sceSasSetGrain",[this]{auto* state=core();if(!state)return;const auto grain=kernel_.arg(1);if(grain<64||grain>2048||(grain&31)){kernel_.result(0x80420016);return;}state->grain=grain;kernel_.result(0);});
    bind(0xE175EF66,"__sceSasGetOutputmode",[this]{auto* state=core();if(state)kernel_.result(state->mode);});
    bind(0xE855BF76,"__sceSasSetOutputmode",[this]{auto* state=core();if(!state)return;if(kernel_.arg(1)>1){kernel_.result(0x80420016);return;}state->mode=kernel_.arg(1);kernel_.result(0);});
    bind(0x33D4AB37,"__sceSasRevType",[this]{auto* state=core();if(!state)return;const auto effect=static_cast<int>(kernel_.arg(1));if(effect<-1||effect>8){kernel_.result(0x80420020);return;}if(state->effect!=effect)state->reverb.reset();state->effect=effect;kernel_.result(0);});
    bind(0xF983B186,"__sceSasRevVON",[this]{auto* state=core();if(!state)return;state->dry=kernel_.arg(1)!=0;state->wet=kernel_.arg(2)!=0;kernel_.result(0);});
    bind(0xD5A229C9,"__sceSasRevEVOL",[this]{auto* state=core();if(!state)return;const auto left=static_cast<int>(kernel_.arg(1)),right=static_cast<int>(kernel_.arg(2));if(left<0||left>4096||right<0||right>4096){kernel_.result(0x80420023);return;}state->effect_volume={left,right};kernel_.result(0);});
    bind(0x267A6DD2,"__sceSasRevParam",[this]{auto* state=core();if(!state)return;if(kernel_.arg(1)>127){kernel_.result(0x80420022);return;}if(kernel_.arg(2)>127){kernel_.result(0x80420021);return;}state->delay=kernel_.arg(1);state->feedback=kernel_.arg(2);kernel_.result(0);});
    bind(0xB7660A23,"__sceSasSetNoise",[this]{auto* v=voice();if(!v)return;if(kernel_.arg(2)>63){kernel_.result(0x80420011);return;}v->noise=kernel_.arg(2);kernel_.result(0);});
}
}
