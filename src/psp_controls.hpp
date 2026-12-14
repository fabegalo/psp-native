#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
#include <array>
#include <deque>

namespace pspnative {
class ControllerServices {
public:
    ControllerServices(Kernel& kernel,HostWindow& window);
    void pump();
    std::uint64_t reads{},active_samples{},button_samples{};
private:
    struct Sample {unsigned timestamp{};ControllerState state;};
    Kernel& kernel_;
    HostWindow& window_;
    unsigned mode_{},cycle_{};
    int idle_reset_{-1},idle_back_{-1};
    std::uint64_t next_{};
    std::uint64_t vblank_{};
    std::deque<Sample> samples_{64};
    unsigned unread_{};
    unsigned copy_latest(unsigned address,unsigned count);
    // ctrl.prx special-button callbacks: on each sample, slots whose mask meets a
    // changed bit run as cb(buttons, previous, argument) in interrupt context.
    struct SpecialCallback {unsigned mask{},entry{},gp{},argument{};};
    struct SpecialCall {unsigned entry,buttons,previous,argument,gp;};
    std::array<SpecialCallback,4> special_{};
    unsigned special_previous_{};
    std::deque<SpecialCall> special_pending_;
};
}
