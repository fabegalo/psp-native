#include "psp_audio.hpp"
#include "psp_audio_mixer.hpp"
#include "psprecomp/common.hpp"
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <deque>
#include <string_view>
#include <iostream>
#include <mutex>
#include <thread>

namespace pspnative {
struct AudioServices::State {
    unsigned event{};
    using Block=AudioBlock;
    using Channel=AudioChannel;
    struct Buffer {WAVEHDR header{};std::array<std::int16_t,512> pcm{};bool submitted{};};
    std::array<Channel,8> channels;
    std::array<Buffer,8> buffers;  // the Windows waveOut path sustains 44.1 kHz only with ~2048 queued frames
    mutable std::mutex mutex;
    HWAVEOUT device{};
    unsigned volume{100};  // host playback volume (PSP_NATIVE_VOLUME); guest PCM is unchanged
    std::jthread worker;
    Statistics stats;
    std::string error;
    void open() {
        if(device)return;
        WAVEFORMATEX format{};format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=44100;
        format.wBitsPerSample=16;format.nBlockAlign=4;format.nAvgBytesPerSec=176400;
        const auto status=waveOutOpen(&device,WAVE_MAPPER,&format,0,0,CALLBACK_NULL);
        if(status!=MMSYSERR_NOERROR)throw psprecomp::Error("Cannot open Windows PCM playback device: "+std::to_string(status));
        if(volume!=100){const DWORD level=volume*0xFFFFu/100u;waveOutSetVolume(device,level|(level<<16));}
        for(auto& buffer:buffers) {
            buffer.header.lpData=reinterpret_cast<LPSTR>(buffer.pcm.data());buffer.header.dwBufferLength=sizeof(buffer.pcm);
            if(waveOutPrepareHeader(device,&buffer.header,sizeof(WAVEHDR))!=MMSYSERR_NOERROR)throw psprecomp::Error("Cannot prepare Windows PCM buffer");
        }
        worker=std::jthread([this](std::stop_token stop){run(stop);});
        std::cout<<"Audio host PCM opened: 44100 Hz, stereo S16\n";
    }
    void run(std::stop_token stop) {
        MixerPace pace;std::deque<std::int16_t> mixed;std::uint32_t last_position{};std::uint64_t played{};
        // The mutex covers only the guest channels: blocking guest outputs poll it on every scheduler tick, so the
        // device calls (which can take hundreds of microseconds) run outside it. Only this thread touches buffers.
        auto fail=[this](const char* reason){std::lock_guard lock(mutex);error=reason;};
        while(!stop.stop_requested()) {
            MMTIME position{};position.wType=TIME_SAMPLES;
            if(waveOutGetPosition(device,&position,sizeof(position))!=MMSYSERR_NOERROR||(position.wType!=TIME_SAMPLES&&position.wType!=TIME_BYTES)){fail("Windows PCM playback position is unavailable");return;}
            const auto raw=position.wType==TIME_SAMPLES?position.u.sample:position.u.cb;
            played+=static_cast<std::uint32_t>(raw-last_position)/(position.wType==TIME_SAMPLES?1u:4u);last_position=raw;  // wraps modulo 2^32
            {std::lock_guard lock(mutex);for(const auto taken:mix_frames(channels,pace.due(played),mixed))stats.played+=taken;}
            for(auto& buffer:buffers) {
                if(mixed.size()<buffer.pcm.size())break;
                if(buffer.submitted && !(buffer.header.dwFlags&WHDR_DONE))continue;
                std::copy_n(mixed.begin(),buffer.pcm.size(),buffer.pcm.begin());mixed.erase(mixed.begin(),mixed.begin()+buffer.pcm.size());
                if(waveOutWrite(device,&buffer.header,sizeof(WAVEHDR))!=MMSYSERR_NOERROR){fail("Windows PCM submission failed");return;}buffer.submitted=true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    ~State() {
        worker.request_stop();if(worker.joinable())worker.join();
        if(device){waveOutReset(device);for(auto& buffer:buffers)if(buffer.header.dwFlags&WHDR_PREPARED)waveOutUnprepareHeader(device,&buffer.header,sizeof(WAVEHDR));waveOutClose(device);}
    }
};
AudioServices::AudioServices(Kernel& kernel):kernel_(kernel),state_(std::make_unique<State>()) {
    state_->event=kernel_.create_event("SceAudio",0x201,0);
    if(const auto* text=std::getenv("PSP_NATIVE_VOLUME")){
        const std::string_view value{text};const auto parsed=std::from_chars(value.data(),value.data()+value.size(),state_->volume);
        if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||state_->volume>100)throw psprecomp::Error("PSP_NATIVE_VOLUME must be from 0 to 100");
    }
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceAudio",nid,name,std::move(function));};
    bind(0x5EC81C55,"sceAudioChReserve",[this]{
        int index=static_cast<int>(kernel_.arg(0));const auto samples=kernel_.arg(1),format=kernel_.arg(2);
        if(samples<64||samples>65472||(samples&63)){kernel_.result(0x80260006);return;}
        if(format!=0&&format!=0x10){kernel_.result(0x80260007);return;}
        state_->open();std::lock_guard lock(state_->mutex);
        if(index==-1){index=0;while(index<8&&state_->channels[index].reserved)++index;if(index==8){kernel_.result(0x80260005);return;}}
        if(index<0||index>=8){kernel_.result(0x80260003);return;}
        auto& channel=state_->channels[index];if(channel.reserved){kernel_.result(0x80260002);return;}
        channel.reserved=true;channel.samples=samples;channel.format=format;kernel_.result(index);
    });
    bind(0x6FC46853,"sceAudioChRelease",[this]{
        const auto index=kernel_.arg(0);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        if(!channel.reserved){kernel_.result(0x80260008);return;}if(channel.pending){kernel_.result(0x80260002);return;}channel=State::Channel{};kernel_.result(0);
    });
    bind(0x136CAF51,"sceAudioOutputBlocking",[this]{output(false,true);});
    bind(0x8C1009B2,"sceAudioOutput",[this]{output(false,false);});
    bind(0x13F592BC,"sceAudioOutputPannedBlocking",[this]{output(true,true);});
    bind(0xE2D56B2D,"sceAudioOutputPanned",[this]{output(true,false);});
    auto rest=[this]{const auto index=kernel_.arg(0);std::lock_guard lock(state_->mutex);if(index>=8){kernel_.result(0x80260003);return;}const auto& channel=state_->channels[index];kernel_.result(channel.reserved?channel.pending:0x80260008);};
    bind(0xB011922F,"sceAudioGetChannelRestLength",rest);bind(0xE9D97901,"sceAudioGetChannelRestLen",rest);
    bind(0xCB2E439E,"sceAudioSetChannelDataLen",[this]{
        const auto index=kernel_.arg(0),samples=kernel_.arg(1);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        if(!channel.reserved){kernel_.result(0x80260008);return;}if(samples<64||samples>65472||(samples&63)){kernel_.result(0x80260006);return;}channel.samples=samples;kernel_.result(0);
    });
    bind(0x95FD0C2D,"sceAudioChangeChannelConfig",[this]{
        const auto index=kernel_.arg(0),format=kernel_.arg(1);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        if(!channel.reserved){kernel_.result(0x80260008);return;}if(format!=0&&format!=0x10){kernel_.result(0x80260007);return;}channel.format=format;kernel_.result(0);
    });
    bind(0xB7E1D8E7,"sceAudioChangeChannelVolume",[this]{
        const auto index=kernel_.arg(0),left=kernel_.arg(1),right=kernel_.arg(2);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        if(!channel.reserved){kernel_.result(0x80260008);return;}if(left>32768||right>32768){kernel_.result(0x8026000b);return;}channel.left=left;channel.right=right;kernel_.result(0);
    });
}
AudioServices::~AudioServices()=default;
AudioServices::Statistics AudioServices::statistics() const {std::lock_guard lock(state_->mutex);return state_->stats;}
void AudioServices::output(bool panned,bool blocking) {
    const auto index=kernel_.arg(0),left=kernel_.arg(1),right=panned?kernel_.arg(2):left,buffer=kernel_.arg(panned?3:2);
    if(index>=8){kernel_.result(0x80260003);return;}
    if((left>32768&&left!=UINT32_MAX)||(right>32768&&right!=UINT32_MAX)){kernel_.result(0x8026000b);return;}
    auto enqueue=[this,index,left,right,buffer]() -> std::optional<unsigned> {
        std::lock_guard lock(state_->mutex);
        if(!state_->error.empty())throw psprecomp::Error(state_->error);
        auto& channel=state_->channels[index];if(!channel.reserved)return 0x80260008;
        if(channel.pending+channel.samples>2*channel.samples)return {};
        if(buffer==0)return channel.pending?std::optional<unsigned>{}:std::optional<unsigned>{0};
        const unsigned volume_left=left==UINT32_MAX?channel.left:left,volume_right=right==UINT32_MAX?channel.right:right;
        const unsigned channels=channel.format==0?2:1;
        if((buffer&1)||!kernel_.memory.contains(buffer,channel.samples*channels*2))return 0x80260007;
        State::Block block;block.pcm.resize(channel.samples*2);
        kernel_.memory.dcache_range(buffer,channel.samples*channels*2,true,false);
        for(unsigned i=0;i<channel.samples;++i) {
            const auto l=static_cast<std::int16_t>(kernel_.memory.device_load16(buffer+i*channels*2));
            const auto r=channels==1?l:static_cast<std::int16_t>(kernel_.memory.device_load16(buffer+i*4+2));
            block.pcm[i*2]=static_cast<std::int16_t>((int(l)*int(volume_left))>>15);block.pcm[i*2+1]=static_cast<std::int16_t>((int(r)*int(volume_right))>>15);
            if(block.pcm[i*2]||block.pcm[i*2+1])++state_->stats.nonzero;
        }
        channel.left=volume_left;channel.right=volume_right;channel.pending+=channel.samples;state_->stats.submitted+=channel.samples;state_->stats.channel_submitted[index]+=channel.samples;state_->stats.channel_samples[index]=channel.samples;
        channel.blocks.push_back(std::move(block));return channel.samples;
    };
    if(blocking)kernel_.wait_device(std::move(enqueue),false,state_->event,1u<<index);
    else{const auto result=enqueue();kernel_.result(result?*result:0x80260002);}
}
}
