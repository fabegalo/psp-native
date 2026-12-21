#pragma once
#include "psp_modules.hpp"
#include "h264_decoder.hpp"
#include "media_formats.hpp"
#include <deque>
#include <map>

namespace pspnative {
class MpegServices {
public:
    MpegServices(Kernel& kernel,UtilityModules& modules);
    // Delivered access units, written pictures and the last delivered AVC presentation time (90 kHz).
    std::uint64_t avc_units{},avc_pictures{},atrac_units{},video_pts{};
private:
    struct Ring {unsigned packets{},data{},callback{},argument{},gp{},read{},written{},buffered{},mpeg{};bool putting{};};
    struct Queued {AvcUnit unit;unsigned packet_end{};};
    struct Stream {unsigned type{},channel{},consumed{};std::deque<Queued> units;AvcAssembler avc;PsmfAudioAssembler atrac;};
    struct Context {
        // expected_packets counts from stream_base, the ring position where the current stream's packets begin.
        // released: the ring position when the last stream was unregistered; packets before it belong to that stream.
        unsigned address{},size{},ring{},stride{},pixel_format{3},parsed{},expected_packets{},stream_base{},released{},audio_bytes{},audio_channels{};
        bool eof{},flushed{},drained{};
        std::map<unsigned,Stream> streams;std::map<unsigned,unsigned> es;
        MpegDemux demux;std::unique_ptr<H264Decoder> video;std::deque<VideoFrame> pictures;
        std::shared_ptr<void> audio;
    };
    Kernel& kernel_;
    UtilityModules& modules_;
    bool initialized_{};
    unsigned stream_id_{0x1000};
    std::map<unsigned,Ring> rings_;
    std::map<unsigned,Context> contexts_;
    void require_ready(bool initialization=true);
    Context* context(bool allow_detached=false);
    void ring_state(unsigned address,const Ring& ring);
    void put(unsigned ring,unsigned requested,unsigned total=0);
    void parse(Context& context);
    void release_packets(Context& context);
    void get_au(unsigned type);
    void write_picture(Context& context,unsigned output,unsigned stride,unsigned status);
};
}
