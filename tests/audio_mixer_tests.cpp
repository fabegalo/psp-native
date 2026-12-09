#include "psp_audio_mixer.hpp"
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>

// Blocking outputs may run only two blocks ahead, so the PSP mixer must consume channels smoothly.
// Mixing whole host buffers as Windows completed them (in batches) starved 256-sample channels.
namespace {
void require(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
// Runs 10 s of host time with a guest that refills each channel whenever the blocking rule allows
// (checked every millisecond) and returns the frames mixed while a channel had nothing queued.
// batch_ms>0 instead mixes whole 256-frame periods only at batched host completions.
unsigned starved_frames(std::initializer_list<unsigned> sizes,unsigned batch_ms) {
    std::array<pspnative::AudioChannel,8> channels{};unsigned used=0;
    for(const auto samples:sizes){channels[used].reserved=true;channels[used++].samples=samples;}
    pspnative::MixerPace pace;std::deque<std::int16_t> out;std::uint64_t batched=0;unsigned starved=0;
    for(unsigned now=1;now<=10000;++now) {
        for(auto& channel:channels)while(channel.reserved&&channel.pending+channel.samples<=2*channel.samples) {
            pspnative::AudioBlock block;block.pcm.assign(channel.samples*2,1);channel.blocks.push_back(std::move(block));channel.pending+=channel.samples;
        }
        const std::uint64_t played=std::uint64_t(now)*44100/1000;unsigned frames=0;
        if(!batch_ms)frames=pace.due(played);
        else if(now%batch_ms==0){frames=unsigned((played-batched)/256*256);batched+=frames;}
        const auto taken=pspnative::mix_frames(channels,frames,out);out.clear();
        if(now>100)for(unsigned i=0;i<used;++i)starved+=frames-taken[i];  // the startup lead is mixed before any output
    }
    return starved;
}
}
int main(){try{
    require(starved_frames({64,256,2048},0)==0,"Position-paced mixing left a blocking output without samples");
    // The harness detects the defect: ~20 ms completion batches empty a 256-sample channel.
    require(starved_frames({256},20)>0,"Harness no longer detects batched host-buffer mixing");
    pspnative::MixerPace pace;
    require(pace.due(0)==pspnative::MixerPace::lead&&pace.due(100)==100&&pace.due(100)==0,"Mixer must stay a fixed lead ahead of playback");
    require(pace.due(50000)==pspnative::MixerPace::lead,"Starved device time must not be mixed later");
    std::array<pspnative::AudioChannel,8> channels{};channels[2].reserved=true;channels[2].samples=64;
    pspnative::AudioBlock block;block.pcm.assign(128,0);channels[2].blocks.push_back(block);channels[2].pending=64;
    std::deque<std::int16_t> out;const auto taken=pspnative::mix_frames(channels,256,out);
    require(taken[2]==64&&channels[2].pending==0&&channels[2].blocks.empty()&&out.size()==512,"Mixing must take and free exactly the queued samples");
    std::cout<<"PSP mixer follows host playback in small steps and keeps two-block outputs gapless\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
