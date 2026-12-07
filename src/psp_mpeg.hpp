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
private:
    struct Ring {unsigned packets{},data{},callback{},argument{},read{},written{},buffered{},mpeg{};};
    struct Context {unsigned address{},size{},ring{},stride{},pixel_format{3};std::map<unsigned,unsigned> streams;std::map<unsigned,unsigned> es;};
    Kernel& kernel_;
    UtilityModules& modules_;
    bool initialized_{};
    unsigned stream_id_{0x1000};
    std::map<unsigned,Ring> rings_;
    std::map<unsigned,Context> contexts_;
    void require_ready(bool initialization=true);
    Context* context();
    void ring_state(unsigned address,const Ring& ring);
};
}
