#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
#include <array>
#include <deque>
#include <optional>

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
    // ctrl+0x29C/+0x2A0: samples report (buttons & pass) | forced. ctrl's module_start sets pass to
    // 0x3FFFF for application types 0x100, 0x110 and 0x300, else 0x3F3F9; forced starts empty.
    std::optional<unsigned> pass_;
    unsigned forced_{};
    unsigned& pass();
    unsigned intercept(unsigned mask) {return !(pass()&mask)?1:(forced_&mask)?2:0;}
    // ctrl.prx special-button callbacks: on each sample, slots whose mask meets a
    // changed bit run as cb(buttons, previous, argument) in interrupt context.
    struct SpecialCallback {unsigned mask{},entry{},gp{},argument{};};
    struct SpecialCall {unsigned entry,buttons,previous,argument,gp;};
    std::array<SpecialCallback,4> special_{};
    unsigned special_previous_{};
    std::deque<SpecialCall> special_pending_;
};
}
