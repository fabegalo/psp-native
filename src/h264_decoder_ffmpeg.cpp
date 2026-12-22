#include "h264_decoder.hpp"
#include "h264_headers.hpp"
#include "psprecomp/common.hpp"
#include <cstring>
#include <string>
extern "C" {
#include <libavcodec/avcodec.h>
}

// Linux: the system's own FFmpeg (libavcodec), linked on the user's computer and never packaged.
namespace pspnative {
namespace {
void checked(int result,const char* operation) {
    if(result>=0)return;
    char text[AV_ERROR_MAX_STRING_SIZE]{};av_strerror(result,text,sizeof(text));
    throw psprecomp::Error(std::string(operation)+": "+text);
}
}
struct H264Decoder::State {
    AVCodecContext* context{};AVPacket* packet{};AVFrame* picture{};
    std::vector<std::uint8_t> input;
    ~State() {av_frame_free(&picture);av_packet_free(&packet);avcodec_free_context(&context);}
    void receive(std::vector<VideoFrame>& frames) {
        for(unsigned count=0;count<64;++count) {
            const auto result=avcodec_receive_frame(context,picture);
            if(result==AVERROR(EAGAIN)||result==AVERROR_EOF)return;
            checked(result,"Decode H.264 picture");
            if(picture->format!=AV_PIX_FMT_YUV420P&&picture->format!=AV_PIX_FMT_YUVJ420P)throw psprecomp::Error("H.264 sample format is not 8-bit 4:2:0");
            if(picture->width<=0||picture->height<=0||picture->width>2048||picture->height>2048||(picture->width&1)||(picture->height&1))throw psprecomp::Error("Invalid PSP H.264 output dimensions");
            VideoFrame frame;frame.width=frame.stride=static_cast<unsigned>(picture->width);frame.height=static_cast<unsigned>(picture->height);
            frame.matrix=picture->colorspace==AVCOL_SPC_BT709?1:2;frame.timestamp=picture->pts;
            frame.nv12.resize(std::size_t(frame.width)*frame.height*3/2);auto* out=frame.nv12.data();
            for(unsigned y=0;y<frame.height;++y,out+=frame.width)std::memcpy(out,picture->data[0]+std::ptrdiff_t(y)*picture->linesize[0],frame.width);
            for(unsigned y=0;y<frame.height/2;++y) {
                const auto* u=picture->data[1]+std::ptrdiff_t(y)*picture->linesize[1];const auto* v=picture->data[2]+std::ptrdiff_t(y)*picture->linesize[2];
                for(unsigned x=0;x<frame.width/2;++x){*out++=u[x];*out++=v[x];}
            }
            av_frame_unref(picture);frames.push_back(std::move(frame));
        }
        throw psprecomp::Error("H.264 decoder output budget exceeded");
    }
};
H264Decoder::H264Decoder(unsigned width,unsigned height):state_(std::make_unique<State>()) {
    if(!width||!height||width>2048||height>2048)throw psprecomp::Error("Invalid H.264 input size");
    const auto* codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    if(!codec)throw psprecomp::Error("This system's FFmpeg has no H.264 decoder; install the distribution's full libavcodec");
    av_log_set_level(AV_LOG_ERROR);
    state_->context=avcodec_alloc_context3(codec);state_->packet=av_packet_alloc();state_->picture=av_frame_alloc();
    if(!state_->context||!state_->packet||!state_->picture)throw psprecomp::Error("Cannot allocate the H.264 decoder");
    state_->context->thread_count=1;      // frame threads would delay every picture
    state_->context->apply_cropping=0;    // whole macroblocks, as the Media Engine and Windows return them
    checked(avcodec_open2(state_->context,codec,nullptr),"Open the FFmpeg H.264 decoder");
}
H264Decoder::~H264Decoder()=default;
std::vector<VideoFrame> H264Decoder::submit(std::span<const std::uint8_t> access_unit,std::int64_t timestamp) {
    if(access_unit.empty()||access_unit.size()>4*1024*1024)throw psprecomp::Error("Invalid H.264 access unit size");
    // Without a stated reorder depth FFmpeg guesses it and can lose the first reordered pictures. Strict mode
    // waits for the level's picture buffer instead; a stream already in output order needs no wait.
    for(const auto unit:h264_units(access_unit))if((unit[0]&31)==7)
        state_->context->strict_std_compliance=h264_sequence(unit).order_type==2?FF_COMPLIANCE_NORMAL:FF_COMPLIANCE_STRICT;
    state_->input.assign(access_unit.begin(),access_unit.end());state_->input.resize(access_unit.size()+AV_INPUT_BUFFER_PADDING_SIZE);
    state_->packet->data=state_->input.data();state_->packet->size=static_cast<int>(access_unit.size());state_->packet->pts=timestamp;
    std::vector<VideoFrame> frames;
    auto status=avcodec_send_packet(state_->context,state_->packet);
    if(status==AVERROR(EAGAIN)){state_->receive(frames);status=avcodec_send_packet(state_->context,state_->packet);}
    checked(status,"Submit H.264 access unit");state_->receive(frames);return frames;
}
std::vector<VideoFrame> H264Decoder::drain() {
    checked(avcodec_send_packet(state_->context,nullptr),"Drain H.264 decoder");
    std::vector<VideoFrame> frames;state_->receive(frames);avcodec_flush_buffers(state_->context);return frames;
}
}
