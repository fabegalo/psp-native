#include "aac_decoder.hpp"
#include "psprecomp/common.hpp"
#define OSCL_IMPORT_REF
#include "../third_party/aacdec/pvmp4audiodecoder_api.h"
#include <algorithm>
#include <vector>

namespace pspnative {
struct AacDecoder::State {
    unsigned rate{},channels{};
    tPVMP4AudioDecoderExternal config{};
    std::vector<std::uint64_t> memory;
    std::vector<std::uint8_t> input;
    std::vector<std::int16_t> output;
    void start(unsigned count) {
        channels=count;config={};config.outputFormat=OUTPUTFORMAT_16PCM_INTERLEAVED;config.desiredChannels=2;
        memory.assign((PVMP4AudioDecoderGetMemRequirements()+7)/8,0);
        if(PVMP4AudioDecoderInitLibrary(&config,memory.data())||PVMP4SetAudioConfig(&config,memory.data(),1,static_cast<Int>(rate),static_cast<int>(count),MP4AUDIO_AAC_LC))
            throw psprecomp::Error("AAC decoder setup failed for "+std::to_string(rate)+" Hz");
    }
};
AacDecoder::AacDecoder(unsigned rate):state_(std::make_unique<State>()) {state_->rate=rate;state_->start(2);}
AacDecoder::~AacDecoder()=default;
unsigned AacDecoder::decode(std::span<const std::uint8_t> input,std::span<std::int16_t,2048> pcm) {
    auto& s=*state_;
    if(input.empty()||input.size()>largest_frame)return 0;
    // The context gives only the rate: the first element of the stream, single or pair, gives the channels.
    if(const unsigned element=input[0]>>5;element<2&&element+1!=s.channels)s.start(element+1);
    // The library checks the length after it has read, so the frame gets zeros after it.
    s.input.assign(8192,0);std::ranges::copy(input,s.input.begin());s.output.assign(4096,0);
    auto& c=s.config;c.pInputBuffer=s.input.data();c.inputBufferCurrentLength=static_cast<Int>(input.size());c.inputBufferUsedLength=0;c.remainderBits=0;
    c.pOutputBuffer=s.output.data();c.pOutputBuffer_plus=nullptr;
    if(PVMP4AudioDecodeFrame(&c,s.memory.data())!=MP4AUDEC_SUCCESS||c.frameLength!=samples||c.inputBufferUsedLength<=0||c.inputBufferUsedLength>static_cast<Int>(input.size()))return 0;
    std::copy_n(s.output.begin(),pcm.size(),pcm.begin());
    return static_cast<unsigned>(c.inputBufferUsedLength);
}
}
