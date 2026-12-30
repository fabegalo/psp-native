#pragma once
#include <cstdint>
#include <memory>
#include <span>

// AAC-LC raw frames (no ADTS), one at a time, with the same integer decoder on every host.
namespace pspnative {
class AacDecoder {
public:
    static constexpr unsigned largest_frame=0x609;  // avcodec+0xA10: the longest input the original hands to the ME
    static constexpr unsigned samples=1024;  // stereo sample pairs written by each frame
    explicit AacDecoder(unsigned rate);
    ~AacDecoder();
    AacDecoder(const AacDecoder&)=delete;
    AacDecoder& operator=(const AacDecoder&)=delete;
    // Returns the bytes read, or 0 when the input does not decode. Mono fills both sides.
    unsigned decode(std::span<const std::uint8_t> input,std::span<std::int16_t,2048> pcm);
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
