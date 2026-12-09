#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace pspnative {
struct AudioBlock {std::vector<std::int16_t> pcm;unsigned cursor{};};
struct AudioChannel {bool reserved{};unsigned samples{},format{},pending{},left{32768},right{32768};std::deque<AudioBlock> blocks;};
// Appends `frames` stereo frames mixed from all channels and returns the samples taken from each.
// Taking samples frees channel room immediately, as the PSP mixer does.
inline std::array<unsigned,8> mix_frames(std::array<AudioChannel,8>& channels,unsigned frames,std::deque<std::int16_t>& out) {
    std::array<unsigned,8> consumed{};
    for(unsigned frame=0;frame<frames;++frame) {
        int left=0,right=0;
        for(unsigned index=0;index<8;++index) {
            auto& channel=channels[index];if(channel.blocks.empty())continue;
            auto& block=channel.blocks.front();left+=block.pcm[block.cursor*2];right+=block.pcm[block.cursor*2+1];
            ++consumed[index];if(++block.cursor*2==block.pcm.size())channel.blocks.pop_front();
        }
        out.push_back(static_cast<std::int16_t>(std::clamp(left,-32768,32767)));out.push_back(static_cast<std::int16_t>(std::clamp(right,-32768,32767)));
    }
    for(unsigned index=0;index<8;++index)channels[index].pending-=consumed[index];
    return consumed;
}
// Keeps the PSP mixer a fixed lead ahead of host playback, consuming channels in small steps as the
// device position advances. Blocking outputs run at most two blocks ahead, and Windows completes
// waveOut buffers in ~10 ms batches, so mixing per completed buffer emptied short channels and mixed
// in silence. Time the device spent starved (a host stall) is not mixed later, so latency stays bounded.
struct MixerPace {
    static constexpr std::uint64_t lead=2048;
    std::uint64_t mixed{};
    unsigned due(std::uint64_t played) {mixed=std::max(mixed,played);const auto frames=played+lead-mixed;mixed+=frames;return static_cast<unsigned>(frames);}
};
}
