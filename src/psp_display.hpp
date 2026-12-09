#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
#include <vector>

namespace pspnative {
class DisplayServices {
public:
    DisplayServices(Kernel& kernel,HostWindow& window);
    void pump();
    std::uint64_t presentations{},nonzero_frames{},framebuffer_sets{},changed_images{},vblank_waits{};
private:
    struct Framebuffer {unsigned address{},stride{},format{};};
    struct Interrupt {unsigned entry{},argument{},gp{};bool enabled{},pending{};};
    Kernel& kernel_;
    HostWindow& window_;
    Framebuffer framebuffer_,pending_;
    std::vector<std::uint32_t> pixels_=std::vector<std::uint32_t>(480*272);
    bool latched_{},mode_set_{};
    std::map<unsigned,Interrupt> handlers_;
    std::uint64_t blank_{};
    std::uint64_t vcount_{};
    void present();
};
}
