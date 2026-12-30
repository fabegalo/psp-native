#include "pcm_trace.hpp"
#include "psp_audio.hpp"
#include "psp_audio_mixer.hpp"
#include "psprecomp/common.hpp"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <wrl/client.h>
#else
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <deque>
#include <functional>
#include <optional>
#include <string_view>
#include <iostream>
#include <mutex>
#include <thread>

namespace pspnative {
struct AudioServices::State {
    unsigned event{};
    std::deque<std::int16_t> queue;
    std::uint64_t epoch{},ticks{};
    bool dma{};
    PcmTrace mix_tap,device_tap;
    std::array<PcmTrace,8> inputs;
    // sceVaudio (vaudio.prx) settings; its ME-side ALC/effect output is not modelled.
    int vaudio_alc{},vaudio_effect{};
    bool vaudio_dirty{};
    // Its output reservation: samples per call, and with buffering the two calls joined in one internal buffer.
    unsigned vaudio_samples{},vaudio_buffer{},vaudio_side{};
    bool vaudio_joined{},vaudio_second{};
    std::optional<AudioStretch> vaudio_stretch;
    static constexpr unsigned lead=2048;
    AudioSrc src;
    void render(Kernel& kernel){
        AudioGrain grain;
        dma=false;
        for(unsigned i=0;i<channels.size();++i){
            auto& ch=channels[i];
            if(!ch.address)continue;
            dma=true;
            const bool capture=inputs[i].begin("channel",i);
            auto before=grain.sum;
            grain.add(ch,[&](unsigned address){return static_cast<std::int16_t>(kernel.memory.device_load16(address));});
            stats.played+=grain.frames;
            for(unsigned j=0;j<grain.sum.size();j+=2){
                int l=grain.sum[j]-before[j],r=grain.sum[j+1]-before[j+1];
                if(l||r)++stats.nonzero;
                if(capture)inputs[i].put(l,r);
            }
        }
        if(!src.buffers.empty()){
            dma=true;auto before=grain.sum;
            grain.add(src,[&](unsigned address){return static_cast<std::int16_t>(kernel.memory.device_load16(address));});
            for(unsigned j=0;j<grain.sum.size();j+=2)if(grain.sum[j]!=before[j]||grain.sum[j+1]!=before[j+1])++stats.nonzero;
        }
        if(!dma){stats.empty+=grain.frames;return;}
        const bool capture=mix_tap.begin("mix");
        for(unsigned j=0;j<grain.sum.size();j+=2){
            if(capture)mix_tap.put(grain.sum[j],grain.sum[j+1]);
            for(auto k:{j,j+1}){
                const auto value=grain.pcm(k);
                stats.clipped+=value!=grain.sum[k];
                queue.push_back(value);
            }
        }
        stats.mixed+=grain.frames;
    }
    void take(std::int16_t* output,unsigned frames){
        const auto count=std::min<std::size_t>(queue.size(),frames*2);
        std::copy_n(queue.begin(),count,output);
        queue.erase(queue.begin(),queue.begin()+count);
        std::fill(output+count,output+frames*2,0);
        stats.padding+=frames-count/2;
        // WASAPI already applies a non-persistent per-stream gain.
        if(device)apply_playback_volume({output,count},volume);
        if(device_tap.begin("device"))for(unsigned i=0;i<frames*2;i+=2)device_tap.put(output[i],output[i+1]);
    }
    using Channel=AudioChannel;
#ifdef _WIN32
    struct Buffer {WAVEHDR header{};std::array<std::int16_t,512> pcm{};bool submitted{};};
    std::array<Buffer,8> buffers;  // the Windows waveOut path sustains 44.1 kHz only with ~2048 queued frames
#endif
    std::array<Channel,8> channels;
    AudioInput input;  // the machine thread's alone
    mutable std::mutex mutex;
#ifdef _WIN32
    HWAVEOUT device{};
    std::jthread worker;
#else
    SDL_AudioStream* device{};
    std::atomic<bool> stopping{};
    std::thread worker;  // Apple's libc++ has no std::jthread
#endif
    unsigned volume{100};  // host playback volume (PSP_NATIVE_VOLUME); guest PCM is unchanged
    Statistics stats;
    std::string error;
#ifdef _WIN32
    void open() {
        if(worker.joinable())return;
        WAVEFORMATEX format{};format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=44100;
        format.wBitsPerSample=16;format.nBlockAlign=4;format.nAvgBytesPerSec=176400;
        if(const auto* backend=std::getenv("PSP_NATIVE_AUDIO_BACKEND")){
            if(std::string_view(backend)=="wasapi"){
                worker=std::jthread([this,format](std::stop_token stop){
                    const auto init=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
                    try{
                        if(FAILED(init))throw psprecomp::Error("WASAPI COM initialization failed");
                        render_stream(stop,format);
                    }catch(const std::exception& e){std::lock_guard lock(mutex);error=e.what();}
                    if(SUCCEEDED(init))CoUninitialize();
                });
                return;
            }
            if(std::string_view(backend)!="waveout")throw psprecomp::Error("Unknown PSP_NATIVE_AUDIO_BACKEND");
        }
        const auto status=waveOutOpen(&device,WAVE_MAPPER,&format,0,0,CALLBACK_NULL);
        if(status!=MMSYSERR_NOERROR)throw psprecomp::Error("Cannot open Windows PCM playback device: "+std::to_string(status));
        for(auto& buffer:buffers) {
            buffer.header.lpData=reinterpret_cast<LPSTR>(buffer.pcm.data());buffer.header.dwBufferLength=sizeof(buffer.pcm);
            if(waveOutPrepareHeader(device,&buffer.header,sizeof(WAVEHDR))!=MMSYSERR_NOERROR)throw psprecomp::Error("Cannot prepare Windows PCM buffer");
        }
        worker=std::jthread([this](std::stop_token stop){run(stop);});
        std::cout<<"Audio host PCM opened: 44100 Hz, stereo S16\n";
    }
    void render_stream(std::stop_token stop,const WAVEFORMATEX& format){
        using Microsoft::WRL::ComPtr;
        auto check=[](HRESULT hr,const char* op){
            if(FAILED(hr))throw psprecomp::Error(std::string("WASAPI ")+op+": "+std::to_string(hr));
        };
        struct Signal {
            HANDLE handle=CreateEventW(nullptr,FALSE,FALSE,nullptr);
            ~Signal(){if(handle)CloseHandle(handle);}
        } signal;
        if(!signal.handle)throw psprecomp::Error("Cannot create WASAPI event");
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> endpoint;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> renderer;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&devices)),"enumerate");
        check(devices->GetDefaultAudioEndpoint(eRender,eConsole,&endpoint),"endpoint");
        check(endpoint->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,
                                  reinterpret_cast<void**>(client.GetAddressOf())),"activate");
        // Preserve the 44100 Hz PSP stream. Windows handles endpoint format negotiation.
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
              AUDCLNT_STREAMFLAGS_EVENTCALLBACK|AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM|AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
              400000,0,&format,nullptr),"initialize");
        check(client->SetEventHandle(signal.handle),"event");
        check(client->GetService(IID_PPV_ARGS(&renderer)),"render client");
        if(volume!=100){
            ComPtr<IAudioStreamVolume> gain;
            check(client->GetService(IID_PPV_ARGS(&gain)),"stream volume");
            const float levels[]{volume/100.f,volume/100.f};
            check(gain->SetAllVolumes(2,levels),"volume");
        }
        UINT32 capacity{};
        check(client->GetBufferSize(&capacity),"buffer size");
        std::cout<<"Audio host WASAPI opened: 44100 Hz, stereo S16 capacity="<<capacity<<'\n';
        bool started=false;
        while(!stop.stop_requested()){
            if(started&&WaitForSingleObject(signal.handle,500)!=WAIT_OBJECT_0)
                throw psprecomp::Error("WASAPI render event timeout");
            UINT32 padding{};
            check(client->GetCurrentPadding(&padding),"padding");
            unsigned available;
            {
                std::lock_guard lock(mutex);
                const auto played=stats.sent-padding;
                if(started&&dma&&played>stats.device&&!padding)++stats.drained;
                stats.device=played;
                available=static_cast<unsigned>(queue.size()/2);
                if(!started&&dma&&available<lead)available=0;
            }
            const auto count=std::min(capacity-padding,available);
            if(!count){
                if(!started)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            BYTE* dest{};
            check(renderer->GetBuffer(count,&dest),"buffer");
            {std::lock_guard lock(mutex);take(reinterpret_cast<std::int16_t*>(dest),count);}
            check(renderer->ReleaseBuffer(count,0),"submit");
            {std::lock_guard lock(mutex);stats.sent+=count;}
            if(!started){check(client->Start(),"start");started=true;}
        }
        if(started)client->Stop();
    }
    void run(std::stop_token stop) {
        std::uint32_t last_position{};std::uint64_t played{};
        // No Windows device call holds the guest mixer lock.
        auto fail=[this](const char* reason){std::lock_guard lock(mutex);error=reason;};
        while(!stop.stop_requested()) {
            MMTIME position{};position.wType=TIME_SAMPLES;
            if(waveOutGetPosition(device,&position,sizeof(position))!=MMSYSERR_NOERROR||(position.wType!=TIME_SAMPLES&&position.wType!=TIME_BYTES)){fail("Windows PCM playback position is unavailable");return;}
            const auto raw=position.wType==TIME_SAMPLES?position.u.sample:position.u.cb;
            played+=static_cast<std::uint32_t>(raw-last_position)/(position.wType==TIME_SAMPLES?1u:4u);last_position=raw;  // wraps modulo 2^32
            {std::lock_guard lock(mutex);
                if(played>stats.device&&played>=stats.sent&&stats.sent&&dma)++stats.drained;
                stats.device=played;
            }
            for(auto& buffer:buffers) {
                if(buffer.submitted && !(buffer.header.dwFlags&WHDR_DONE))continue;
                {std::lock_guard lock(mutex);
                    if(!epoch||(!stats.sent&&dma&&queue.size()<lead*2))break;
                    if(queue.size()<buffer.pcm.size()&&(dma||queue.empty()))break;
                    take(buffer.pcm.data(),256);
                }
                if(waveOutWrite(device,&buffer.header,sizeof(WAVEHDR))!=MMSYSERR_NOERROR){fail("Windows PCM submission failed");return;}buffer.submitted=true;
                {std::lock_guard lock(mutex);stats.sent+=256;}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    ~State() {
        worker.request_stop();if(worker.joinable())worker.join();
        if(device){waveOutReset(device);for(auto& buffer:buffers)if(buffer.header.dwFlags&WHDR_PREPARED)waveOutUnprepareHeader(device,&buffer.header,sizeof(WAVEHDR));waveOutClose(device);}
    }
#else
    bool initialized{};
    void open() {
        if(worker.joinable())return;
        // Frames count as played when SDL's device takes them; short device periods keep that close to the 2048-frame lead.
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES,"512");
        if(!SDL_InitSubSystem(SDL_INIT_AUDIO))throw psprecomp::Error(std::string("Cannot start SDL audio: ")+SDL_GetError());
        initialized=true;
        const SDL_AudioSpec format{SDL_AUDIO_S16,2,44100};
        device=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&format,nullptr,nullptr);
        if(!device||!SDL_ResumeAudioStreamDevice(device))
            throw psprecomp::Error(std::string("Cannot open the PCM playback device: ")+SDL_GetError());
        worker=std::thread([this]{run();});
        std::cout<<"Audio host PCM opened: 44100 Hz, stereo S16\n";
    }
    // The waveOut loop over an SDL stream: at most eight 256-frame blocks queued, submitted without the mixer lock.
    void run() {
        std::array<std::int16_t,512> block{};
        auto fail=[this]{std::lock_guard lock(mutex);error=std::string("PCM playback failed: ")+SDL_GetError();};
        while(!stopping) {
            const int queued=SDL_GetAudioStreamQueued(device);
            if(queued<0){fail();return;}
            unsigned free=8-std::min(8u,(static_cast<unsigned>(queued)+1023)/1024);
            {std::lock_guard lock(mutex);
                const auto played=stats.sent-static_cast<unsigned>(queued)/4;
                if(played>stats.device&&!queued&&dma)++stats.drained;
                stats.device=played;
            }
            while(free--) {
                {std::lock_guard lock(mutex);
                    if(!epoch||(!stats.sent&&dma&&queue.size()<lead*2))break;
                    if(queue.size()<block.size()&&(dma||queue.empty()))break;
                    take(block.data(),256);
                }
                if(!SDL_PutAudioStreamData(device,block.data(),sizeof block)){fail();return;}
                {std::lock_guard lock(mutex);stats.sent+=256;}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    ~State() {
        stopping=true;if(worker.joinable())worker.join();
        if(device)SDL_DestroyAudioStream(device);
        if(initialized)SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
#endif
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
        std::unique_lock lock(state_->mutex);
        if(index==-1){index=7;while(index>=0&&!state_->channels[index].available())--index;if(index<0){kernel_.result(0x80260005);return;}}
        if(index<0||index>=8){kernel_.result(0x80260003);return;}
        auto& channel=state_->channels[index];
        if(const auto error=channel.reserve(samples,format)){kernel_.result(error);return;}
        lock.unlock();
        state_->open();
        kernel_.result(index);
    });
    bind(0x6FC46853,"sceAudioChRelease",[this]{
        const auto index=kernel_.arg(0);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        if(!channel.reserved){kernel_.result(0x80260008);return;}if(!channel.waiter.expired()){kernel_.result(0x80260002);return;}channel.reserved=false;kernel_.result(0);
    });
    bind_input();
    // sceAudioOutput2* (audio+0x1324/+0x1344/+0x1360) are the SRC channel at 44100 Hz stereo, the mixer rate:
    // SRCChReserve(samples,44100,2), SRCOutputBlocking and SRCChRelease.
    bind(0x01562BA3,"sceAudioOutput2Reserve",[this]{
        std::unique_lock lock(state_->mutex);
        if(const auto error=state_->src.reserve(kernel_.arg(0))){kernel_.result(error);return;}
        lock.unlock();state_->open();kernel_.result(0);
    });
    bind(0x43196845,"sceAudioOutput2Release",[this]{std::lock_guard lock(state_->mutex);kernel_.result(state_->src.release());});
    // audio+0x20EC: volume above 0xFFFFF is rejected; a NULL buffer returns 0; otherwise the buffer takes a free
    // DMA slot, and the call returns the reserved sample count once a slot is free again.
    using Submit=std::function<std::optional<unsigned>()>;
    auto src_submit=[this](unsigned volume,unsigned buffer)->Submit{
        return [this,volume,buffer,queued=false,slot=std::shared_ptr<int>{}]() mutable -> std::optional<unsigned> {
            std::lock_guard lock(state_->mutex);
            if(!state_->error.empty())throw psprecomp::Error(state_->error);
            auto& src=state_->src;
            if(!queued){
                if(!src.reserved)return 0x80260008;
                if(!buffer)return 0;
                if(src.full()){
                    if(!slot&&!src.waiter.expired())return 0x80260002;
                    if(!slot){slot=std::make_shared<int>();src.waiter=slot;}
                    return {};
                }
                const auto bytes=src.samples*4;
                if(buffer&0x80000000)return 0x80260004;
                if((buffer&1)||!kernel_.memory.contains(buffer,bytes))throw psprecomp::Error("sceAudioOutput2 buffer outside guest memory");
                kernel_.memory.dcache_range(buffer,bytes,true,false);
                src.buffers.push_back({buffer,src.samples,volume});queued=true;
                state_->stats.submitted+=src.samples;
                if(!state_->dma){state_->epoch=std::max<std::uint64_t>(1,kernel_.now());state_->ticks=1;state_->render(kernel_);}
            }
            if(src.full()){if(!slot){slot=std::make_shared<int>();src.waiter=slot;}return {};}
            return src.samples;
        };
    };
    auto src_wait=[this](Submit submit){
        if(const auto result=submit())kernel_.result(*result);
        else kernel_.wait_device(std::move(submit),false,state_->event,1u<<8);
    };
    auto src_output=[this,src_submit,src_wait](unsigned volume,unsigned buffer){
        if(volume>0xfffff){kernel_.result(0x8026000b);return;}
        src_wait(src_submit(volume,buffer));
    };
    bind(0x2D53F36E,"sceAudioOutput2OutputBlocking",[this,src_output]{src_output(kernel_.arg(0),kernel_.arg(1));});
    // vaudio+0xAC8, +0x6E8 and +0x264: the SRC channel at the caller's rate. sceVaudioChReserveBuffering joins two
    // calls of at most 1024 samples in one of the library's own buffers.
    auto vaudio_reserve=[this](bool buffering,bool stretch=false){
        const auto samples=kernel_.arg(0),rate=kernel_.arg(1),channels=kernel_.arg(2);
        std::unique_lock lock(state_->mutex);
        auto& s=*state_;
        if(samples<256||samples>2048){kernel_.result(0x80000104);return;}
        if(channels!=2&&channels!=4){kernel_.result(0x80000108);return;}
        if(s.vaudio_samples){kernel_.result(0x80000021);return;}
        if(channels==4)throw psprecomp::Error("sceVaudio four-channel output is not modelled");
        const bool joined=buffering&&samples<=1024;
        if(const auto error=s.src.reserve(joined?2*samples:samples,rate)){kernel_.result(error);return;}
        if((joined||stretch)&&!s.vaudio_buffer)s.vaudio_buffer=kernel_.allocate_kernel(16384);
        s.vaudio_stretch.reset();if(stretch)s.vaudio_stretch.emplace();
        s.vaudio_samples=samples;s.vaudio_joined=joined;s.vaudio_second=false;s.vaudio_side=0;s.vaudio_dirty=true;
        lock.unlock();state_->open();kernel_.result(0);
    };
    auto vaudio_output=[this,src_output,src_submit,src_wait]{
        const auto volume=kernel_.arg(0);auto buffer=kernel_.arg(1);
        if(std::unique_lock lock(state_->mutex);state_->vaudio_stretch&&state_->vaudio_samples){
            // vaudio+0x0: one input block gives zero or more output blocks, each played in turn; the result is 0.
            auto& s=*state_;const auto bytes=s.vaudio_samples*4;
            if(volume>0xfffff){kernel_.result(0x8026000b);return;}
            if(buffer&&(s.vaudio_effect||(s.vaudio_alc&&!(s.vaudio_samples&7))))
                throw psprecomp::Error("sceVaudio effect and dynamic normalizer output is not modelled");
            if(buffer){
                if(buffer&0x80000000){kernel_.result(0x80000023);return;}
                if((buffer&1)||!kernel_.memory.contains(buffer,bytes))throw psprecomp::Error("sceVaudio buffer outside guest memory");
                std::vector<std::int16_t> pcm(bytes/2);
                for(unsigned i=0;i<pcm.size();++i)pcm[i]=static_cast<std::int16_t>(kernel_.memory.load16(buffer+2*i));
                s.vaudio_stretch->write(pcm);
            }else s.vaudio_stretch->finish();
            lock.unlock();
            src_wait([this,volume,flush=!buffer,src_submit,submit=Submit{}]() mutable->std::optional<unsigned>{
                for(;;){
                    if(submit){
                        if(!submit())return {};
                        submit={};
                    }
                    std::lock_guard lock(state_->mutex);
                    auto& s=*state_;
                    if(!s.vaudio_stretch||!s.src.reserved)return 0;
                    const auto ready=s.vaudio_stretch->frames();
                    if(ready<s.src.samples&&!(flush&&ready))return 0;
                    const auto side=s.vaudio_buffer+8192*s.vaudio_side;s.vaudio_side^=1;
                    const auto block=s.vaudio_stretch->read(s.src.samples);
                    for(unsigned i=0;i<block.size();++i)kernel_.memory.store16(side+2*i,static_cast<std::uint16_t>(block[i]));
                    submit=src_submit(volume,side);
                }
            });
            return;
        }
        {
            std::lock_guard lock(state_->mutex);
            auto& s=*state_;
            if(!s.vaudio_samples){kernel_.result(0x80000001);return;}
            const auto bytes=s.vaudio_samples*4;
            if(buffer&&(s.vaudio_effect||(s.vaudio_alc&&!(s.vaudio_samples&7))))
                throw psprecomp::Error("sceVaudio effect and dynamic normalizer output is not modelled");
            if(s.vaudio_joined){
                const auto half=s.vaudio_buffer+8192*s.vaudio_side;
                if(buffer){
                    if((buffer&1)||!kernel_.memory.contains(buffer,bytes))throw psprecomp::Error("sceVaudio buffer outside guest memory");
                    for(unsigned i=0;i<bytes;i+=2)kernel_.memory.store16(half+(s.vaudio_second?bytes:0)+i,kernel_.memory.load16(buffer+i));
                    s.vaudio_second=!s.vaudio_second;
                    if(s.vaudio_second){kernel_.result(0);return;}
                }else if(s.vaudio_second){
                    kernel_.memory.zero(half+bytes,bytes);s.vaudio_second=false;
                }else{kernel_.result(0);return;}
                buffer=half;s.vaudio_side^=1;
            }
        }
        src_output(volume,buffer);
    };
    auto vaudio_release=[this]{
        std::lock_guard lock(state_->mutex);
        const auto status=state_->src.release();
        if(!status){state_->vaudio_samples=0;state_->vaudio_stretch.reset();}
        kernel_.result(status);
    };
    for(const auto* library:{"sceVaudio","sceVaudio_driver"}){
        kernel.bind(library,0x03B6807D,"sceVaudioChReserve",[vaudio_reserve]{vaudio_reserve(false);});
        kernel.bind(library,0x27ACC20B,"sceVaudioChReserveBuffering",[vaudio_reserve]{vaudio_reserve(true);});
        kernel.bind(library,0x8986295E,"sceVaudioOutputBlocking",vaudio_output);
        kernel.bind(library,0x67585DFD,"sceVaudioChRelease",vaudio_release);
    }
    // vaudio+0x19C and +0x5FC: the buffered channel with a playback speed, 2048 being the recorded one.
    kernel.bind("sceVaudio",0xE8E78DC8,"sceVaudio_E8E78DC8",[vaudio_reserve]{vaudio_reserve(true,true);});
    kernel.bind("sceVaudio",0x504E4745,"sceVaudio_504E4745",[this]{
        const auto speed=kernel_.arg(0);std::lock_guard lock(state_->mutex);
        if(!state_->vaudio_stretch){kernel_.result(0x80000001);return;}
        if(speed<1024||speed>4096){kernel_.result(0x800001fe);return;}
        state_->vaudio_stretch->speed=speed;kernel_.result(0);
    });
    bind(0x136CAF51,"sceAudioOutputBlocking",[this]{output(false,true);});
    bind(0x8C1009B2,"sceAudioOutput",[this]{output(false,false);});
    bind(0x13F592BC,"sceAudioOutputPannedBlocking",[this]{output(true,true);});
    bind(0xE2D56B2D,"sceAudioOutputPanned",[this]{output(true,false);});
    auto rest=[this](bool short_name){const auto index=kernel_.arg(0);std::lock_guard lock(state_->mutex);if(index>=8){kernel_.result(0x80260003);return;}const auto& channel=state_->channels[index];kernel_.result(channel.rest(short_name));};
    bind(0xB011922F,"sceAudioGetChannelRestLength",[rest]{rest(false);});bind(0xE9D97901,"sceAudioGetChannelRestLen",[rest]{rest(true);});
    bind(0xCB2E439E,"sceAudioSetChannelDataLen",[this]{
        const auto index=kernel_.arg(0),samples=kernel_.arg(1);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        kernel_.result(channel.set_length(samples));
    });
    bind(0x95FD0C2D,"sceAudioChangeChannelConfig",[this]{
        const auto index=kernel_.arg(0),format=kernel_.arg(1);std::lock_guard lock(state_->mutex);
        if(index>=8){kernel_.result(0x80260003);return;}auto& channel=state_->channels[index];
        kernel_.result(channel.configure(format));
    });
    // vaudio+0x434: modes 0/1; a change marks the ME parameters dirty for the next output.
    kernel.bind("sceVaudio",0xCBD4AC51,"sceVaudioSetAlcMode",[this]{
        const auto mode=kernel_.arg(0);
        if(mode>=2){kernel_.result(0x80000102);return;}
        std::lock_guard lock(state_->mutex);
        if(state_->vaudio_alc!=int(mode)){state_->vaudio_alc=int(mode);state_->vaudio_dirty=true;}
        kernel_.result(0);
    });
    // vaudio+0x350 (driver A3B71098; sceVaudioSetEffectType passes 0 as the second argument): effect
    // types 0-4 under the vaudio semaphore, returning the second argument. A change marks the ME
    // parameters dirty and, with no SRC output pending in the VSH, sets the audio volume offset.
    auto effect=[this](unsigned type,unsigned value){
        if(type>=5){kernel_.result(0x80000102);return;}
        std::lock_guard lock(state_->mutex);
        if(state_->vaudio_effect!=int(type))
            throw psprecomp::Error("sceVaudio effect type change is not modelled: "+std::to_string(type));
        kernel_.result(value);
    };
    kernel.bind("sceVaudio_driver",0xA3B71098,"sceVaudio_driver_A3B71098",[this,effect]{effect(kernel_.arg(0),kernel_.arg(1));});
    kernel.bind("sceVaudio",0x346FBE94,"sceVaudioSetEffectType",[effect,this]{effect(kernel_.arg(0),0);});
    bind(0xB7E1D8E7,"sceAudioChangeChannelVolume",[this]{
        const auto index=kernel_.arg(0),left=kernel_.arg(1),right=kernel_.arg(2);std::lock_guard lock(state_->mutex);
        if(!AudioChannel::valid_gain(left)||!AudioChannel::valid_gain(right)){kernel_.result(0x8026000b);return;}
        if(index>=8){kernel_.result(0x80260003);return;}
        state_->channels[index].set_gain(left,right);kernel_.result(0);
    });
}
AudioServices::~AudioServices()=default;
AudioServices::Statistics AudioServices::statistics() const {std::lock_guard lock(state_->mutex);return state_->stats;}
// No host device feeds the microphone or an accessory's line, so a recording takes its real time and holds silence.
void AudioServices::pump_input(){
    state_->input.advance(kernel_.now(),[this](unsigned address,unsigned samples){kernel_.memory.zero(address,samples*2);});
}
void AudioServices::bind_input(){
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){
        kernel_.bind("sceAudio",nid,name,[this,function=std::move(function)]{pump_input();function();});
    };
    // audio+0x2C98: the gains it clamps and hands to the codec do not change silence. The codec refuses a source
    // other than its two (codec+0x818); impose selects one for the accessory in use (audio+0x2920).
    auto init=[this]{
        auto& input=state_->input;
        if(input.source>1){kernel_.result(0x80000102);return;}
        if(!input.ready)std::cout<<"Audio input opened: no host microphone is connected, so it records silence\n";
        input.ready=true;kernel_.result(0);
    };
    bind(0x7DE61688,"sceAudioInputInit",init);
    bind(0xE926D3FB,"sceAudioInputInitEx",[this,init]{
        const auto parameters=kernel_.arg(0);
        if(kernel_.user_level()!=8&&((parameters|(parameters+24))&0x80000000u)){kernel_.result(0x80260004);return;}
        if(!kernel_.memory.contains(parameters,24))throw psprecomp::Error("sceAudioInputInitEx parameters outside guest memory");
        init();
    });
    kernel_.bind("sceAudio_driver",0x5182B550,"sceAudio_driver_5182B550",[this]{state_->input.source=kernel_.arg(0);kernel_.result(0);});
    auto start=[this](unsigned count,unsigned rate,unsigned buffer,bool user)->unsigned{
        auto& input=state_->input;
        if(const auto error=input.check(count,rate))return error;
        if(buffer&&user&&((buffer|(buffer+count*2))&0x80000000u))return 0x80260004;
        if(buffer&&((buffer&1)||!kernel_.memory.contains(buffer,count*2)))throw psprecomp::Error("sceAudioInput buffer outside guest memory");
        return input.start(kernel_.now(),count,rate,buffer);
    };
    // audio+0x26F8 waits for the request in progress, one thread at a time.
    using Finish=std::function<unsigned(unsigned)>;
    auto wait=[this](Finish finish){
        auto& input=state_->input;
        if(!input.length){kernel_.result(finish(0x80260001));return;}
        if(!input.waiter.expired()){kernel_.result(finish(0x80260010));return;}
        if(!input.left){kernel_.result(finish(0));return;}
        auto slot=std::make_shared<int>();input.waiter=slot;
        kernel_.wait_device([this,finish,slot]()->std::optional<unsigned>{
            pump_input();if(state_->input.left)return {};
            state_->input.waiter.reset();return finish(0);
        },false,state_->event,1u<<8);
    };
    bind(0x87B2E651,"sceAudioWaitInputEnd",[wait]{wait([](unsigned result){return result;});});
    bind(0x6D4BEC68,"sceAudioInput",[this,start]{kernel_.result(start(kernel_.arg(0),kernel_.arg(1),kernel_.arg(2),kernel_.user_level()!=8));});
    // audio+0x285C: that wait, whatever it returns, and then the request, whose samples arrive after the call.
    bind(0x086E5895,"sceAudioInputBlocking",[this,start,wait]{
        wait([start,count=kernel_.arg(0),rate=kernel_.arg(1),buffer=kernel_.arg(2),user=kernel_.user_level()!=8](unsigned){return start(count,rate,buffer,user);});
    });
    bind(0xA708C6A6,"sceAudioGetInputLength",[this]{const auto& input=state_->input;kernel_.result(input.length?input.length-input.left:0x80260001);});
    bind(0xA633048E,"sceAudioPollInputEnd",[this]{const auto& input=state_->input;kernel_.result(!input.ready?0x80000001:input.length&&input.left?1:0);});
}
void AudioServices::pump(){
    pump_input();
    auto& s=*state_;
    if(!s.dma)return;
    const auto now=kernel_.now();
    if(now<s.epoch)return;
    const auto elapsed=now-s.epoch;
    if(elapsed*44100<s.ticks*64000000ull)return;
    std::lock_guard lock(s.mutex);
    if(!s.error.empty())throw psprecomp::Error(s.error);
    const auto queued=s.queue.size()/2+s.stats.sent;
    const auto limit=s.stats.device+State::lead;
    if(queued>=limit)return;
    const auto count=AudioGrain::due(elapsed,s.ticks,static_cast<unsigned>(limit-queued),s.channels,s.src.front_frames());
    for(unsigned i=0;i<count;++i){
        s.render(kernel_);
        ++s.ticks;
    }
}
void AudioServices::output(bool panned,bool blocking) {
    const auto index=kernel_.arg(0),left=kernel_.arg(1),right=panned?kernel_.arg(2):left,buffer=kernel_.arg(panned?3:2);
    if(index>=8){kernel_.result(0x80260003);return;}
    if((panned&&blocking)?(left|right)>0xffff:(!AudioChannel::valid_gain(left)||!AudioChannel::valid_gain(right))){kernel_.result(0x8026000b);return;}
    auto enqueue=[this,index,left,right,buffer,blocking,slot=std::shared_ptr<int>{}]() mutable -> std::optional<unsigned> {
        std::lock_guard lock(state_->mutex);
        if(!state_->error.empty())throw psprecomp::Error(state_->error);
        auto& channel=state_->channels[index];if(!channel.reserved)return 0x80260001;
        if(!slot&&!channel.waiter.expired())return 0x80260002;
        if(channel.address){
            if(!blocking)return 0x80260002;
            if(!slot){slot=std::make_shared<int>();channel.waiter=slot;}
            return {};
        }
        const auto stride=channel.format==0?4u:2u;
        if(buffer&&((buffer&1)||!kernel_.memory.contains(buffer,channel.samples*stride)))return 0x80260007;
        channel.set_gain(left,right);
        channel.pending=channel.samples;channel.address=buffer;channel.stride=stride;
        if(!buffer)return channel.samples;
        kernel_.memory.dcache_range(buffer,channel.samples*stride,true,false);
        state_->stats.submitted+=channel.samples;
        state_->stats.channel_submitted[index]+=channel.samples;
        state_->stats.channel_samples[index]=channel.samples;
        if(!state_->dma){
            state_->epoch=std::max<std::uint64_t>(1,kernel_.now());
            state_->ticks=1;
            state_->render(kernel_);
        }
        return channel.samples;
    };
    // Only a busy blocking call needs a kernel wait. An immediately
    // accepted buffer also works while guest dispatch is suspended.
    if(const auto result=enqueue())kernel_.result(*result);
    else kernel_.wait_device(std::move(enqueue),false,state_->event,1u<<index);
}
}
