#pragma once
#include "psp_kernel.hpp"
#include "host_window.hpp"
#include <array>
#include <deque>
#include <chrono>
#include <optional>
#include <vector>

namespace pspnative {
class ControllerServices {
public:
    ControllerServices(Kernel& kernel,HostWindow& window);
    void pump();
    std::uint64_t reads{},active_samples{},button_samples{};
    // Host times of a newly pressed button's first sample and of the first application read that returned it.
    // Measurement only: a runner drains it.
    struct Press {std::chrono::steady_clock::time_point sampled,read;};
    std::vector<Press> presses;
private:
    // ctrl+0x1E70 reads one of two sample buffers by the caller's k1: kernel callers (+0x144) see the
    // buttons before the intercept mask, user callers (+0x11C) the masked ones. vshbridge shifts k1 before
    // its call, so the XMB reads the kernel's. impose masks the
    // buttons from the application while its own screens read them.
    struct Sample {unsigned timestamp{};ControllerState state;unsigned raw{};};
    Kernel& kernel_;
    HostWindow& window_;
    unsigned mode_{},cycle_{};
    int idle_reset_{-1},idle_back_{-1};
    std::uint64_t next_{};
    std::uint64_t vblank_{};
    std::deque<Sample> samples_{64};
    unsigned previous_buttons_{},pending_buttons_{};std::chrono::steady_clock::time_point pending_since_{};
    unsigned unread_{};
    unsigned copy_latest(unsigned address,unsigned count,bool kernel=false,unsigned stride=16);
    // ctrl+0x29C/+0x2A0: samples report (buttons & pass) | forced. ctrl's module_start sets pass to
    // 0x3FFFF for application types 0x100, 0x110 and 0x300, else 0x3F3F9; forced starts empty.
    std::optional<unsigned> pass_;
    unsigned forced_{};
    static constexpr unsigned slider_open=0x20000000;
    bool slider_{true},slide_pressed_{};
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
