#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace pspnative {
struct AudioChannel {
    bool reserved{};
    unsigned samples{},format{},pending{},left{32768},right{32768},address{},stride{};
    // The kernel owns the parked request. Cancellation frees the slot too.
    std::weak_ptr<int> waiter;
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
