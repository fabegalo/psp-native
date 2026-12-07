#pragma once
#include "psp_modules.hpp"
#include "h264_decoder.hpp"
#include "media_formats.hpp"
#include <map>

namespace pspnative {
class MediaServices {
public:
    MediaServices(Kernel& kernel,UtilityModules& modules);
    ~MediaServices();
private:
    struct Atrac;
    Kernel& kernel_;
    UtilityModules& modules_;
    std::unique_ptr<H264Decoder> video_;
    std::map<unsigned,std::unique_ptr<Atrac>> atrac_;
    void register_atrac();
    void require_module(unsigned id);
    Atrac* find_atrac(unsigned id);
    bool audio_frame(Atrac& stream);
    void restart_loop(Atrac& stream);
    unsigned remaining(const Atrac& stream) const;
};
}
