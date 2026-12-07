#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pspnative {
struct VideoFrame {
    unsigned width{},height{},stride{},matrix{};
    std::int64_t timestamp{};
    std::vector<std::uint8_t> nv12;
};
class H264Decoder {
public:
    H264Decoder(unsigned width,unsigned height);
    ~H264Decoder();
    H264Decoder(const H264Decoder&)=delete;
    H264Decoder& operator=(const H264Decoder&)=delete;
    std::vector<VideoFrame> submit(std::span<const std::uint8_t> access_unit,std::int64_t timestamp);
    std::vector<VideoFrame> drain();
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
