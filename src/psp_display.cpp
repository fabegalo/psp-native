#include "psp_display.hpp"
#include "psp_pixels.hpp"
#include "psp_clock.hpp"
#include "psprecomp/common.hpp"
#include <vector>
#include <array>

namespace pspnative {
DisplayServices::DisplayServices(Kernel& kernel,HostWindow& window):kernel_(kernel),window_(window),blank_(kernel.now()) {
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceDisplay",nid,name,std::move(function));};
    bind(0x0E20F177,"sceDisplaySetMode",[this]{if(kernel_.arg(0)||kernel_.arg(1)!=480||kernel_.arg(2)!=272){kernel_.result(0x80000107);return;}mode_set_=true;window_.show();kernel_.result(0);});
    bind(0x289D82FE,"sceDisplaySetFrameBuf",[this]{
        const auto address=kernel_.arg(0),stride=kernel_.arg(1),format=kernel_.arg(2),sync=kernel_.arg(3);
        if(sync>1||format>3||(address&&((address&15)||stride<480||stride>2048||(stride&63)||!kernel_.memory.contains(address,(271*stride+480)*(format==3?4:2))))){kernel_.result(0x80000107);return;}
        if(address)++framebuffer_sets;
        Framebuffer buffer{address,stride,format};if(sync){pending_=buffer;latched_=true;}else{framebuffer_=buffer;latched_=false;}kernel_.result(0);
    });
    auto wait=[this](bool callbacks){++vblank_waits;const auto next=vblank_index(kernel_.now())+1;kernel_.wait_device([this,next]()->std::optional<unsigned>{return vcount_>=next?std::optional<unsigned>{0}:std::optional<unsigned>{};},callbacks);};
    bind(0x984C27E7,"sceDisplayWaitVblankStart",[wait]{wait(false);});bind(0x46F186C3,"sceDisplayWaitVblankStartCB",[wait]{wait(true);});
    bind(0x9C6EAAD7,"sceDisplayGetVcount",[this]{kernel_.result(static_cast<unsigned>(vblank_index(kernel_.now())));});
    bind(0xDBA6C4C4,"sceDisplayGetFramePerSec",[this]{
        kernel_.machine.cpu().fpr[0]=pixel_clock_mhz*1000000.0f/frame_clocks;
    });
    bind(0xDEA197D4,"sceDisplayGetMode",[this]{kernel_.memory.store32(kernel_.arg(0),0);kernel_.memory.store32(kernel_.arg(1),480);kernel_.memory.store32(kernel_.arg(2),272);kernel_.result(0);});
    bind(0xEEDA2E54,"sceDisplayGetFrameBuf",[this]{const auto sync=kernel_.arg(3);if(sync>1){kernel_.result(0x80000107);return;}const auto& buffer=sync&&latched_?pending_:framebuffer_;if(kernel_.arg(0))kernel_.memory.store32(kernel_.arg(0),buffer.address);if(kernel_.arg(1))kernel_.memory.store32(kernel_.arg(1),buffer.stride);if(kernel_.arg(2))kernel_.memory.store32(kernel_.arg(2),buffer.format);kernel_.result(0);});
    auto intr=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("InterruptManager",nid,name,std::move(function));};
    intr(0xCA04A2B9,"sceKernelRegisterSubIntrHandler",[this]{
        const auto interrupt=kernel_.arg(0),sub=kernel_.arg(1),entry=kernel_.arg(2);
        if(interrupt!=30)throw psprecomp::Error("Unimplemented subinterrupt source "+psprecomp::hex32(interrupt));
        if(sub>15){kernel_.result(0x80020065);return;}if(!kernel_.machine.has_function(entry)){kernel_.machine.stop("Unprepared vblank interrupt handler");return;}
        if(handlers_.contains(sub)){kernel_.result(0x80020067);return;}
        handlers_[sub]={entry,kernel_.arg(3),kernel_.machine.cpu().gpr[28],false};kernel_.result(0);
    });
    intr(0xD61E6961,"sceKernelReleaseSubIntrHandler",[this]{if(kernel_.arg(0)!=30||!handlers_.erase(kernel_.arg(1))){kernel_.result(0x80020068);return;}kernel_.result(0);});
    intr(0xFB8E22EC,"sceKernelEnableSubIntr",[this]{auto it=handlers_.find(kernel_.arg(1));if(kernel_.arg(0)!=30||it==handlers_.end()){kernel_.result(0x80020068);return;}it->second.enabled=true;kernel_.result(0);});
    intr(0x8A389411,"sceKernelDisableSubIntr",[this]{auto it=handlers_.find(kernel_.arg(1));if(kernel_.arg(0)!=30||it==handlers_.end()){kernel_.result(0x80020068);return;}it->second.enabled=false;kernel_.result(0);});
}
void DisplayServices::present() {
    if(!mode_set_||!framebuffer_.address)return;
    CostScope scope(Cost::Present);
    std::array<std::uint8_t,480*4> row;bool nonzero=false,changed=false;
    const unsigned bytes=framebuffer_.format==3?4:2;
    for(unsigned y=0;y<272;++y){
        kernel_.memory.device_copy_out(framebuffer_.address+y*framebuffer_.stride*bytes,std::span(row).first(480*bytes));
        for(unsigned x=0;x<480;++x){
            const auto p=x*bytes;unsigned raw=unsigned(row[p])|(unsigned(row[p+1])<<8);
            if(bytes==4)raw|=(unsigned(row[p+2])<<16)|(unsigned(row[p+3])<<24);
            const auto color=rgba_from_pixel(raw,framebuffer_.format),pixel=((color&255)<<16)|(color&0xff00)|((color>>16)&255);
            auto& previous=pixels_[y*480+x];changed|=previous!=pixel;previous=pixel;if(color&0xffffff)nonzero=true;
        }
    }
    if(changed||!presentations)window_.present(pixels_);
    ++presentations;if(nonzero)++nonzero_frames;if(changed)++changed_images;
}
void DisplayServices::pump() {
    const auto time=kernel_.now();
    const auto count=vblank_index(time);
    if(count>vcount_){vcount_=count;blank_=time;if(latched_){framebuffer_=pending_;latched_=false;}for(auto& [sub,handler]:handlers_)if(handler.enabled)handler.pending=true;present();}
    for(auto& [sub,handler]:handlers_)if(handler.enabled&&handler.pending){if(kernel_.interrupt(handler.entry,sub,handler.argument,handler.gp))handler.pending=false;break;}
}
}
