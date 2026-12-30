#include "h264_decoder.hpp"
#include "psprecomp/common.hpp"
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <wrl/client.h>
#include <cstring>

namespace pspnative {
using Microsoft::WRL::ComPtr;
namespace {
void checked(HRESULT result,const char* operation) {
    if(FAILED(result))throw psprecomp::Error(std::string(operation)+": HRESULT "+psprecomp::hex32(static_cast<unsigned>(result)));
}
ComPtr<IMFSample> sample_with_buffer(DWORD bytes) {
    if(bytes>16*1024*1024)throw psprecomp::Error("H.264 output buffer exceeds PSP codec budget");
    ComPtr<IMFSample> sample;ComPtr<IMFMediaBuffer> buffer;
    checked(MFCreateSample(&sample),"MFCreateSample");
    checked(MFCreateMemoryBuffer(bytes,&buffer),"MFCreateMemoryBuffer");
    checked(sample->AddBuffer(buffer.Get()),"AddBuffer");return sample;
}
}
struct H264Decoder::State {
    ComPtr<IMFTransform> decoder;
    ComPtr<IMFMediaType> output;
    bool com{},foundation{};
    ~State() {decoder.Reset();output.Reset();if(foundation)MFShutdown();if(com)CoUninitialize();}
    void output_type() {
        for(DWORD i=0;;++i) {
            ComPtr<IMFMediaType> candidate;
            const auto status=decoder->GetOutputAvailableType(0,i,&candidate);
            if(status==MF_E_NO_MORE_TYPES)break;
            checked(status,"GetOutputAvailableType");GUID subtype{};
            checked(candidate->GetGUID(MF_MT_SUBTYPE,&subtype),"Get output subtype");
            if(subtype!=MFVideoFormat_NV12)continue;
            UINT32 width{},height{};checked(MFGetAttributeSize(candidate.Get(),MF_MT_FRAME_SIZE,&width,&height),"Get video size");
            if(!width||!height||width>2048||height>2048||(width&1)||(height&1))throw psprecomp::Error("Invalid PSP H.264 output dimensions");
            checked(decoder->SetOutputType(0,candidate.Get(),0),"SetOutputType NV12");output=candidate;return;
        }
        throw psprecomp::Error("Windows H.264 decoder has no NV12 output");
    }
    void receive(std::vector<VideoFrame>& frames) {
        for(unsigned count=0;count<64;++count) {
            MFT_OUTPUT_STREAM_INFO info{};checked(decoder->GetOutputStreamInfo(0,&info),"GetOutputStreamInfo");
            ComPtr<IMFSample> sample;
            if(!(info.dwFlags&MFT_OUTPUT_STREAM_PROVIDES_SAMPLES))sample=sample_with_buffer(info.cbSize);
            MFT_OUTPUT_DATA_BUFFER data{};data.pSample=sample.Get();DWORD status{};
            const auto result=decoder->ProcessOutput(0,1,&data,&status);
            if(data.pEvents)data.pEvents->Release();
            if(data.pSample && data.pSample!=sample.Get())sample.Attach(data.pSample);
            if(result==MF_E_TRANSFORM_NEED_MORE_INPUT)return;
            if(result==MF_E_TRANSFORM_STREAM_CHANGE){output_type();continue;}
            checked(result,"ProcessOutput H.264");
            if(!sample)throw psprecomp::Error("H.264 decoder returned no sample");
            VideoFrame frame;
            checked(MFGetAttributeSize(output.Get(),MF_MT_FRAME_SIZE,&frame.width,&frame.height),"Get decoded size");
            UINT32 stride{};
            if(FAILED(output->GetUINT32(MF_MT_DEFAULT_STRIDE,&stride))) {
                LONG calculated{};checked(MFGetStrideForBitmapInfoHeader(MFVideoFormat_NV12.Data1,frame.width,&calculated),"Get NV12 stride");stride=calculated;
            }
            if(stride<frame.width||stride>4096)throw psprecomp::Error("Invalid H.264 NV12 stride");
            frame.stride=stride;frame.matrix=MFGetAttributeUINT32(output.Get(),MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT601);
            checked(sample->GetSampleTime(&frame.timestamp),"Get decoded timestamp");
            ComPtr<IMFMediaBuffer> buffer;checked(sample->ConvertToContiguousBuffer(&buffer),"Get decoded buffer");
            DWORD length{};checked(buffer->GetCurrentLength(&length),"Get decoded buffer size");
            const std::size_t required=std::size_t(stride)*frame.height*3/2;
            if(length<required)throw psprecomp::Error("Truncated NV12 decoder output");
            frame.nv12.resize(required);BYTE* bytes{};checked(buffer->Lock(&bytes,nullptr,nullptr),"Lock decoded buffer");
            std::memcpy(frame.nv12.data(),bytes,required);checked(buffer->Unlock(),"Unlock decoded buffer");
            frames.push_back(std::move(frame));
        }
        throw psprecomp::Error("H.264 decoder output budget exceeded");
    }
};
H264Decoder::H264Decoder(unsigned width,unsigned height):state_(std::make_unique<State>()) {
    if(!width||!height||width>2048||height>2048)throw psprecomp::Error("Invalid H.264 input size");
    const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(com!=RPC_E_CHANGED_MODE)checked(com,"CoInitializeEx");state_->com=SUCCEEDED(com);
    checked(MFStartup(MF_VERSION,MFSTARTUP_FULL),"MFStartup");state_->foundation=true;
    checked(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&state_->decoder)),"Create Windows H.264 decoder");
    ComPtr<IMFAttributes> attributes;checked(state_->decoder->GetAttributes(&attributes),"Get H.264 attributes");
    // Configure decoder threading while retaining picture quality and B-frame order.
    checked(attributes->SetUINT32(CODECAPI_AVDecNumWorkerThreads,1),"Set H.264 worker count");
    // By default Windows holds about twelve pictures back, even in a sequence already in output order. The Media Engine
    // makes a picture wait only for that order, and the XMB draws its picture buffer without checking for the first one.
    checked(attributes->SetUINT32(CODECAPI_AVLowLatencyMode,1),"Set H.264 low latency");
    ComPtr<IMFMediaType> input;checked(MFCreateMediaType(&input),"Create H.264 media type");
    checked(input->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"Set video media type");
    checked(input->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264),"Set H.264 subtype");
    checked(MFSetAttributeSize(input.Get(),MF_MT_FRAME_SIZE,width,height),"Set input frame size");
    checked(input->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive),"Set scan type");
    checked(state_->decoder->SetInputType(0,input.Get(),0),"SetInputType H.264");
    state_->output_type();
    checked(state_->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,0),"Begin H.264 stream");
    checked(state_->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0),"Start H.264 stream");
}
H264Decoder::~H264Decoder()=default;
std::vector<VideoFrame> H264Decoder::submit(std::span<const std::uint8_t> access_unit,std::int64_t timestamp) {
    if(access_unit.empty()||access_unit.size()>4*1024*1024)throw psprecomp::Error("Invalid H.264 access unit size");
    auto sample=sample_with_buffer(static_cast<DWORD>(access_unit.size()));ComPtr<IMFMediaBuffer> buffer;
    checked(sample->GetBufferByIndex(0,&buffer),"Get H.264 input buffer");BYTE* bytes{};
    checked(buffer->Lock(&bytes,nullptr,nullptr),"Lock H.264 input");std::memcpy(bytes,access_unit.data(),access_unit.size());checked(buffer->Unlock(),"Unlock H.264 input");
    checked(buffer->SetCurrentLength(static_cast<DWORD>(access_unit.size())),"Set H.264 input length");
    checked(sample->SetSampleTime(timestamp),"Set H.264 timestamp");
    std::vector<VideoFrame> frames;
    auto status=state_->decoder->ProcessInput(0,sample.Get(),0);
    if(status==MF_E_NOTACCEPTING){state_->receive(frames);status=state_->decoder->ProcessInput(0,sample.Get(),0);}
    checked(status,"ProcessInput H.264");state_->receive(frames);return frames;
}
std::vector<VideoFrame> H264Decoder::drain() {
    checked(state_->decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN,0),"Drain H.264 decoder");
    std::vector<VideoFrame> frames;state_->receive(frames);return frames;
}
}
