#include "fixture_elf.hpp"
#include "psp_controls.hpp"
#include "psp_display.hpp"
#include "psp_devices.hpp"
#include <chrono>
#include <cstdlib>
#ifndef _WIN32
static void _putenv_s(const char* name,const char* value){setenv(name,value,1);}
#endif
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <utility>

void require(bool value,const std::source_location where=std::source_location::current()) {
    if(!value)throw std::runtime_error("Controller service regression at line "+std::to_string(where.line()));
}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
int main() {
    const auto root=std::filesystem::temp_directory_path()/("psp-controls-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto file=root/"input.txt";
    const auto* previous=std::getenv("PSP_NATIVE_INPUT_FILE");const std::string saved=previous?previous:"";
    auto cleanup=[&]{_putenv_s("PSP_NATIVE_INPUT_FILE",saved.c_str());std::filesystem::remove(file);std::filesystem::remove(root);};
    try {
        {
            constexpr unsigned right_thumb=0x0080; // XINPUT_GAMEPAD_RIGHT_THUMB
            pspnative::XInputHome home;
            pspnative::ControllerState sample;
            sample.buttons=0x4000;
            require(!home.sample(0x0040,sample)&&sample.special==0); // left thumb
            require(home.sample(right_thumb,sample)&&sample.special==0x10000&&sample.buttons==0x4000);
            sample={};
            require(!home.sample(right_thumb,sample)&&sample.special==0x10000);
            home.reset(); // loss of focus or disconnection while held
            sample={};
            require(!home.sample(right_thumb,sample)&&sample.special==0);
            require(!home.sample(0,sample)&&home.sample(right_thumb,sample));
            sample.special=0x10000;
            require(!home.sample(0,sample)&&sample.special==0x10000); // keyboard HOME remains pressed
        }
        // The window repaint clears only the bars: they and the image tile the client area exactly,
        // so no black is ever painted under the image (it flashed through the desktop compositor).
        for(const auto [width,height]:{std::pair{960,544},{480,272},{1920,1080},{800,800},{1001,333},{1,1},{0,0},{3000,200}}){
            const auto image=pspnative::letterbox(width,height);
            require(image.left>=0&&image.top>=0&&image.right<=width&&image.bottom<=height);
            require((image.right-image.left)*272/480==image.bottom-image.top);
            long long area=(long long)(image.right-image.left)*(image.bottom-image.top);
            for(const auto& bar:pspnative::letterbox_bars(width,height)){
                require(bar.left<=bar.right&&bar.top<=bar.bottom);
                area+=(long long)(bar.right-bar.left)*(bar.bottom-bar.top);
                require(bar.right<=image.left||bar.left>=image.right||bar.bottom<=image.top||bar.top>=image.bottom);
            }
            require(area==(long long)width*height);
        }
        require(pspnative::letterbox(960,544).left==0&&pspnative::letterbox(960,544).right==960);
        std::filesystem::create_directory(root);_putenv_s("PSP_NATIVE_INPUT_FILE",file.string().c_str());
        {
            // A PSP-3000's LCD has two settings that the driver keeps, returning the previous one.
            psprecomp::Runtime runtime(pspnative::psp_3000.ram_size,pspnative::psp_3000.edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,pspnative::psp_3000);kernel.boot(0x08804000,"display");
            pspnative::HostWindow window(pspnative::psp_3000.title);pspnative::DisplayServices display(kernel,window);
            auto call=[&](unsigned nid,unsigned value){
                auto& cpu=runtime.cpu();cpu.gpr[4]=value;
                runtime.invoke_import("sceDisplay_driver",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
            };
            kernel.application_type=0x100;
            require(call(0x9B18DDDD,2)==0&&call(0x9B18DDDD,1)==2&&call(0xF455917F,1)==0&&call(0xF455917F,0)==1);
            kernel.application_type=0x200;  // a game cannot leave the colour space to the panel
            require(call(0x9B18DDDD,2)==1&&call(0x9B18DDDD,0)==0&&call(0x7DF044BA,0)==0x80000004&&call(0xD94EB277,2)==0);
        }
        {
            // The PSP Go's screen slides over its buttons: a kernel caller reads the switch, a game does not, and the
            // host's key moves it once per press.
            std::filesystem::create_directory(root);_putenv_s("PSP_NATIVE_INPUT_FILE",file.string().c_str());
            const auto& go=pspnative::psp_go;psprecomp::Runtime runtime(go.ram_size,go.edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,go);kernel.boot(0x08804000,"slide");
            pspnative::HostWindow window(go.title);pspnative::ControllerServices controls(kernel,window);
            const auto output=kernel.allocate(64);
            auto buttons=[&](const char* library,unsigned nid){auto& cpu=runtime.cpu();cpu.gpr[4]=output;cpu.gpr[5]=1;
                runtime.invoke_import(library,nid,cpu);require(!runtime.stopped()&&cpu.gpr[2]==1);return runtime.memory().load32(output+4);};
            unsigned sequence=0;
            auto press=[&](unsigned value){
                {std::ofstream stream(file);stream<<++sequence<<' '<<value<<" 128 128 1000\n";require(bool(stream));}
                std::this_thread::sleep_for(std::chrono::milliseconds(60));window.pump();controls.pump();
            };
            constexpr unsigned open=0x20000000;
            for(const auto [value,state]:{std::pair{8u,open},{open,0u},{open|8u,0u},{8u,0u},{open,open}}){
                press(value);const auto kernel_view=buttons("sceCtrl_driver",0xBE30CED0);
                require((kernel_view&open)==state&&(kernel_view&8)==(value&8));
                press(value);require((buttons("sceCtrl",0x1F803938)&~8u)==0);
            }
            std::filesystem::remove(file);
        }
        {
            // A PSP-2000's display driver has a video encoder: without a cable it keeps what the firmware sets.
            psprecomp::Runtime runtime(pspnative::psp_2000.ram_size,pspnative::psp_2000.edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,pspnative::psp_2000);kernel.boot(0x08804000,"display");
            pspnative::HostWindow window(pspnative::psp_2000.title);pspnative::DisplayServices display(kernel,window);
            auto call=[&](const char* library,unsigned nid,unsigned a=0,unsigned b=0,unsigned c=0){
                auto& cpu=runtime.cpu();cpu.gpr[4]=a;cpu.gpr[5]=b;cpu.gpr[6]=c;
                runtime.invoke_import(library,nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
            };
            for(const auto nid:{0x9B18DDDDu,0xF455917Fu,0x7DF044BAu})require(call("sceDisplay_driver",nid)==0x80000004);
            require(call("sceDisplay_driver",0xD94EB277,1)==0x80000107&&call("sceDisplay_driver",0xD94EB277,2)==0);
            require(call("sceDve_driver",0x48005974,0)==2&&call("sceDve_driver",0x48005974,3)==0x80000107);
            require(call("sceDve_driver",0xED631526,1)==0&&call("sceDve_driver",0xED631526,2)==0x80000107&&call("sceDve_driver",0xED631526,0)==1);
            require(call("sceDve_driver",0x77832653,0)==15&&call("sceDve_driver",0x77832653,0)==0&&call("sceDve_driver",0x77832653,1)==0x80000107);
            constexpr unsigned keep=UINT32_MAX;
            require(call("sceDve_driver",0x253B69B6,3,15,255)==0&&call("sceDve_driver",0x253B69B6,keep,keep,keep)==0);
            for(const auto& bad:{std::array{4u,0u,0u},{0u,16u,0u},{0u,0u,256u},{0u,keep,0u},{0u,0u,keep}})
                require(call("sceDve_driver",0x253B69B6,bad[0],bad[1],bad[2])==0x800001fe);
        }
        {
            // A PSP Street's display driver has no encoder and no panel settings: it refuses all four controls.
            psprecomp::Runtime runtime(pspnative::psp_street.ram_size,pspnative::psp_street.edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,pspnative::psp_street);kernel.boot(0x08804000,"display");
            pspnative::HostWindow window(pspnative::psp_street.title);pspnative::DisplayServices display(kernel,window);
            for(const auto nid:{0x9B18DDDDu,0xF455917Fu,0x7DF044BAu,0xD94EB277u}){
                runtime.cpu().gpr[4]=2;runtime.invoke_import("sceDisplay_driver",nid,runtime.cpu());
                require(!runtime.stopped()&&runtime.cpu().gpr[2]==0x80000004);
            }
        }
        {
            psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"controls");
            pspnative::HostWindow window;pspnative::ControllerServices controls(kernel,window);pspnative::DeviceServices devices(kernel,false);
            pspnative::DisplayServices display(kernel,window);
            runtime.invoke_import("sceDisplay",0xDBA6C4C4,runtime.cpu());
            {   // sceDisplayGetMode: every output is optional and a kernel address is refused.
                auto& cpu=runtime.cpu();auto& ram=runtime.memory();constexpr unsigned at=0x08900000;const auto saved=cpu.gpr;
                auto mode=[&](unsigned a,unsigned b,unsigned c){cpu.gpr[4]=a;cpu.gpr[5]=b;cpu.gpr[6]=c;runtime.invoke_import("sceDisplay",0xDEA197D4,cpu);require(!runtime.stopped());return cpu.gpr[2];};
                ram.store32(at,1);require(mode(0,0,0)==0&&mode(at,at+4,at+8)==0&&ram.load32(at)==0&&ram.load32(at+4)==480&&ram.load32(at+8)==272);
                require(mode(at,0x88900000,0)==0x80000023);cpu.gpr=saved;
            }
            require(runtime.cpu().fpr[0]==59.9400599f);
            {   // Hcount counts the frame's 286 lines from vblank start; lines 0-13 are vblank, where
                // sceDisplayWaitVblank returns 1 without waiting. Each query waits for a line range with margin.
                auto display_call=[&](unsigned nid){runtime.invoke_import("sceDisplay",nid,runtime.cpu());require(!runtime.stopped());return runtime.cpu().gpr[2];};
                auto line=[&](unsigned low,unsigned high){
                    const auto start=std::chrono::steady_clock::now();unsigned value;
                    while((value=display_call(0x773DD3A3))<low||value>high)require(value<286&&std::chrono::steady_clock::now()-start<std::chrono::seconds(1));
                };
                line(0,4);require(display_call(0x4D4E10EC)==1&&display_call(0x36CDFADE)==1);
                line(100,200);require(display_call(0x4D4E10EC)==0);
            }
            // The LCD starts on; each display_01g request returns the previous one.
            for(const auto [nid,previous]:{std::pair{0x33B620AFu,1u},{0x33B620AFu,0u},{0x117C3E2Cu,0u},{0x117C3E2Cu,1u}}){
                runtime.invoke_import("sceDisplay_driver",nid,runtime.cpu());require(runtime.cpu().gpr[2]==previous);
            }
            require(display.summary().starts_with("lcd=on"));
            // Framebuffer levels: the application's sceDisplaySetFrameBuf is level 2; impose's level 0 shows above
            // it until cleared; a fifth level and the PSP-1000's missing TV-out controls are errors.
            auto set_level=[&](unsigned level,unsigned address,unsigned sync){auto& cpu=runtime.cpu();
                cpu.gpr[4]=level;cpu.gpr[5]=address;cpu.gpr[6]=512;cpu.gpr[7]=3;cpu.gpr[8]=sync;
                runtime.invoke_import("sceDisplay_driver",0x3E17FE8D,cpu);require(!runtime.stopped());return cpu.gpr[2];};
            {auto& cpu=runtime.cpu();cpu.gpr[4]=0x04000000;cpu.gpr[5]=512;cpu.gpr[6]=3;cpu.gpr[7]=0;
                runtime.invoke_import("sceDisplay",0x289D82FE,cpu);require(cpu.gpr[2]==0);}
            require(display.summary().find("framebuffer=0x04000000")!=std::string::npos);
            require(set_level(0,0x04088000,0)==0&&display.summary().find("framebuffer=0x04088000")!=std::string::npos);
            require(set_level(0,0,0)==0&&display.summary().find("framebuffer=0x04000000")!=std::string::npos);
            require(set_level(4,0,0)==0x80000102);
            // PSP hardware (pspautotests display/setframebuf): only the address waits for vblank.
            const auto query=kernel.allocate(12);
            auto set_buffer=[&](unsigned address,unsigned stride,unsigned format,unsigned sync){
                auto& cpu=runtime.cpu();cpu.gpr[4]=address;cpu.gpr[5]=stride;cpu.gpr[6]=format;cpu.gpr[7]=sync;
                runtime.invoke_import("sceDisplay",0x289D82FE,cpu);require(!runtime.stopped());return cpu.gpr[2];
            };
            auto check_buffer=[&](unsigned sync,unsigned address,unsigned stride,unsigned format){
                auto& cpu=runtime.cpu();cpu.gpr[4]=query;cpu.gpr[5]=query+4;cpu.gpr[6]=query+8;cpu.gpr[7]=sync;
                runtime.invoke_import("sceDisplay",0xEEDA2E54,cpu);require(!runtime.stopped()&&cpu.gpr[2]==0);
                require(runtime.memory().load32(query)==address&&runtime.memory().load32(query+4)==stride&&runtime.memory().load32(query+8)==format);
            };
            require(set_buffer(0x04088000,256,1,1)==0);
            check_buffer(0,0x04000000,256,1);check_buffer(1,0x04088000,256,1);
            require(set_buffer(0x04000000,512,1,0)==0x80000107);
            require(set_buffer(0x04000000,256,3,0)==0x80000107);
            require(set_buffer(0x04000004,512,3,1)==0x80000103);
            require(set_buffer(0x00100000,512,3,1)==0x80000103);
            require(set_buffer(0x04000000,0x40000200,3,1)==0x80000103); // cannot wrap to a mapped 512-wide span
            require(set_buffer(0x04000000,480,3,1)==0x80000104);
            require(set_buffer(0x04000000,0,3,1)==0x80000104);
            require(set_buffer(0x04000000,512,4,1)==0x80000108);
            check_buffer(0,0x04000000,256,1);check_buffer(1,0x04088000,256,1);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));display.pump();
            check_buffer(0,0x04088000,256,1);
            // Before display_01g is started nothing reaches the window; once it is (a boot module in mode 0) the
            // application's framebuffer is presented without sceDisplaySetMode, as a game's opening movie expects.
            require(display.presentations==0);
            display.boot_mode();std::this_thread::sleep_for(std::chrono::milliseconds(25));display.pump();
            require(display.presentations==1);
            require(set_buffer(0,256,1,0)==0&&set_buffer(0x04000000,256,3,0)==0x80000107);
            check_buffer(0,0,256,1);
            require(set_buffer(0x44000000,256,1,0)==0);check_buffer(1,0x44000000,256,1);
            runtime.invoke_import("sceDisplay_driver",0x9B18DDDD,runtime.cpu());require(runtime.cpu().gpr[2]==0x80000004);
            // sceDisplaySetHoldMode only records the mode.
            for(const char* library:{"sceDisplay_driver","sceDisplay"}){
                runtime.cpu().gpr[4]=2;runtime.invoke_import(library,std::string(library)=="sceDisplay"?0x7ED59BC4u:0x3552AB11u,runtime.cpu());
                require(!runtime.stopped()&&runtime.cpu().gpr[2]==0);
            }
            auto call=[&](unsigned nid,unsigned a=0,unsigned b=0){auto& cpu=runtime.cpu();cpu.gpr[4]=a;cpu.gpr[5]=b;runtime.invoke_import("sceCtrl",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
            const auto output=kernel.allocate(256);
            runtime.memory().enable_data_cache();
            runtime.memory().store32(output,42);
            runtime.invoke_import("UtilsForUser",0xB435DEC5,runtime.cpu());
            require(runtime.memory().device_load32(output)==42);
            runtime.memory().device_store32(output,43);require(runtime.memory().load32(output)==43);
            require(call(0x687660FA,output,output+4)==0&&runtime.memory().load32(output)==UINT32_MAX&&runtime.memory().load32(output+4)==UINT32_MAX);
            require(call(0xA7144800,96,32)==0&&call(0xA7144800,129,0)==0x800001fe);
            require(call(0x687660FA,output,output+4)==0&&runtime.memory().load32(output)==96&&runtime.memory().load32(output+4)==32);
            require(call(0x687660FA,output+1,0)==0x80000023&&call(0x687660FA,0,0)==0);
            require(call(0x1F4011E6,1)==0);
            unsigned sequence=0;
            auto sample=[&](unsigned buttons,unsigned x){
                {std::ofstream stream(file);stream<<++sequence<<' '<<buttons<<' '<<x<<" 128 1000\n";require(bool(stream));}
                std::this_thread::sleep_for(std::chrono::milliseconds(60));window.pump();controls.pump();
            };
            sample(0,208);require(kernel.power_idle_tick==0);
            sample(0,228);require(kernel.power_idle_tick>0);
            kernel.power_idle_tick=0;require(call(0xA7144800,UINT32_MAX,UINT32_MAX)==0);sample(0,0);require(kernel.power_idle_tick==0);
            sample(8,128);require(kernel.power_idle_tick>0);
            require(call(0x3A622550,output,65)==0x80000107);
            require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==8);
            const auto stamp=runtime.memory().load32(output);
            require(call(0x1F803938,output,1)==1&&runtime.memory().load32(output)==stamp);
            // The port reader: the console's controls in 48-byte samples, and no external port.
            auto port=[&](unsigned index,unsigned count){runtime.cpu().gpr[6]=count;return call(0x5A36B1C2,index,output);};
            for(unsigned at=0;at<96;at+=4)runtime.memory().store32(output+at,0xAAAAAAAA);
            require(port(0,1)==1&&runtime.memory().load32(output)==stamp&&runtime.memory().load32(output+4)==8);
            require(runtime.memory().load32(output+8)==0x80808080&&runtime.memory().load32(output+44)==0&&runtime.memory().load32(output+48)==0xAAAAAAAA);
            require(port(1,1)==0x80000004&&port(3,1)==0x800001fe&&port(0,0)==0x80000104&&port(0,65)==0x80000104);
            require((runtime.cpu().gpr[4]=1,runtime.invoke_import("sceCtrl_driver",0x6C86AF22,runtime.cpu()),runtime.cpu().gpr[2]==0));
            require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output)==stamp);
            kernel.power_idle_tick=0;require(call(0xA7144800,0,128)==0);sample(0,128);require(kernel.power_idle_tick>0);
            kernel.power_idle_tick=0;runtime.cpu().gpr[4]=0;runtime.invoke_import("sceSuspendForUser",0x090CCB3F,runtime.cpu());require(kernel.power_idle_tick>0);
            // ctrl's intercept masks: without an application type unused bits stay masked; an
            // intercepted button is not reported but still restarts the idle timers.
            auto intercept=[&](unsigned mask,unsigned mode){runtime.cpu().gpr[4]=mask;runtime.cpu().gpr[5]=mode;
                runtime.invoke_import("sceCtrl_driver",0xF8346777,runtime.cpu());return runtime.cpu().gpr[2];};
            auto state=[&](unsigned mask){runtime.cpu().gpr[4]=mask;runtime.invoke_import("sceCtrl_driver",0x1809B9FC,runtime.cpu());return runtime.cpu().gpr[2];};
            require(state(8)==0&&state(2)==1&&intercept(8,1)==0&&state(8)==1);
            kernel.power_idle_tick=0;sample(8,128);
            require(kernel.power_idle_tick>0&&call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==0);
            // A kernel caller (sceCtrl_driver, as impose) still sees the intercepted button.
            {auto& cpu=runtime.cpu();cpu.gpr[4]=output;cpu.gpr[5]=1;runtime.invoke_import("sceCtrl_driver",0x2BA616AF,cpu);
                require(cpu.gpr[2]==1&&runtime.memory().load32(output+4)==8);}
            require(intercept(8,2)==1&&state(8)==2);sample(0,128);require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==8);
            require(intercept(8,5)==2&&state(8)==2&&intercept(8,0)==2&&state(8)==0);
            sample(0,128);require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==0);
            // sysmem forwards any type to power's scePowerTick, which rejects none.
            kernel.power_idle_tick=0;runtime.cpu().gpr[4]=5;runtime.invoke_import("sceSuspendForUser",0x090CCB3F,runtime.cpu());
            require(runtime.cpu().gpr[2]==0&&kernel.power_idle_tick>0);
            // HOME belongs to the kernel input word even when START is masked from the game.
            constexpr unsigned home=0x10000,start=8,cross=0x4000;
            require(intercept(start,1)==0);
            sample(home|start,128);
            require(window.take_home()&&!window.take_home());
            require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==0);
            auto& cpu=runtime.cpu();
            cpu.gpr[4]=output;cpu.gpr[5]=1;runtime.invoke_import("sceCtrl_driver",0x2BA616AF,cpu);
            require(cpu.gpr[2]==1&&runtime.memory().load32(output+4)==(home|start));
            // The callback sees raw current/previous words. Forcing Cross for the game
            // must not generate an interrupt or leak into either callback argument.
            sample(start,128);
            constexpr unsigned callback=0x08804000;
            cpu.gpr[4]=0;cpu.gpr[5]=home|cross;cpu.gpr[6]=callback;cpu.gpr[7]=0x5678;
            runtime.invoke_import("sceCtrl_driver",0xDF53E160,cpu);require(cpu.gpr[2]==0);
            require(intercept(cross,2)==0);sample(start,128);require(!kernel.in_interrupt());
            require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==cross);
            sample(home|start,128);
            require(kernel.in_interrupt()&&cpu.pc==callback&&cpu.gpr[4]==(home|start)&&cpu.gpr[5]==start&&cpu.gpr[6]==0x5678);
        }
        cleanup();std::cout<<"Controller threshold state, validation, analog/button idle cancellation and shared power clock passed without a window\n";return 0;
    }catch(const std::exception& error){cleanup();std::cerr<<error.what()<<'\n';return 1;}
}
