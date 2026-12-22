#include "h264_decoder.hpp"
#include "h264_headers.hpp"
#include "psprecomp/common.hpp"
#include <VideoToolbox/VideoToolbox.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <type_traits>

// macOS: the system decoder returns pictures in decoding order, so this adapter restores the output order.
namespace pspnative {
namespace {
struct Release {void operator()(CFTypeRef value) const {if(value)CFRelease(value);}};
template<class T> using Owned=std::unique_ptr<std::remove_pointer_t<T>,Release>;
void checked(OSStatus status,const char* operation) {
    if(status!=noErr)throw psprecomp::Error(std::string(operation)+": OSStatus "+std::to_string(status));
}
}
struct H264Decoder::State {
    struct Waiting {std::int64_t order{};VideoFrame frame;};
    std::map<unsigned,std::vector<std::uint8_t>> sequences,picture_sets;
    H264Sequence sequence;
    Owned<CMVideoFormatDescriptionRef> format;
    Owned<VTDecompressionSessionRef> session;
    bool changed{},session_full_range{};
    OSStatus status{};Owned<CVImageBufferRef> image;
    std::int64_t order_high{},order_low{};
    std::vector<Waiting> waiting;
    ~State() {close();}
    void close() {if(session)VTDecompressionSessionInvalidate(session.get());session.reset();}
    static void decoded(void* self,void*,OSStatus status,VTDecodeInfoFlags,CVImageBufferRef image,CMTime,CMTime) {
        auto& state=*static_cast<State*>(self);state.status=status;
        if(image)state.image.reset(static_cast<CVImageBufferRef>(const_cast<void*>(CFRetain(image))));
    }
    void store(std::map<unsigned,std::vector<std::uint8_t>>& sets,unsigned id,std::span<const std::uint8_t> unit) {
        auto& stored=sets[id];if(std::equal(stored.begin(),stored.end(),unit.begin(),unit.end()))return;
        stored.assign(unit.begin(),unit.end());changed=true;
    }
    // Follows the parameter sets of the picture about to be decoded.
    void activate(unsigned picture_set) {
        const auto picture=picture_sets.find(picture_set);if(picture==picture_sets.end())throw psprecomp::Error("H.264 slice without its picture parameters");
        const auto id=h264_picture_set(picture->second).sequence;
        const auto found=sequences.find(id);if(found==sequences.end())throw psprecomp::Error("H.264 slice without its sequence parameters");
        if(session&&!changed&&sequence.id==id)return;
        sequence=h264_sequence(found->second);
        if(sequence.cropped||sequence.order_type==1)throw psprecomp::Error("H.264 cropping or picture order type 1 is not modelled on this host");
        std::vector<const std::uint8_t*> data{found->second.data()};std::vector<std::size_t> sizes{found->second.size()};
        for(const auto& [other,bytes]:picture_sets)if(h264_picture_set(bytes).sequence==id){data.push_back(bytes.data());sizes.push_back(bytes.size());}
        CMVideoFormatDescriptionRef description{};
        checked(CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault,data.size(),data.data(),sizes.data(),4,&description),"Describe the H.264 stream");
        format.reset(description);changed=false;
        if(session&&session_full_range==sequence.full_range&&VTDecompressionSessionCanAcceptFormatDescription(session.get(),description))return;
        close();
        // Ask for the stream's own sample range: the other one makes VideoToolbox convert every sample.
        const SInt32 pixels=sequence.full_range?kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        const Owned<CFNumberRef> number(CFNumberCreate(kCFAllocatorDefault,kCFNumberSInt32Type,&pixels));
        const void* key=kCVPixelBufferPixelFormatTypeKey;const void* value=number.get();
        const Owned<CFDictionaryRef> attributes(CFDictionaryCreate(kCFAllocatorDefault,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks));
        const VTDecompressionOutputCallbackRecord callback{decoded,this};VTDecompressionSessionRef created{};
        checked(VTDecompressionSessionCreate(kCFAllocatorDefault,description,nullptr,attributes.get(),&callback,&created),"Create the macOS H.264 decoder");
        session.reset(created);session_full_range=sequence.full_range;
    }
    VideoFrame decode(std::vector<std::uint8_t>& units,std::int64_t timestamp) {
        CMBlockBufferRef block{};
        checked(CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault,units.data(),units.size(),kCFAllocatorNull,nullptr,0,units.size(),0,&block),"Wrap the H.264 access unit");
        const Owned<CMBlockBufferRef> data(block);const std::size_t size=units.size();CMSampleBufferRef sample{};
        checked(CMSampleBufferCreateReady(kCFAllocatorDefault,block,format.get(),1,0,nullptr,1,&size,&sample),"Create the H.264 sample");
        const Owned<CMSampleBufferRef> input(sample);image.reset();status=noErr;
        checked(VTDecompressionSessionDecodeFrame(session.get(),sample,0,nullptr,nullptr),"Decode H.264 access unit");
        checked(VTDecompressionSessionWaitForAsynchronousFrames(session.get()),"Finish H.264 access unit");
        checked(status,"Decode H.264 picture");if(!image)throw psprecomp::Error("H.264 decoder returned no picture");
        const Owned<CVImageBufferRef> output=std::move(image);auto* pixels=output.get();VideoFrame frame;
        frame.width=frame.stride=static_cast<unsigned>(CVPixelBufferGetWidth(pixels));frame.height=static_cast<unsigned>(CVPixelBufferGetHeight(pixels));
        if(frame.width!=sequence.width||frame.height!=sequence.height||CVPixelBufferGetPlaneCount(pixels)!=2)throw psprecomp::Error("Unexpected H.264 picture layout");
        frame.matrix=sequence.matrix;frame.timestamp=timestamp;frame.nv12.resize(std::size_t(frame.width)*frame.height*3/2);
        checked(CVPixelBufferLockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly),"Lock the H.264 picture");
        auto* out=frame.nv12.data();
        for(unsigned plane=0;plane<2;++plane) {
            const auto* rows=static_cast<const std::uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pixels,plane));const auto stride=CVPixelBufferGetBytesPerRowOfPlane(pixels,plane);
            for(unsigned y=0;y<frame.height/(plane+1);++y,out+=frame.width)std::memcpy(out,rows+y*stride,frame.width);
        }
        CVPixelBufferUnlockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly);return frame;
    }
    void release(std::vector<VideoFrame>& frames,std::size_t keep) {
        while(waiting.size()>keep) {
            const auto first=std::min_element(waiting.begin(),waiting.end(),[](const auto& a,const auto& b){return a.order<b.order;});
            frames.push_back(std::move(first->frame));waiting.erase(first);
        }
    }
};
H264Decoder::H264Decoder(unsigned width,unsigned height):state_(std::make_unique<State>()) {
    if(!width||!height||width>2048||height>2048)throw psprecomp::Error("Invalid H.264 input size");
}
H264Decoder::~H264Decoder()=default;
std::vector<VideoFrame> H264Decoder::submit(std::span<const std::uint8_t> access_unit,std::int64_t timestamp) {
    if(access_unit.empty()||access_unit.size()>4*1024*1024)throw psprecomp::Error("Invalid H.264 access unit size");
    auto& state=*state_;std::vector<std::uint8_t> slices;std::span<const std::uint8_t> first;
    for(const auto unit:h264_units(access_unit)) {
        const auto type=unit[0]&31;
        if(type==7)state.store(state.sequences,h264_sequence(unit).id,unit);
        else if(type==8)state.store(state.picture_sets,h264_picture_set(unit).id,unit);
        else if(type>=2&&type<=4)throw psprecomp::Error("H.264 data partitioning is not modelled on this host");
        else if(type==1||type==5) {
            if(first.empty())first=unit;
            for(int shift=24;shift>=0;shift-=8)slices.push_back(static_cast<std::uint8_t>(unit.size()>>shift));
            slices.insert(slices.end(),unit.begin(),unit.end());
        }
    }
    std::vector<VideoFrame> frames;if(first.empty())return frames;
    state.activate(h264_slice_picture_set(first));const auto slice=h264_slice(first,state.sequence);
    // 8.2.1.1: the picture order count from its transmitted low bits; an IDR picture restarts it.
    if(slice.idr){state.release(frames,0);state.order_high=state.order_low=0;}
    std::int64_t order=0;
    if(!state.sequence.order_type) {
        const std::int64_t range=std::int64_t(1)<<state.sequence.order_bits,low=slice.order_lsb;auto high=state.order_high;
        if(low<state.order_low&&state.order_low-low>=range/2)high+=range;
        else if(low>state.order_low&&low-state.order_low>range/2)high-=range;
        order=high+low;if(slice.reference){state.order_high=high;state.order_low=low;}
    }
    state.waiting.push_back({order,state.decode(slices,timestamp)});state.release(frames,state.sequence.reorder);return frames;
}
std::vector<VideoFrame> H264Decoder::drain() {std::vector<VideoFrame> frames;state_->release(frames,0);return frames;}
}
