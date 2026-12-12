#include "psp_controls.hpp"
#include "psp_clock.hpp"
#include <algorithm>
#include <cstdlib>

namespace pspnative {
ControllerServices::ControllerServices(Kernel& kernel,HostWindow& window):kernel_(kernel),window_(window),next_(kernel.now()) {
    kernel.bind("sceCtrl",0x1F4011E6,"sceCtrlSetSamplingMode",[this]{const auto mode=kernel_.arg(0);if(mode>1){kernel_.result(0x80000107);return;}kernel_.result(mode_);mode_=mode;});
    kernel.bind("sceCtrl",0x6A2774F3,"sceCtrlSetSamplingCycle",[this]{const auto cycle=kernel_.arg(0);if(cycle&&(cycle<5555||cycle>20000)){kernel_.result(0x80000107);return;}kernel_.result(cycle_);cycle_=cycle;next_=kernel_.now()+cycle;vblank_=vblank_index(kernel_.now());});
    kernel.bind("sceCtrl",0xA7144800,"sceCtrlSetIdleCancelThreshold",[this]{
        const auto reset=static_cast<int>(kernel_.arg(0)),back=static_cast<int>(kernel_.arg(1));
        if(reset< -1||reset>128||back< -1||back>128){kernel_.result(0x800001fe);return;}
        idle_reset_=reset;idle_back_=back;kernel_.result(0);
    });
    kernel.bind("sceCtrl",0x687660FA,"sceCtrlGetIdleCancelThreshold",[this]{
        for(const auto address:{kernel_.arg(0),kernel_.arg(1)})if(address&&((address&3)||!kernel_.memory.contains(address,4))){kernel_.result(0x80000023);return;}
        if(kernel_.arg(0))kernel_.memory.store32(kernel_.arg(0),static_cast<unsigned>(idle_reset_));
        if(kernel_.arg(1))kernel_.memory.store32(kernel_.arg(1),static_cast<unsigned>(idle_back_));kernel_.result(0);
    });
    kernel.bind("sceCtrl",0x1F803938,"sceCtrlReadBufferPositive",[this]{
        const auto address=kernel_.arg(0),count=kernel_.arg(1);
        if(!count||count>64||!kernel_.memory.contains(address,count*16)){kernel_.result(0x80000107);return;}
        kernel_.wait_device([this,address,count]()->std::optional<unsigned>{
            if(samples_.empty())return {};
            const auto available=static_cast<unsigned>(std::min<std::size_t>(count,samples_.size()));
            while(samples_.size()>available)samples_.pop_front();
            for(unsigned i=0;i<available;++i){const auto sample=samples_.front();samples_.pop_front();kernel_.memory.zero(address+i*16,16);kernel_.memory.store32(address+i*16,sample.timestamp);kernel_.memory.store32(address+i*16+4,sample.state.buttons);kernel_.memory.store8(address+i*16+8,sample.state.x);kernel_.memory.store8(address+i*16+9,sample.state.y);if(sample.state.buttons||sample.state.x!=128||sample.state.y!=128)++active_samples;if(sample.state.buttons)++button_samples;}
            reads+=available;return available;
        });
    });
}
void ControllerServices::pump() {
    const auto now=kernel_.now();
    if(!(cycle_?now>=next_:vblank_index(now)>vblank_))return;
    auto state=window_.controls();if(!mode_)state.x=state.y=128;
    // shortcut: cancellation while active only; apply idleback when original PSP auto-idle/suspend is implemented.
    const auto movement=std::max(std::abs(int(state.x)-128),std::abs(int(state.y)-128));
    if(state.buttons||(idle_reset_>=0&&movement>=idle_reset_))kernel_.power_idle_tick=now;
    // Catch-up samples share the host observation; consuming its tap midway loses it on latest-sample reads.
    while(cycle_?now>=next_:vblank_index(now)>vblank_){if(samples_.size()==64)samples_.pop_front();const auto timestamp=cycle_?next_:vblank_time(++vblank_);samples_.push_back({static_cast<unsigned>(timestamp),state});if(cycle_)next_+=cycle_;}
}
}
