#include "mp3_decoder.hpp"
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "../third_party/minimp3/minimp3.h"

namespace pspnative {
struct Mp3Decoder::State {mp3dec_t decoder{};};
Mp3Decoder::Mp3Decoder():state_(std::make_unique<State>()) {mp3dec_init(&state_->decoder);}
Mp3Decoder::~Mp3Decoder()=default;
Mp3Decoder::Frame Mp3Decoder::decode(std::span<const std::uint8_t> input,std::span<std::int16_t,2304> pcm) {
    // The exact frame length keeps the library from searching the bytes after it for another frame.
    if(input.size()<4||!hdr_valid(input.data()))return {};
    const auto size=hdr_frame_bytes(input.data(),0)+hdr_padding(input.data());
    if(hdr_frame_bytes(input.data(),0)<=0||static_cast<std::size_t>(size)>input.size())return {};
    mp3dec_frame_info_t info{};
    const int samples=mp3dec_decode_frame(&state_->decoder,input.data(),size,pcm.data(),&info);
    if(info.frame_bytes!=size)return {};
    if(info.channels==1)for(int i=samples;i-->0;)pcm[2*i]=pcm[2*i+1]=pcm[i];
    return {static_cast<unsigned>(size),static_cast<unsigned>(samples)};
}
}
