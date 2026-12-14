#pragma once
#include "psp_modules.hpp"
#include "h264_decoder.hpp"
#include "media_formats.hpp"
#include <array>
#include <filesystem>
#include <map>

namespace pspnative {
class MediaServices {
public:
    MediaServices(Kernel& kernel,UtilityModules& modules);
    ~MediaServices();
    // me_wrapper sceMeBootStart over flash0's Media Engine images.
    void bind_media_engine(const std::filesystem::path& flash0);
private:
    struct Atrac;
    struct Avcodec;
    Kernel& kernel_;
    UtilityModules& modules_;
    std::unique_ptr<Avcodec> avcodec_;
    std::map<unsigned,std::unique_ptr<Atrac>> atrac_;
    // Codec of each of the six ATRAC IDs (1 ATRAC3plus, 0 ATRAC3, 0xff unassigned), as sceAtracReinit
    // sets them; libatrac3plus module_start calls sceAtracReinit(2,2).
    std::array<std::uint8_t,6> atrac_slots_{1,1,0,0,0xff,0xff};
    void register_atrac();
    void register_avcodec();
    void require_module(unsigned id);
    Atrac* find_atrac(unsigned id);
    bool audio_frame(Atrac& stream);
    void restart_loop(Atrac& stream);
    unsigned remaining(const Atrac& stream) const;
};
}
