// SPDX-License-Identifier: BSD-3-Clause
#include "atrac_decoder.h"
#include "at3_decoders.h"
#include "compat.h"
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace {
struct Decoder {
    ATRAC3Context* at3{};
    ATRAC3PContext* plus{};
    int block_bytes{};
    ~Decoder() {if(at3)atrac3_free(at3);if(plus)atrac3p_free(plus);}
};
std::mutex initialization;
}
void av_log(int level,const char* format,...) {
    if(level>AV_LOG_WARNING) return;
    va_list args;va_start(args,format);std::fputs("ATRAC: ",stderr);std::vfprintf(stderr,format,args);va_end(args);
    std::fputc('\n',stderr);
}
extern "C" void* psp_atrac_create(int codec,int channels,int block_bytes,const uint8_t* extra,int extra_bytes) {
    try {
        if(codec<0||codec>1||channels<1||channels>2||block_bytes<1||block_bytes>4096||extra_bytes<0||extra_bytes>64||(!extra&&extra_bytes)) return nullptr;
        if(codec==0 && extra_bytes!=10 && extra_bytes!=12 && extra_bytes!=14) return nullptr;
        std::lock_guard lock(initialization);
        auto result=std::make_unique<Decoder>();result->block_bytes=block_bytes;
        if(codec==0)result->at3=atrac3_alloc(channels,&result->block_bytes,extra,extra_bytes);
        else result->plus=atrac3p_alloc(channels,&result->block_bytes);
        if(!result->at3&&!result->plus) return nullptr;
        return result.release();
    } catch(...) {return nullptr;}
}
extern "C" int psp_atrac_decode(void* opaque,const uint8_t* frame,int frame_bytes,float* left,float* right,int capacity,int* samples) {
    if(samples)*samples=0;
    try {
        auto* decoder=static_cast<Decoder*>(opaque);
        if(!decoder||!frame||!left||!right||!samples||capacity<2048||frame_bytes!=decoder->block_bytes) return -1;
        std::vector<uint8_t> padded(frame,frame+frame_bytes);padded.resize(frame_bytes+AV_INPUT_BUFFER_PADDING_SIZE);
        std::array<float,2048> channel0{},channel1{};float* planes[]={channel0.data(),channel1.data()};
        int count=0;
        const int consumed=decoder->at3 ? atrac3_decode_frame(decoder->at3,planes,&count,padded.data(),frame_bytes) : atrac3p_decode_frame(decoder->plus,planes,&count,padded.data(),frame_bytes);
        if(consumed<0||count<0||count>2048)return -1;
        for(int i=0;i<count;++i)if(!std::isfinite(channel0[i])||!std::isfinite(channel1[i]))return -1;
        std::copy_n(channel0.data(),count,left);std::copy_n(channel1.data(),count,right);*samples=count;return consumed;
    } catch(...) {return -1;}
}
extern "C" void psp_atrac_flush(void* opaque) {
    auto* decoder=static_cast<Decoder*>(opaque);if(!decoder)return;
    if(decoder->at3)atrac3_flush_buffers(decoder->at3);else atrac3p_flush_buffers(decoder->plus);
}
extern "C" void psp_atrac_destroy(void* decoder) {delete static_cast<Decoder*>(decoder);}
