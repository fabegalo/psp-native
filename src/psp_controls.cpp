#include "psp_controls.hpp"
#include "psp_clock.hpp"
#include <algorithm>
#include <cstdlib>
#include "psprecomp/common.hpp"

namespace pspnative {
ControllerServices::ControllerServices(Kernel& kernel,HostWindow& window):kernel_(kernel),window_(window),next_(kernel.now()) {
    kernel.bind("sceCtrl_driver",0xDF53E160,"sceCtrlSetSpecialButtonCallback",[this]{
        const auto slot=kernel_.arg(0);
        if(slot>=special_.size()){kernel_.result(0x80000102);return;}
        special_[slot]={kernel_.arg(1),kernel_.arg(2),kernel_.machine.cpu().gpr[28],kernel_.arg(3)};
        kernel_.result(0);
    });
    // ctrl+0x1878: 1 while the buttons are masked off, 2 while forced, else 0.
    kernel.bind("sceCtrl_driver",0x1809B9FC,"sceCtrlGetButtonIntercept",[this]{kernel_.result(intercept(kernel_.arg(0)));});
    // ctrl+0x17C4: mode 0 passes the buttons, 1 masks them off, 2 forces them; other modes change
    // nothing. Returns the previous state.
    kernel.bind("sceCtrl_driver",0xF8346777,"sceCtrlSetButtonIntercept",[this]{
        const auto mask=kernel_.arg(0),mode=kernel_.arg(1),previous=intercept(mask);
        if(mode==0){pass()|=mask;forced_&=~mask;}
        else if(mode==1){pass()&=~mask;forced_&=~mask;}
        else if(mode==2){pass()|=mask;forced_|=mask;}
        kernel_.result(previous);
    });
    // ctrl+0x1AA8: one bit per external input port whose buttons join the user's (ctrl+0x1100). It
    // reads the mask only for a registered port (0xE467BEC8), which nothing here provides.
    kernel.bind("sceCtrl_driver",0x6C86AF22,"sceCtrl_driver_6C86AF22",[this]{kernel_.result(0);});
    // ctrl+0x1B60: 48-byte samples of a port. Port 0 is the console's own controls, without the
    // extended values; ports 1 and 2 answer that nothing is registered.
    for(const auto [library,nid]:{std::pair{"sceCtrl",0x5A36B1C2u},{"sceCtrl_driver",0xD4692E77u}})
        kernel.bind(library,nid,"sceCtrlPeekBufferPositive2",[this,kernel_caller=std::string(library)=="sceCtrl_driver"]{
        const auto port=kernel_.arg(0),address=kernel_.arg(1),count=kernel_.arg(2);
        if(!count||count>64){kernel_.result(0x80000104);return;}
        if(port>2){kernel_.result(0x800001fe);return;}
        if((address&3)||!kernel_.memory.contains(address,count*48)){kernel_.result(0x80000023);return;}
        kernel_.result(port?0x80000004:copy_latest(address,count,kernel_caller,48));
    });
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
    for(const auto [library,nid]:{std::pair{"sceCtrl",0x3A622550u},{"sceCtrl_driver",0x2BA616AFu}})
        kernel.bind(library,nid,"sceCtrlPeekBufferPositive",[this,kernel_caller=std::string(library)=="sceCtrl_driver"]{
            const auto address=kernel_.arg(0),count=kernel_.arg(1);
            if(!count||count>64||!kernel_.memory.contains(address,count*16)){kernel_.result(0x80000107);return;}
            kernel_.result(copy_latest(address,count,kernel_caller));
        });
    for(const auto [library,nid]:{std::pair{"sceCtrl",0x1F803938u},{"sceCtrl_driver",0xBE30CED0u}})
        kernel.bind(library,nid,"sceCtrlReadBufferPositive",[this,kernel_caller=std::string(library)=="sceCtrl_driver"]{
            const auto address=kernel_.arg(0),count=kernel_.arg(1);
            if(!count||count>64||!kernel_.memory.contains(address,count*16)){kernel_.result(0x80000107);return;}
            kernel_.wait_device([this,address,count,kernel_caller]()->std::optional<unsigned>{
                if(!unread_)return {};
                const auto available=copy_latest(address,std::min(count,unread_),kernel_caller);
                unread_=0;return available;
            });
        });
}
unsigned& ControllerServices::pass(){
    if(!pass_){const auto type=kernel_.application_type;pass_=type==0x100||type==0x110||type==0x300?0x3FFFFu:0x3F3F9u;}
    return *pass_;
}
unsigned ControllerServices::copy_latest(unsigned address,unsigned count,bool kernel,unsigned stride) {
    for(unsigned i=0;i<count;++i) {
        const auto& sample=samples_[samples_.size()-count+i];
        const auto out=address+i*stride;
        kernel_.memory.zero(out,stride);
        if(stride==48)kernel_.memory.store16(out+10,0x8080);
        kernel_.memory.store32(out,sample.timestamp);
        kernel_.memory.store32(out+4,kernel?sample.raw:sample.state.buttons);
        kernel_.memory.store8(out+8,sample.state.x);
        kernel_.memory.store8(out+9,sample.state.y);
        if(sample.state.buttons||sample.state.x!=128||sample.state.y!=128)++active_samples;
        if(sample.state.buttons)++button_samples;
        if(pending_buttons_&&!kernel&&(sample.state.buttons&pending_buttons_)){if(presses.size()<4096)presses.push_back({pending_since_,std::chrono::steady_clock::now()});pending_buttons_=0;}
    }
    reads+=count;return count;
}
void ControllerServices::pump() {
    const auto now=kernel_.now();
    if(!(cycle_?now>=next_:vblank_index(now)>vblank_))return;
    auto state=window_.controls();if(!mode_)state.x=state.y=128;
    // shortcut: cancellation while active only; apply idleback when original PSP auto-idle/suspend is implemented.
    const auto movement=std::max(std::abs(int(state.x)-128),std::abs(int(state.y)-128));
    // ctrl+0x4CC: input activity calls sceKernelPowerTick(0), restarting the power idle timers.
    if(state.buttons||(idle_reset_>=0&&movement>=idle_reset_)){if(kernel_.power_tick)kernel_.power_tick(0);kernel_.power_idle_tick=now;}
    // 6.61 ctrl+0xBD0 stores the kernel word. The callbacks at +0xCA8/+0xED8
    // compare and receive that raw input, before the user mask at +0xD3C.
    // Bit 29 is the slider of a console that has one, open at first; each press of the host's switch moves it.
    const bool slide=state.special&slider_open;state.special&=~slider_open;
    if(kernel_.profile.slider){
        if(slide&&!slide_pressed_)slider_=!slider_;
        if(slider_)state.special|=slider_open;
    }
    slide_pressed_=slide;
    const auto raw=state.buttons|state.special;
    state.buttons=(state.buttons&pass())|forced_;
    // Catch-up samples share the host observation; consuming its tap midway loses it on latest-sample reads.
    while(cycle_?now>=next_:vblank_index(now)>vblank_){samples_.pop_front();if(unread_<64)++unread_;const auto timestamp=cycle_?next_:vblank_time(++vblank_);samples_.push_back({static_cast<unsigned>(timestamp),state,raw});if(cycle_)next_+=cycle_;}
    if(const auto pressed=state.buttons&~previous_buttons_;pressed&&!pending_buttons_){pending_buttons_=pressed;pending_since_=std::chrono::steady_clock::now();}
    previous_buttons_=state.buttons;
    if(raw!=special_previous_){
        for(const auto& slot:special_)if(slot.entry&&((raw^special_previous_)&slot.mask))
            special_pending_.push_back({slot.entry,raw,special_previous_,slot.argument,slot.gp});
        special_previous_=raw;
    }
    // One handler at a time; the next sample retries while the kernel is busy.
    while(!special_pending_.empty()){
        const auto& call=special_pending_.front();
        if(!kernel_.machine.has_function(call.entry))throw psprecomp::Error("Unprepared special-button callback");
        if(!kernel_.interrupt(call.entry,call.buttons,call.previous,call.gp,call.argument))break;
        special_pending_.pop_front();
    }
}
}
