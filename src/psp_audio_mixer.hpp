#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <span>
#include <memory>
#include <vector>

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

// The SRC (sceAudioOutput2/SRC) output at the mixer rate: audio.prx keeps two DMA buffers, one playing and one
// queued, each any length from 17 to 4111 stereo frames, so a buffer may end inside a 64-frame grain and the next
// one continues it without a gap.
struct AudioSrc {
    struct Buffer {unsigned address{},frames{},gain{};};
    bool reserved{};
    unsigned samples{};
    unsigned rate{44100},phase{};  // source rate, and the position after the front frame in 1/44100 frames
    std::deque<Buffer> buffers;
    std::weak_ptr<int> waiter;
    static constexpr unsigned slots=2;
    unsigned reserve(unsigned count,unsigned source=44100) {
        constexpr unsigned rates[]{8000,11025,12000,16000,22050,24000,32000,44100,48000};
        if(count<17||count>4111)return 0x80000104;
        if(std::find(std::begin(rates),std::end(rates),source)==std::end(rates))return 0x8026000a;
        if(reserved)return 0x80268002;
        reserved=true;samples=count;rate=source;phase=0;return 0;
    }
    unsigned release() {
        if(!reserved)return 0x80260008;
        if(!buffers.empty())return 0x80268002;
        reserved=false;return 0;
    }
    bool full() const {return buffers.size()>=slots;}
    // Frames of the playing buffer: the DMA stops there so its producer can queue the next buffer in time.
    unsigned front_frames() const {
        return buffers.empty()?0:static_cast<unsigned>((std::uint64_t(buffers.front().frames)*44100-phase+rate-1)/rate);
    }
};

// The recording side of audio.prx (+0x2454 to +0x2D60): the ADC always runs at 44100 Hz into a DMA buffer of 64
// frames, and each completed one yields 64, 32 or 16 mono samples for the caller. The DMA keeps running for one more
// buffer after a request ends, so a request that follows in time continues without a gap.
struct AudioInput {
    static constexpr unsigned grain=64;
    bool ready{};
    unsigned source{},length{},left{},address{},step{1};
    std::uint64_t origin{},grains{};  // the DMA's start in microseconds and the buffers completed since
    std::weak_ptr<int> waiter;
    std::uint64_t due() const {return origin+((grains+1)*grain*1000000+44099)/44100;}
    // audio+0x2A80's checks before the buffer's own; zero accepts the request.
    unsigned check(unsigned count,unsigned rate) const {
        if(!ready)return 0x80000001;
        if(int(count)<=0||count&63)return 0x80260006;
        return rate==44100||rate==22050||rate==11025?0:0x8026000a;
    }
    unsigned start(std::uint64_t now,unsigned count,unsigned rate,unsigned buffer) {
        if(!buffer){length=address=0;return 0;}
        if(left)return 0x80260010;
        if(!grains||now>=due()){origin=now;grains=0;}
        step=44100/rate;length=left=count;address=buffer;return count;
    }
    template<class Store> void advance(std::uint64_t now,Store&& store) {
        while(left&&now>=due()){
            const auto samples=std::min(left,grain/step);
            if(address){store(address,samples);address+=samples*2;}  // a request without a buffer dropped it
            left-=samples;++grains;
        }
    }
};

// sceVaudio's playback speed (Media Engine commands 292-294): the pitch stays and the duration changes. 2048 is the
// recorded speed, and until another one is asked for the samples pass unchanged. The ME's own algorithm is not
// known; this one overlaps the segments of the input that continue the previous one best.
class AudioStretch {
public:
    static constexpr unsigned unity=2048;
    unsigned speed{unity};
    void write(std::span<const std::int16_t> stereo) {
        input_.insert(input_.end(),stereo.begin(),stereo.end());process(false);
    }
    void finish() {process(true);}  // plays what the input still holds
    unsigned frames() const {return static_cast<unsigned>(output_.size()/2);}
    std::vector<std::int16_t> read(unsigned frames) {
        std::vector<std::int16_t> block(std::size_t(frames)*2);
        const auto count=std::min(block.size(),output_.size());
        std::copy_n(output_.begin(),count,block.begin());output_.erase(output_.begin(),output_.begin()+std::ptrdiff_t(count));
        return block;
    }
private:
    static constexpr unsigned segment=1024,overlap=256,search=512;
    std::vector<std::int16_t> input_,output_,tail_;  // interleaved stereo; the tail fades into the next segment
    std::uint64_t position_{};  // of the next segment in the input, in 1/unity frames
    std::int16_t faded(std::size_t i,std::int16_t next) const {
        const int fade=int(i/2);
        return i<tail_.size()?static_cast<std::int16_t>((tail_[i]*(int(overlap)-fade)+next*fade)/int(overlap)):next;
    }
    unsigned best_offset(std::size_t start) const {
        double best=-2;unsigned result=0;
        for(unsigned offset=0;offset<=search;++offset) {
            std::int64_t product=0,energy=0,reference=0;
            for(unsigned i=0;i<overlap;i+=4) {
                const auto a=std::int64_t(tail_[2*i])+tail_[2*i+1];
                const auto* in=&input_[2*(start+offset+i)];const auto b=std::int64_t(in[0])+in[1];
                product+=a*b;energy+=b*b;reference+=a*a;
            }
            const auto score=energy&&reference?double(product)/std::sqrt(double(energy)*double(reference)):0;
            if(score>best+1e-9){best=score;result=offset;}
        }
        return result;
    }
    void process(bool last) {
        if(speed==unity&&tail_.empty()&&!position_) {
            output_.insert(output_.end(),input_.begin(),input_.end());input_.clear();return;
        }
        for(;;) {
            const auto start=std::size_t(position_/unity);
            if(input_.size()/2<start+search+segment)break;
            const auto from=start+(tail_.empty()?0:best_offset(start));
            const auto* in=&input_[2*from];
            for(unsigned i=0;i<2*(segment-overlap);++i)output_.push_back(faded(i,in[i]));
            tail_.assign(in+2*(segment-overlap),in+2*segment);
            position_+=std::uint64_t(segment-overlap)*speed;
            const auto used=std::min(std::size_t(position_/unity),input_.size()/2);
            input_.erase(input_.begin(),input_.begin()+std::ptrdiff_t(2*used));position_-=std::uint64_t(used)*unity;
        }
        if(last) {  // the rest is shorter than a segment: play it as recorded
            const auto start=std::min(2*std::size_t(position_/unity),input_.size()),rest=input_.size()-start;
            for(std::size_t i=0;i<std::max(rest,tail_.size());++i)output_.push_back(faded(i,i<rest?input_[start+i]:std::int16_t(0)));
            input_.clear();tail_.clear();position_=0;
        }
    }
};

struct AudioGrain {
    static constexpr unsigned frames=64;
    // A late poll can cover several DMA reads. Stop on the first channel
    // completion so the kernel can run its waiting producer before the next read.
    static unsigned due(std::uint64_t elapsed_us,std::uint64_t ticks,unsigned room,
                        const std::array<AudioChannel,8>& channels,unsigned src_frames=0) {
        const auto elapsed_ticks=elapsed_us*44100/(frames*1000000ull);
        if(elapsed_ticks<ticks||!room)return 0;
        auto count=std::min<std::uint64_t>(elapsed_ticks-ticks+1,1+(room-1)/frames);
        bool active=false;
        for(const auto& channel:channels)if(channel.address){
            active=true;
            count=std::min<std::uint64_t>(count,channel.pending/frames);
        }
        if(src_frames){active=true;count=std::min<std::uint64_t>(count,(src_frames+frames-1)/frames);}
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
    // SRC buffers are read at DMA time across buffer boundaries; volume 0x8000 is unity like channel gains.
    template<class Read>
    void add(AudioSrc& src,Read read) {
        for(unsigned i=0;i<frames&&!src.buffers.empty();++i){
            auto& buffer=src.buffers.front();
            // A rate other than the mixer's is interpolated to the frame that follows, in this buffer or the next.
            const auto next=buffer.frames>1?buffer.address+4:src.buffers.size()>1?src.buffers[1].address:buffer.address;
            for(unsigned side=0;side<2;++side){
                std::int64_t value=read(buffer.address+2*side);
                if(src.phase)value+=(std::int64_t(read(next+2*side))-value)*src.phase/44100;
                // Volumes reach 0xFFFFF (audio.prx writes volume>>5 to the SRC gain register), beyond 32-bit products.
                sum[2*i+side]+=static_cast<int>(std::clamp<std::int64_t>((value*buffer.gain)>>15,-(1<<24),1<<24));
            }
            for(src.phase+=src.rate;src.phase>=44100&&!src.buffers.empty();src.phase-=44100){
                auto& front=src.buffers.front();
                front.address+=4;
                if(!--front.frames)src.buffers.pop_front();
            }
            if(src.buffers.empty())src.phase=0;
        }
    }
    std::int16_t pcm(unsigned i) const {
        return static_cast<std::int16_t>(std::clamp(sum[i],-32768,32767));
    }
};
}
