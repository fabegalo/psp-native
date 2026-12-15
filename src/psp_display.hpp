#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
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
private:
    struct Framebuffer {unsigned address{},stride{},format{};};
    struct Interrupt {unsigned entry{},argument{},gp{};bool enabled{},pending{};};
    Kernel& kernel_;
    HostWindow& window_;
    Framebuffer framebuffer_,pending_;
    std::vector<std::uint32_t> pixels_=std::vector<std::uint32_t>(480*272);
    bool latched_{},mode_set_{},lcd_on_{true};
    unsigned hold_mode_{};
    std::map<unsigned,Interrupt> handlers_;
    std::uint64_t blank_{};
    std::uint64_t vcount_{};
    // LCD backlight: display_01g selection index and brightness percent. Without an
    // IdStorage LCD calibration key its selection table is {0,24,40,72,100}.
    unsigned backlight_sel_{1},brightness_{24};
    void present();
};
}
