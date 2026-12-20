#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <memory>

namespace pspnative {
// Attenuate the host copy only. waveOutSetVolume persists channel gains
// for the application and can silence the next run even after waveOutClose.
inline void apply_playback_volume(std::span<std::int16_t> pcm,unsigned percent) {
    if(percent==100)return;
    if(!percent){std::fill(pcm.begin(),pcm.end(),0);return;}
    for(auto& sample:pcm)sample=static_cast<std::int16_t>(int(sample)*int(percent)/100);
}

struct AudioChannel {
    bool reserved{};
    unsigned samples{},format{},pending{},left{32768},right{32768},address{},stride{};
    // The kernel owns the parked request. Cancellation frees the slot too.
    std::weak_ptr<int> waiter;
    static bool valid_length(unsigned count) {
        return count>=64 && count<=0xffc0 && !(count&63);
    }
    unsigned reserve(unsigned count,unsigned mode) {
        if(reserved)return 0x80260003;
        if(!valid_length(count))return 0x80260006;
        if(mode!=0&&mode!=0x10)return 0x80260007;
        reserved=true;samples=count;format=mode;
        return 0;
    }
    unsigned set_length(unsigned count) {
        if(!valid_length(count))return 0x80260006;
        if(!waiter.expired())return 0x80260002;
        if(!reserved)return 0x80260001;
        samples=count;
        return 0;
    }
    static bool valid_gain(unsigned gain) {
        return gain<=0xffff || static_cast<int>(gain)<0;
    }
    void set_gain(unsigned l,unsigned r) {
        if(static_cast<int>(l)>=0)left=l;
        if(static_cast<int>(r)>=0)right=r;
    }
    unsigned configure(unsigned value) {
        if(address||!waiter.expired())return 0x80260002;
        if(!reserved)return 0x80260008;
        if(value!=0&&value!=0x10)return 0x80260007;
        format=value;
        return 0;
    }
    unsigned rest(bool short_name) const {
        return (address||short_name?pending:0)+(waiter.expired()?0:samples);
    }
    bool available() const {return !reserved&&!address&&waiter.expired();}
};

struct AudioGrain {
    static constexpr unsigned frames=64;
    // A late poll can cover several DMA reads. Stop on the first channel
    // completion so the kernel can run its waiting producer before the next read.
    static unsigned due(std::uint64_t elapsed_us,std::uint64_t ticks,unsigned room,
                        const std::array<AudioChannel,8>& channels) {
        const auto elapsed_ticks=elapsed_us*44100/(frames*1000000ull);
        if(elapsed_ticks<ticks||!room)return 0;
        auto count=std::min<std::uint64_t>(elapsed_ticks-ticks+1,1+(room-1)/frames);
        bool active=false;
        for(const auto& channel:channels)if(channel.address){
            active=true;
            count=std::min<std::uint64_t>(count,channel.pending/frames);
        }
        return active?static_cast<unsigned>(count):1;
    }
    std::array<int,frames*2> sum{};
    template<class Read>
    void add(AudioChannel& channel,Read read) {
        if(!channel.address)return;
        for(unsigned i=0;i<frames;++i){
            const auto l=read(channel.address);
            const auto r=channel.stride==2?l:read(channel.address+2);
            sum[2*i]+=(int(l)*int(channel.left))>>15;
            sum[2*i+1]+=(int(r)*int(channel.right))>>15;
            channel.address+=channel.stride;
        }
        channel.pending-=frames;
        if(!channel.pending)channel.address=0;
    }
    std::int16_t pcm(unsigned i) const {
        return static_cast<std::int16_t>(std::clamp(sum[i],-32768,32767));
    }
};
}
