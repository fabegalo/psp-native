#pragma once
#include "psp_modules.hpp"
#include <array>
#include <map>

namespace pspnative {
class SasServices {
public:
    SasServices(Kernel& kernel,UtilityModules& modules);
    void before_disc_write(unsigned destination,std::span<const std::uint8_t> bytes);
private:
    struct ReplacedBlock {
        std::array<std::uint8_t,16> original,replacement;
    };
    struct Voice {
        unsigned source{},size{},offset{},loop_offset{},sample{},pitch{4096},envelope{},sustain{0x40000000};
        std::array<int,4> volume{4096,4096,0,0};
        std::array<unsigned,4> rate{0x40000000,0,0,0x40000000},curve{0,1,1,1};
        std::array<int,28> decoded{};
        std::map<unsigned,ReplacedBlock> replaced;
        unsigned fraction{},startup{};
        int current{},following{};
        int previous{},older{},phase{},noise{-1},simple1{},simple2{};
        bool active{},loop{},pcm{},simple{};
        bool source_ended{},primed{},following_valid{};
    };
    struct Core {
        unsigned grain{},voices{},mode{},ended{},paused{};
        int effect{-1},delay{},feedback{};
        std::array<int,2> effect_volume{4096,4096};
        bool dry{true},wet{};
        std::array<Voice,32> voice;
    };
    Kernel& kernel_;
    UtilityModules& modules_;
    std::map<unsigned,Core> cores_;
    Core* core();
    Voice* voice();
    int next_sample(Voice& voice);
    int resample(Voice& voice);
    void envelope(Voice& voice);
    void mix(bool with_mix);
};
}
