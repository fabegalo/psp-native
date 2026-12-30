#include "psp_display.hpp"
#include "psp_pixels.hpp"
#include "psp_clock.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <cstring>
#include <type_traits>
#include <vector>
#include <array>

namespace pspnative {
DisplayServices::DisplayServices(Kernel& kernel,HostWindow& window):kernel_(kernel),window_(window),blank_(kernel.now()) {
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceDisplay",nid,name,std::move(function));};
    bind(0x0E20F177,"sceDisplaySetMode",[this]{if(kernel_.arg(0)||kernel_.arg(1)!=480||kernel_.arg(2)!=272){kernel_.result(0x80000107);return;}mode_set_=true;window_.show();kernel_.result(0);});
    // display_01g+0x1E08: sceDisplaySetFrameBuf is the internal setter (+0x1814) on level 2.
    bind(0x289D82FE,"sceDisplaySetFrameBuf",[this]{kernel_.result(set_level(2,kernel_.arg(0),kernel_.arg(1),kernel_.arg(2),kernel_.arg(3)));});
    kernel.bind("sceDisplay_driver",0x3E17FE8D,"sceDisplaySetFrameBufferInternal",[this]{
        kernel_.result(set_level(kernel_.arg(0),kernel_.arg(1),kernel_.arg(2),kernel_.arg(3),kernel_.arg(4)));
    });
    // display_01g+0x1D34/+0x1D4C/+0x1D64/+0x1D70 (TV-out controls of later models) return 0x80000004 on the PSP-1000 and the PSP Street.
    // display_02g does so for the first two, for 7DF044BA while the LCD is the output, and passes D94EB277 to its encoder.
    for(const auto nid:{0x9B18DDDDu,0xF455917Fu,0xD94EB277u,0x7DF044BAu})
        if(nid==0x7DF044BAu||(nid==0xD94EB277u?!kernel.profile.video_out:!kernel.profile.panel_modes))
            kernel.bind("sceDisplay_driver",nid,"sceDisplay_driver_unsupported",[this]{kernel_.result(0x80000004);});
    if(kernel.profile.video_out)bind_video_encoder();
    // display_03g+0x1A40 and +0x2894 keep the LCD's colour space (0 normal, 1 wide; 2, which a game cannot choose,
    // becomes 0 there) and its adaptive backlight, return the previous one and let the vblank handler program the
    // panel. Both change how the panel shows the image, not the image, so the host only keeps them.
    if(kernel.profile.panel_modes){
        kernel.bind("sceDisplay_driver",0x9B18DDDD,"sceDisplay_driver_9B18DDDD",[this]{
            const bool game=kernel_.application_type==0x200||kernel_.application_type==0x300;
            const auto old=color_space_;color_space_=std::int8_t(game&&kernel_.arg(0)==2?0:kernel_.arg(0));
            kernel_.result(unsigned(int(old)));
        });
        kernel.bind("sceDisplay_driver",0xF455917F,"sceDisplay_driver_F455917F",[this]{
            const auto old=adaptive_backlight_;adaptive_backlight_=std::int8_t(kernel_.arg(0));kernel_.result(unsigned(int(old)));
        });
    }
    auto wait=[this](bool callbacks){++vblank_waits;const auto next=vblank_index(kernel_.now())+1;kernel_.wait_device([this,next]()->std::optional<unsigned>{return vcount_>=next?std::optional<unsigned>{0}:std::optional<unsigned>{};},callbacks);};
    bind(0x984C27E7,"sceDisplayWaitVblankStart",[wait]{wait(false);});bind(0x46F186C3,"sceDisplayWaitVblankStartCB",[wait]{wait(true);});
    // display_01g+0x2554: the line of the 286-line frame counted from vblank start; +0x2798 reports vblank for
    // lines below 14, and +0x2A74 (sceDisplayWaitVblank, its CB variant) returns 1 at once inside vblank,
    // otherwise waits for the next vblank start like sceDisplayWaitVblankStart.
    auto hcount=[this]{return static_cast<unsigned>(kernel_.now()*pixel_clock_mhz%frame_clocks/(frame_clocks/286));};
    bind(0x773DD3A3,"sceDisplayGetCurrentHcount",[this,hcount]{kernel_.result(hcount());});
    bind(0x4D4E10EC,"sceDisplayIsVblank",[this,hcount]{kernel_.result(hcount()<14?1:0);});
    auto wait_vblank=[this,hcount,wait](bool callbacks){if(hcount()<14)kernel_.result(1);else wait(callbacks);};
    bind(0x36CDFADE,"sceDisplayWaitVblank",[wait_vblank]{wait_vblank(false);});
    bind(0x8EB9EC49,"sceDisplayWaitVblankCB",[wait_vblank]{wait_vblank(true);});
    bind(0x9C6EAAD7,"sceDisplayGetVcount",[this]{kernel_.result(static_cast<unsigned>(vblank_index(kernel_.now())));});
    bind(0xDBA6C4C4,"sceDisplayGetFramePerSec",[this]{
        kernel_.machine.cpu().fpr[0]=pixel_clock_mhz*1000000.0f/frame_clocks;
    });
    bind(0xDEA197D4,"sceDisplayGetMode",[this]{  // display+0x1704: every output is optional
        constexpr unsigned values[]{0,480,272};
        for(unsigned i=0;i<3;++i)if(kernel_.arg(i)&0x80000000){kernel_.result(0x80000023);return;}
        for(unsigned i=0;i<3;++i)if(kernel_.arg(i))kernel_.memory.store32(kernel_.arg(i),values[i]);
        kernel_.result(0);
    });
    bind(0xEEDA2E54,"sceDisplayGetFrameBuf",[this]{const auto sync=kernel_.arg(3);if(sync>1){kernel_.result(0x80000107);return;}const auto& level=levels_[2];const auto& buffer=sync&&level.latched?level.pending:level.shown;if(kernel_.arg(0))kernel_.memory.store32(kernel_.arg(0),buffer.address);if(kernel_.arg(1))kernel_.memory.store32(kernel_.arg(1),buffer.stride);if(kernel_.arg(2))kernel_.memory.store32(kernel_.arg(2),buffer.format);kernel_.result(0);});
    // 6.61 display driver export (display_01g+0x1DE0) returning the state word that
    // only its SM1 debugger path (sceKernelSm1ReferOperations) sets; zero on retail units.
    kernel.bind("sceDisplay_driver",0x996881D2,"sceDisplay_driver_996881D2",[this]{kernel_.result(0);});
    // display_01g+0x1CE8/+0x1D04 request the LCD on or off (bytes +0x66/+0x67, which its vblank handler
    // applies through GPIO, DMAC+ and the backlight PWM) and return the previous request. Its
    // module_start leaves the LCD on.
    // display+0x1D7C stores the hold mode (user callers 0 or 1) and returns 0; nothing in display reads it back.
    for(const auto [library,nid]:{std::pair{"sceDisplay_driver",0x3552AB11u},{"sceDisplay",0x7ED59BC4u}})
        kernel.bind(library,nid,"sceDisplaySetHoldMode",[this,user=std::string(library)=="sceDisplay"]{
            hold_mode_=user?(kernel_.arg(0)?1u:0u):kernel_.arg(0);kernel_.result(0);
        });
    kernel.bind("sceDisplay_driver",0x117C3E2C,"sceDisplay_driver_117C3E2C",[this]{kernel_.result(lcd_on_?1:0);lcd_on_=true;});
    kernel.bind("sceDisplay_driver",0x33B620AF,"sceDisplay_driver_33B620AF",[this]{kernel_.result(lcd_on_?1:0);lcd_on_=false;});
    // Backlight affects the LCD, not the framebuffer; the host keeps only the state.
    auto set_brightness=[this](unsigned level,unsigned mode){
        if(level>100)return 0x800001ffu;
        if(mode>1)return 0x80000107u;
        brightness_=level;return 0u;
    };
    kernel.bind("sceDisplay_driver",0x60112E07,"sceDisplaySetBrightness",[this,set_brightness]{kernel_.result(set_brightness(kernel_.arg(0),kernel_.arg(1)));});
    kernel.bind("sceDisplay_driver",0xE55F0D50,"sceDisplaySetBacklightSel",[this,set_brightness]{
        const auto level=kernel_.arg(0);
        if(level>100){kernel_.result(0x800001ff);return;}
        // display_01g indexes its 5-entry table without a tighter bound.
        if(level>4)throw psprecomp::Error("Backlight selection beyond the display table");
        static constexpr unsigned table[]={0,24,40,72,100};
        backlight_sel_=level;kernel_.result(set_brightness(table[level],kernel_.arg(1)));
    });
    auto pair_out=[this](unsigned value){
        const auto first=kernel_.arg(0),second=kernel_.arg(1);
        if((first&&!kernel_.memory.contains(first,4))||(second&&!kernel_.memory.contains(second,4))){kernel_.result(0x80000023);return;}
        if(first)kernel_.memory.store32(first,value);
        if(second)kernel_.memory.store32(second,0);
        kernel_.result(0);
    };
    bind(0x31C4BAA8,"sceDisplayGetBrightness",[this,pair_out]{pair_out(brightness_);});
    kernel.bind("sceDisplay_driver",0x96CFAC38,"sceDisplayGetBacklightSel",[this,pair_out]{pair_out(backlight_sel_);});
    auto intr=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("InterruptManager",nid,name,std::move(function));};
    intr(0xCA04A2B9,"sceKernelRegisterSubIntrHandler",[this]{
        const auto interrupt=kernel_.arg(0),sub=kernel_.arg(1),entry=kernel_.arg(2);
        if(interrupt!=30)throw psprecomp::Error("Unimplemented subinterrupt source "+psprecomp::hex32(interrupt));
        // display_01g+0x3AC0 registers VBLANK with 32 subinterrupts.
        if(sub>31){kernel_.result(0x80020065);return;}if(!kernel_.machine.has_function(entry)){kernel_.machine.stop("Unprepared vblank interrupt handler");return;}
        if(handlers_.contains(sub)){kernel_.result(0x80020067);return;}
        handlers_[sub]={entry,kernel_.arg(3),kernel_.machine.cpu().gpr[28],false};kernel_.result(0);
    });
    intr(0xD61E6961,"sceKernelReleaseSubIntrHandler",[this]{if(kernel_.arg(0)!=30||!handlers_.erase(kernel_.arg(1))){kernel_.result(0x80020068);return;}kernel_.result(0);});
    intr(0xFB8E22EC,"sceKernelEnableSubIntr",[this]{auto it=handlers_.find(kernel_.arg(1));if(kernel_.arg(0)!=30||it==handlers_.end()){kernel_.result(0x80020068);return;}it->second.enabled=true;kernel_.result(0);});
    intr(0x8A389411,"sceKernelDisableSubIntr",[this]{auto it=handlers_.find(kernel_.arg(1));if(kernel_.arg(0)!=30||it==handlers_.end()){kernel_.result(0x80020068);return;}it->second.enabled=false;kernel_.result(0);});
}
void DisplayServices::bind_video_encoder(){
    // Without a cable (state+12 is -1) each setter keeps its value and returns the previous one.
    auto swap=[this](unsigned& value){const auto old=value;value=kernel_.arg(0);kernel_.result(old);};
    auto bind=[&](const char* library,unsigned nid,const char* name,std::function<void()> f){kernel_.bind(library,nid,name,std::move(f));};
    for(const auto [library,nid]:{std::pair{"sceDve_driver",0x48005974u},{"sceDisplay_driver",0xD94EB277u}})
        bind(library,nid,"sceDve_driver_48005974",[this,swap]{
            if(kernel_.arg(0)>=3||kernel_.arg(0)==1)kernel_.result(0x80000107);else swap(encoder_.output);
        });
    bind("sceDve_driver",0x5BD3C1A1,"sceDve_driver_5BD3C1A1",[this,swap]{if(kernel_.arg(0)>=2)kernel_.result(0x80000107);else swap(encoder_.interlace);});
    bind("sceDve_driver",0xED631526,"sceDve_driver_ED631526",[this,swap]{if(kernel_.arg(0)>=2)kernel_.result(0x80000107);else swap(encoder_.hold);});
    // Any value but 0 needs a component cable.
    bind("sceDve_driver",0x77832653,"sceDve_driver_77832653",[this,swap]{if(kernel_.arg(0))kernel_.result(0x80000107);else swap(encoder_.position);});
    // Three picture settings, below 4, 16 and 256; a negative first one, or both others, keeps the old value.
    bind("sceDve_driver",0x253B69B6,"sceDve_driver_253B69B6",[this]{
        const int first=int(kernel_.arg(0)),second=int(kernel_.arg(1)),third=int(kernel_.arg(2));
        if(first>=4||second>=16||third>=256||(second<0)!=(third<0)){kernel_.result(0x800001fe);return;}
        if(first>=0)encoder_.picture[0]=unsigned(first);
        if(second>=0){encoder_.picture[1]=unsigned(second);encoder_.picture[2]=unsigned(third);}
        kernel_.result(0);
    });
}
unsigned DisplayServices::set_level(unsigned level,unsigned address,unsigned stride,unsigned format,unsigned sync) {
    if(level>=levels_.size())return 0x80000102;
    if(sync>1)return 0x80000107;
    if(address&&((address&15)||!kernel_.memory.contains(address,480*2)))return 0x80000103;
    if((stride&63)||(address&&!stride))return 0x80000104;
    if(format>3)return 0x80000108;
    // Scanout is only implemented for mapped forward rows. A narrow stride overlaps rows.
    if(address&&!kernel_.memory.contains(address,(271ull*stride+480)*(format==3?4:2)))return 0x80000103;
    auto& record=levels_[level];
    // Hardware display/setframebuf: once a layout is established only the address can
    // change immediately. A VSYNC request changes the reported layout before the address.
    if(!sync&&level==2&&record.configured&&(record.shown.stride!=stride||record.shown.format!=format))return 0x80000107;
    if(address)++framebuffer_sets;
    if(address&&level==2&&flips.size()<4096)flips.push_back(std::chrono::steady_clock::now());
    record.configured=true;
    const Framebuffer buffer{address,stride,format};
    if(sync){
        record.pending=buffer;record.latched=true;
        record.shown.stride=stride;record.shown.format=format;
    }else{record.shown=buffer;record.latched=false;}
    return 0;
}
const DisplayServices::Framebuffer& DisplayServices::visible() const {
    for(const auto& record:levels_)if(record.shown.address)return record.shown;
    return levels_[2].shown;
}
std::string DisplayServices::summary() const {
    std::string out=std::string(lcd_on_?"lcd=on":"lcd=off")+" framebuffer="+psprecomp::hex32(visible().address)+" vcount="+std::to_string(vcount_);
    for(const auto& [sub,handler]:handlers_)
        out+=" vblank["+std::to_string(sub)+"]="+psprecomp::hex32(handler.entry)+(handler.enabled?" enabled":" disabled")+(handler.pending?" pending":"");
    return out;
}
void DisplayServices::present() {
    if(!mode_set_)return;
    const auto& frame=visible();
    if(!lcd_on_||!frame.address){
        // With every level disabled the LCD must not retain the last game's pixels.
        if(has_color_){
            std::fill(pixels_.begin(),pixels_.end(),0u);window_.present(pixels_);++changed_images;
            has_color_=false;
        }else if(!presentations)window_.present(pixels_);
        ++presentations;return;
    }
    CostScope scope(Cost::Present);
    std::array<std::uint8_t,480*4> row;unsigned colors=0,changes=0;
    const unsigned bytes=frame.format==3?4:2;
    // One loop per format, so the compiler vectorizes the conversion.
    const auto convert=[&]<unsigned Format>(std::integral_constant<unsigned,Format>,unsigned* previous){
        using Word=std::conditional_t<Format==3,std::uint32_t,std::uint16_t>;
        std::array<Word,480> words;std::memcpy(words.data(),row.data(),sizeof words);
        for(unsigned x=0;x<480;++x){
            const unsigned color=rgba_from_pixel(words[x],Format),pixel=((color&255)<<16)|(color&0xff00)|((color>>16)&255);
            changes|=previous[x]^pixel;colors|=pixel;previous[x]=pixel;
        }
    };
    for(unsigned y=0;y<272;++y){
        kernel_.memory.device_copy_out(frame.address+y*frame.stride*bytes,std::span(row).first(480*bytes));
        auto* const previous=pixels_.data()+y*480;
        switch(frame.format){
        case 0:convert(std::integral_constant<unsigned,0>{},previous);break;case 1:convert(std::integral_constant<unsigned,1>{},previous);break;
        case 2:convert(std::integral_constant<unsigned,2>{},previous);break;default:convert(std::integral_constant<unsigned,3>{},previous);break;
        }
    }
    has_color_=colors!=0;
    if(changes||!presentations)window_.present(pixels_);
    ++presentations;if(has_color_)++nonzero_frames;if(changes)++changed_images;
}
void DisplayServices::pump() {
    const auto time=kernel_.now();
    const auto count=vblank_index(time);
    if(count>vcount_){vcount_=count;blank_=time;for(auto& record:levels_)if(record.latched){record.shown=record.pending;record.latched=false;}for(auto& [sub,handler]:handlers_)if(handler.enabled)handler.pending=true;present();}
    for(auto& [sub,handler]:handlers_)if(handler.enabled&&handler.pending){if(kernel_.interrupt(handler.entry,sub,handler.argument,handler.gp))handler.pending=false;break;}
}
}
