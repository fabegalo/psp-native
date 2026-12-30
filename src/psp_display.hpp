#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
#include <array>
#include <chrono>
#include <vector>

namespace pspnative {
class DisplayServices {
public:
    DisplayServices(Kernel& kernel,HostWindow& window);
    void pump();
    // display_01g starts as a boot module in mode 0 at 480x272; firmware never sets it again.
    void boot_mode(){mode_set_=true;window_.show();}
    std::string summary() const;
    std::uint64_t presentations{},nonzero_frames{},framebuffer_sets{},changed_images{},vblank_waits{};
    // Host times of the application's framebuffer switches (level 2), for frame-time measurement; a runner drains it.
    std::vector<std::chrono::steady_clock::time_point> flips;
private:
    struct Framebuffer {unsigned address{},stride{},format{};};
    struct Interrupt {unsigned entry{},argument{},gp{};bool enabled{},pending{};};
    Kernel& kernel_;
    HostWindow& window_;
    // display_01g keeps four framebuffer levels (records at +0x40, 0x14 bytes each); its vblank handler
    // latches pending addresses and shows the lowest-numbered level with an address. sceDisplaySetFrameBuf
    // is level 2; impose draws its screens on level 0 above the application.
    struct Level {Framebuffer shown,pending;bool latched{},configured{};};
    std::array<Level,4> levels_{};
    const Framebuffer& visible() const;
    unsigned set_level(unsigned level,unsigned address,unsigned stride,unsigned format,unsigned sync);
    std::vector<std::uint32_t> pixels_=std::vector<std::uint32_t>(480*272);
    bool mode_set_{},lcd_on_{true},has_color_{};
    unsigned hold_mode_{};
    std::int8_t color_space_{},adaptive_backlight_{};  // display_03g state+0x6D and +0x6F
    std::map<unsigned,Interrupt> handlers_;
    std::uint64_t blank_{};
    std::uint64_t vcount_{};
    // LCD backlight: display_01g selection index and brightness percent. Without an
    // IdStorage LCD calibration key its selection table is {0,24,40,72,100}.
    unsigned backlight_sel_{1},brightness_{24};
    // display_02g's video encoder (sceDve_driver, state+0x80), which a PSP-1000 lacks. No cable is ever attached,
    // so these are the settings the firmware may still make for one.
    void bind_video_encoder();
    struct VideoEncoder {unsigned output{},interlace{},hold{},position{15};std::array<unsigned,3> picture{};} encoder_;
    void present();
};
}
