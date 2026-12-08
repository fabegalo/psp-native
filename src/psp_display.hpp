#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"

namespace pspnative {
class DisplayServices {
public:
    DisplayServices(Kernel& kernel,HostWindow& window);
    void pump();
    std::uint64_t presentations{},nonzero_frames{};
private:
    struct Framebuffer {unsigned address{},stride{},format{};};
    struct Interrupt {unsigned entry{},argument{},gp{};bool enabled{},pending{};};
    Kernel& kernel_;
    HostWindow& window_;
    Framebuffer framebuffer_,pending_;
    bool latched_{},mode_set_{};
    std::map<unsigned,Interrupt> handlers_;
    std::uint64_t blank_{};
    std::uint64_t vcount_{};
    void present();
};
}
