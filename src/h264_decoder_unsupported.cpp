#include "h264_decoder.hpp"
#include "psprecomp/common.hpp"

// A4 approves only the Windows Media Foundation H.264 decoder; other hosts report decoding as unsupported.
namespace pspnative {
struct H264Decoder::State {};
H264Decoder::H264Decoder(unsigned,unsigned) {}
H264Decoder::~H264Decoder()=default;
std::vector<VideoFrame> H264Decoder::submit(std::span<const std::uint8_t>,std::int64_t) {
    throw psprecomp::Error("H.264 decoding is unsupported on this host: A4 approves only the Windows Media Foundation decoder");
}
// submit never accepts an access unit, so no picture is ever pending.
std::vector<VideoFrame> H264Decoder::drain() {return {};}
}
