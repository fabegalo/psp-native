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
void SasServices::before_disc_write(unsigned destination,std::span<const std::uint8_t> bytes) {
    // Experimental: a complete VAG bank can be replaced while its voices
    // are draining. Never replace guest memory or cache PCM/stream refills.
    const auto begin=kernel_.memory.canonical(destination);
    const auto end=std::uint64_t(begin)+bytes.size();
    std::size_t retained=0;
    for(auto& [id,state]:cores_)for(const auto& v:state.voice)retained+=v.replaced.size();
    for(auto& [id,state]:cores_)for(auto& v:state.voice){
        if(!v.active||v.pcm||v.source_ended||v.noise>=0)continue;
        const auto base=kernel_.memory.canonical(v.source);
        const auto first=std::max(base,begin);
        const auto last=std::min<std::uint64_t>(std::uint64_t(base)+v.size,end);
        if(first>=last)continue;
        // Preserve only aligned whole blocks. A normal stream refill with
        // valid VAG flags stays live, even when its samples change completely.
        const unsigned start=(first-base+15)&~15u;
        const unsigned stop=static_cast<unsigned>(last-base)&~15u;
        bool displaced=false;
        for(unsigned i=start;i<stop;i+=16)
            if(bytes[base+i-begin+1]>7){displaced=true;break;}
        for(unsigned i=start;i<stop;i+=16){
            if(!v.loop&&i<v.offset)continue;
            if(!displaced){retained-=v.replaced.erase(i);continue;}
            ReplacedBlock block;
            kernel_.memory.device_copy_out(base+i,block.original);
            const auto old=v.replaced.find(i);
            if(old!=v.replaced.end()&&old->second.replacement==block.original)
                block.original=old->second.original;
            if(block.original[1]>7)continue;
            std::copy_n(bytes.data()+(base+i-begin),16,block.replacement.begin());
            if(block.replacement==block.original){retained-=v.replaced.erase(i);continue;}
            // Bound the cache to 1 MiB of encoded samples across all voices.
            if(old==v.replaced.end()&&retained>=65536)continue;
            retained+=v.replaced.insert_or_assign(i,block).second;
        }
    }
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
        std::array<std::uint8_t,16> retained;
        bool use_retained=false;
        if(!v.replaced.empty()){
            if(auto it=v.replaced.find(v.offset);it!=v.replaced.end()){
                kernel_.memory.copy_out(address,retained);
                use_retained=retained==it->second.replacement;
                if(use_retained)retained=it->second.original;
                if(!use_retained||!v.loop)v.replaced.erase(it);
            }
        }
        auto byte=[&](unsigned i){return use_retained?retained[i]:kernel_.memory.load8(address+i);};
        const auto control=byte(0),flags=byte(1);
        const unsigned predictor=control>>4,shift=control&15;
        if(flags==7){v.source_ended=true;return 0;}
        if(flags>7||predictor>4||shift>12){
            static const bool trace=std::getenv("PSP_NATIVE_TRACE_VAG")!=nullptr;
            static thread_local unsigned reported=0;
            if(trace&&reported<65536&&((++reported&1023)==0||reported<=8))
                std::fprintf(stderr,"VAG unusual block count=%u source=%x offset=%x control=%x flags=%x\n",
                             reported,v.source,v.offset,unsigned(control),unsigned(flags));
        }
        if(flags==6)v.loop_offset=v.offset;
        // Signed Q6 taps. Indices beyond the five standard filters reflect
        // PSP hardware reads documented in PPSSPP's Core/HW/SasAudio.cpp.
        constexpr int coefficients[16][2]={
            {0,0},{60,0},{115,-52},{98,-55},{122,-60},{0,0},{0,0},{52,0},
            {55,-2},{60,-125},{0,0},{0,-91},{0,0},{2,-216},{125,-6},{0,-151}
        };
        const auto& taps=coefficients[predictor];
        for(unsigned i=0;i<28;++i) {
            int nibble=(byte(2+i/2)>>(4*(i&1)))&15;if(nibble&8)nibble-=16;
            const int value=(nibble*4096>>shift)+((v.previous*taps[0]+v.older*taps[1])>>6);
            v.decoded[i]=std::clamp(value,-32768,32767);v.older=v.previous;v.previous=v.decoded[i];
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
    if(v.simple)throw psprecomp::Error("SAS simple ADSR bitfield contract requires implementation");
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
    else if(v.phase==1&&v.envelope<=v.sustain){v.envelope=v.sustain;v.phase=2;}
    else if(v.phase==3&&!v.envelope)v.active=false;
}
void SasServices::mix(bool with_mix) {
    auto* state=core();if(!state)return;
    if(state->mode!=0)throw psprecomp::Error("SAS multichannel output contract requires implementation");
    if(state->wet&&state->effect!=-1)throw psprecomp::Error("SAS reverb DSP contract requires implementation");
    const auto output=kernel_.arg(1);
    if(!kernel_.memory.contains(output,state->grain*4)){kernel_.result(0x80420005);return;}
    const int mix_left=with_mix?static_cast<int>(kernel_.arg(2)):0,mix_right=with_mix?static_cast<int>(kernel_.arg(3)):0;
    if(mix_left<0||mix_left>4096||mix_right<0||mix_right>4096){kernel_.result(0x80420018);return;}
    for(unsigned sample=0;sample<state->grain;++sample) {
        std::int64_t left=0,right=0;
        if(with_mix){left=(std::int64_t(static_cast<std::int16_t>(kernel_.memory.load16(output+4*sample)))*mix_left)>>12;right=(std::int64_t(static_cast<std::int16_t>(kernel_.memory.load16(output+4*sample+2)))*mix_right)>>12;}
        for(unsigned index=0;index<state->voices;++index) {
            auto& v=state->voice[index];if(!v.active||(state->paused&(1u<<index)))continue;
            if(v.noise>=0)throw psprecomp::Error("SAS noise generator contract requires implementation");
            const auto source=resample(v);
            envelope(v);const auto level=(std::int64_t(source)*v.envelope)>>30;
            if(!v.active){state->ended|=1u<<index;v.replaced.clear();}
            if(state->dry){left+=(level*v.volume[0])>>12;right+=(level*v.volume[1])>>12;}
        }
        kernel_.memory.store16(output+4*sample,static_cast<std::uint16_t>(std::clamp<std::int64_t>(left,-32768,32767)));
        kernel_.memory.store16(output+4*sample+2,static_cast<std::uint16_t>(std::clamp<std::int64_t>(right,-32768,32767)));
    }
    kernel_.result(0);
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
            v->replaced.clear();
            v->offset=v->loop_offset=0;v->sample=28;v->previous=v->older=0;
            v->source_ended=false;
        }
        v->source=source;v->size=size;v->loop=loop!=0;v->pcm=false;v->noise=-1;kernel_.result(0);
    });
    bind(0xE1CD9561,"__sceSasSetVoicePCM",[this]{
        auto* v=voice();if(!v)return;const auto source=kernel_.arg(2),samples=kernel_.arg(3);const auto loop=static_cast<int>(kernel_.arg(4));
        if(samples>kernel_.memory.size()/2||!samples||(source&1)||!kernel_.memory.contains(source,samples*2)){kernel_.result(0x80420005);return;}
        if(loop<-1||loop>=static_cast<int>(samples)){kernel_.result(0x80420015);return;}
        v->replaced.clear();
        v->source=source;v->size=samples*2;v->loop=loop>=0;v->loop_offset=loop>=0?loop*2:0;v->pcm=true;v->noise=-1;kernel_.result(0);
    });
    bind(0x76F01ACA,"__sceSasSetKeyOn",[this]{
        auto* v=voice();if(!v)return;if(!v->source&&v->noise<0){kernel_.result(0x80420016);return;}
        v->replaced.clear();
        v->offset=0;if(!v->pcm)v->loop_offset=0;v->sample=28;v->previous=0;v->older=0;v->active=true;v->envelope=0;v->phase=0;
        v->source_ended=false;v->primed=false;v->following_valid=false;v->fraction=0;
        auto* state=core();state->ended&=~(1u<<kernel_.arg(1));kernel_.result(0);
    });
    bind(0xA0CF2FA4,"__sceSasSetKeyOff",[this]{auto* v=voice();if(!v)return;v->phase=3;kernel_.result(0);});
    bind(0xAD84D37F,"__sceSasSetPitch",[this]{auto* v=voice();if(!v)return;const auto pitch=kernel_.arg(2);if(!pitch||pitch>16384){kernel_.result(0x80420012);return;}v->pitch=pitch;kernel_.result(0);});
    bind(0x440CA7D8,"__sceSasSetVolume",[this]{auto* v=voice();if(!v)return;std::array<int,4> volume;for(unsigned i=0;i<4;++i){volume[i]=static_cast<int>(kernel_.arg(2+i));if(volume[i]<-4096||volume[i]>4096){kernel_.result(0x80420018);return;}}v->volume=volume;kernel_.result(0);});
    bind(0x019B25EB,"__sceSasSetADSR",[this]{auto* v=voice();if(!v)return;const auto mask=kernel_.arg(2);for(unsigned i=0;i<4;++i)if((mask&(1u<<i))&&kernel_.arg(3+i)>0x7fffffff){kernel_.result(0x80420019);return;}for(unsigned i=0;i<4;++i)if(mask&(1u<<i))v->rate[i]=kernel_.arg(3+i);v->simple=false;kernel_.result(0);});
    bind(0x9EC3676A,"__sceSasSetADSRmode",[this]{auto* v=voice();if(!v)return;const auto mask=kernel_.arg(2);for(unsigned i=0;i<4;++i)if((mask&(1u<<i))&&kernel_.arg(3+i)>5){kernel_.result(0x80420013);return;}for(unsigned i=0;i<4;++i)if(mask&(1u<<i))v->curve[i]=kernel_.arg(3+i);v->simple=false;kernel_.result(0);});
    bind(0xCBCD4F79,"__sceSasSetSimpleADSR",[this]{auto* v=voice();if(!v)return;v->simple1=kernel_.arg(2)&0xffff;v->simple2=kernel_.arg(3)&0xffff;v->simple=true;kernel_.result(0);});
    bind(0x5F9529F6,"__sceSasSetSL",[this]{auto* v=voice();if(!v)return;if(kernel_.arg(2)>0x40000000){kernel_.result(0x80420019);return;}v->sustain=kernel_.arg(2);kernel_.result(0);});
    bind(0x74AE582A,"__sceSasGetEnvelopeHeight",[this]{auto* v=voice();if(v)kernel_.result(v->envelope);});
    bind(0x07F58C24,"__sceSasGetAllEnvelopeHeights",[this]{auto* state=core();if(!state)return;for(unsigned i=0;i<32;++i)kernel_.memory.store32(kernel_.arg(1)+4*i,state->voice[i].envelope);kernel_.result(0);});
    bind(0x68A46B95,"__sceSasGetEndFlag",[this]{auto* state=core();if(state)kernel_.result(state->ended);});
    bind(0x787D04D5,"__sceSasSetPause",[this]{auto* state=core();if(!state)return;if(kernel_.arg(2))state->paused|=kernel_.arg(1);else state->paused&=~kernel_.arg(1);kernel_.result(0);});
    bind(0x2C8E6AB3,"__sceSasGetPauseFlag",[this]{auto* state=core();if(state)kernel_.result(state->paused);});
    bind(0xBD11B7C2,"__sceSasGetGrain",[this]{auto* state=core();if(state)kernel_.result(state->grain);});
    bind(0xD1E0A01E,"__sceSasSetGrain",[this]{auto* state=core();if(!state)return;const auto grain=kernel_.arg(1);if(grain<64||grain>2048||(grain&31)){kernel_.result(0x80420016);return;}state->grain=grain;kernel_.result(0);});
    bind(0xE175EF66,"__sceSasGetOutputmode",[this]{auto* state=core();if(state)kernel_.result(state->mode);});
    bind(0xE855BF76,"__sceSasSetOutputmode",[this]{auto* state=core();if(!state)return;if(kernel_.arg(1)>1){kernel_.result(0x80420016);return;}state->mode=kernel_.arg(1);kernel_.result(0);});
    bind(0x33D4AB37,"__sceSasRevType",[this]{auto* state=core();if(!state)return;const auto effect=static_cast<int>(kernel_.arg(1));if(effect<-1||effect>8){kernel_.result(0x80420020);return;}state->effect=effect;kernel_.result(0);});
    bind(0xF983B186,"__sceSasRevVON",[this]{auto* state=core();if(!state)return;state->dry=kernel_.arg(1)!=0;state->wet=kernel_.arg(2)!=0;kernel_.result(0);});
    bind(0xD5A229C9,"__sceSasRevEVOL",[this]{auto* state=core();if(!state)return;const auto left=static_cast<int>(kernel_.arg(1)),right=static_cast<int>(kernel_.arg(2));if(left<-4096||left>4096||right<-4096||right>4096){kernel_.result(0x80420023);return;}state->effect_volume={left,right};kernel_.result(0);});
    bind(0x267A6DD2,"__sceSasRevParam",[this]{auto* state=core();if(!state)return;if(kernel_.arg(1)>127){kernel_.result(0x80420022);return;}if(kernel_.arg(2)>127){kernel_.result(0x80420021);return;}state->delay=kernel_.arg(1);state->feedback=kernel_.arg(2);kernel_.result(0);});
    bind(0xB7660A23,"__sceSasSetNoise",[this]{auto* v=voice();if(!v)return;if(kernel_.arg(2)>63){kernel_.result(0x80420011);return;}v->noise=kernel_.arg(2);kernel_.result(0);});
}
}
