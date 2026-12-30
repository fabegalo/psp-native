#pragma once
#include <cstdint>
#include <memory>
#include <span>

// MPEG audio Layer III, one frame at a time, with the same scalar decoder on every host.
namespace pspnative {
class Mp3Decoder {
public:
    static constexpr unsigned largest_frame=1441;  // 144 * 320000 / 32000 + 1 padding byte
    struct Frame {unsigned bytes{},samples{};};  // bytes read; stereo sample pairs written
    Mp3Decoder();
    ~Mp3Decoder();
    Mp3Decoder(const Mp3Decoder&)=delete;
    Mp3Decoder& operator=(const Mp3Decoder&)=delete;
    // Decodes the frame that starts at input[0]; bytes is 0 when no whole Layer III frame is there. A frame
    // whose bit reservoir is missing (the first ones after a jump) is read without samples. Mono fills both sides.
    Frame decode(std::span<const std::uint8_t> input,std::span<std::int16_t,2304> pcm);
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
