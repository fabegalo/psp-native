#include "fixture_elf.hpp"
#include "psp_controls.hpp"
#include "psp_display.hpp"
#include "psp_devices.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <thread>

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
        std::filesystem::create_directory(root);_putenv_s("PSP_NATIVE_INPUT_FILE",file.string().c_str());
        {
            psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"controls");
            pspnative::HostWindow window;pspnative::ControllerServices controls(kernel,window);pspnative::DeviceServices devices(kernel,false);
            pspnative::DisplayServices display(kernel,window);
            runtime.invoke_import("sceDisplay",0xDBA6C4C4,runtime.cpu());
            require(runtime.cpu().fpr[0]==59.9400599f);
            // The LCD starts on; each display_01g request returns the previous one.
            for(const auto [nid,previous]:{std::pair{0x33B620AFu,1u},{0x33B620AFu,0u},{0x117C3E2Cu,0u},{0x117C3E2Cu,1u}}){
                runtime.invoke_import("sceDisplay_driver",nid,runtime.cpu());require(runtime.cpu().gpr[2]==previous);
            }
            require(display.summary().starts_with("lcd=on"));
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
            require(intercept(8,2)==1&&state(8)==2);sample(0,128);require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==8);
            require(intercept(8,5)==2&&state(8)==2&&intercept(8,0)==2&&state(8)==0);
            sample(0,128);require(call(0x3A622550,output,1)==1&&runtime.memory().load32(output+4)==0);
            // sysmem forwards any type to power's scePowerTick, which rejects none.
            kernel.power_idle_tick=0;runtime.cpu().gpr[4]=5;runtime.invoke_import("sceSuspendForUser",0x090CCB3F,runtime.cpu());
            require(runtime.cpu().gpr[2]==0&&kernel.power_idle_tick>0);
        }
        cleanup();std::cout<<"Controller threshold state, validation, analog/button idle cancellation and shared power clock passed without a window\n";return 0;
    }catch(const std::exception& error){cleanup();std::cerr<<error.what()<<'\n';return 1;}
}
