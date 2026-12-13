#include "psp_devices.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace pspnative {
unsigned DeviceServices::umd_state() const {return disc_present_?(disc_active_?0x32:0x12):1;}
DeviceServices::DeviceServices(Kernel& kernel,bool disc_present):kernel_(kernel),disc_present_(disc_present),disc_active_(disc_present) {
#ifdef _WIN32
    constexpr std::pair<WORD,int> languages[]={{LANG_JAPANESE,0},{LANG_ENGLISH,1},{LANG_FRENCH,2},{LANG_SPANISH,3},{LANG_GERMAN,4},{LANG_ITALIAN,5},{LANG_DUTCH,6},{LANG_PORTUGUESE,7},{LANG_RUSSIAN,8},{LANG_KOREAN,9}};
    const auto language=GetUserDefaultUILanguage();for(auto [host,psp]:languages)if(PRIMARYLANGID(language)==host)system_parameters_[8]=psp;
    if(PRIMARYLANGID(language)==LANG_CHINESE)system_parameters_[8]=(SUBLANGID(language)==SUBLANG_CHINESE_SIMPLIFIED||SUBLANGID(language)==SUBLANG_CHINESE_SINGAPORE)?11:10;
    TIME_ZONE_INFORMATION timezone{};const auto zone=GetTimeZoneInformation(&timezone);system_parameters_[6]=-timezone.Bias;system_parameters_[7]=zone==TIME_ZONE_ID_DAYLIGHT?1:0;
#endif
    impose_language_=system_parameters_[8];impose_buttons_=system_parameters_[9];
    kernel.bind("sceImpose",0x36AA6E91,"sceImposeSetLanguageMode",[this]{const auto language=kernel_.arg(0),buttons=kernel_.arg(1);if(language>11||buttons>1){kernel_.result(0x800200d2);return;}impose_language_=language;impose_buttons_=buttons;kernel_.result(0);});
    kernel.bind("sceImpose",0x24FD7BCF,"sceImposeGetLanguageMode",[this]{kernel_.memory.store32(kernel_.arg(0),impose_language_);kernel_.memory.store32(kernel_.arg(1),impose_buttons_);kernel_.result(0);});
    kernel.bind("sceUtility",0xA5DA2406,"sceUtilityGetSystemParamInt",[this]{const auto id=kernel_.arg(0),pointer=kernel_.arg(1);if(id<2||id>9||!kernel_.memory.contains(pointer,4)){kernel_.result(0x80110103);return;}kernel_.memory.store32(pointer,static_cast<unsigned>(system_parameters_[id]));kernel_.result(0);});
    kernel.bind("UtilsForUser",0x79D1C3FA,"sceKernelDcacheWritebackAll",[this]{kernel_.memory.dcache_all(true,false);kernel_.result(0);});
    kernel.bind("UtilsForUser",0xB435DEC5,"sceKernelDcacheWritebackInvalidateAll",[this]{kernel_.memory.dcache_all(true,true);kernel_.result(0);});
    auto cache=[this](bool invalidate){const auto address=kernel_.arg(0),length=kernel_.arg(1);if(length&&!kernel_.memory.contains(address,length)){kernel_.result(0x800200d3);return;}kernel_.memory.dcache_range(address,length,true,invalidate);kernel_.result(0);};
    kernel.bind("UtilsForUser",0x34B9FA9E,"sceKernelDcacheWritebackInvalidateRange",[cache]{cache(true);});
    kernel.bind("UtilsForUser",0x3EE30821,"sceKernelDcacheWritebackRange",[cache]{cache(false);});
    const auto set_clock=[this]{
        const auto pll=kernel_.arg(0),cpu=kernel_.arg(1),bus=kernel_.arg(2);
        if(pll<19||pll>333||!cpu||cpu>pll||!bus||bus>166||bus*2>pll){kernel_.result(0x80000107);return;}
        kernel_.pll_mhz=pll;kernel_.cpu_mhz=cpu;kernel_.bus_mhz=bus;kernel_.result(0);
    };
    kernel.bind("scePower",0xEBD177D6,"scePowerSetClockFrequency",set_clock);
    kernel.bind("scePower",0x469989AD,"scePowerSetClockFrequency630",set_clock);
    kernel.bind("scePower",0x04B7766E,"scePowerRegisterCallback",[this]{
        const int requested=static_cast<int>(kernel_.arg(0));const auto callback=kernel_.arg(1);
        if(!kernel_.has_callback(callback)){kernel_.result(0x800201a1);return;}
        int slot=requested;
        if(slot==-1){slot=0;while(slot<16&&power_callbacks_[slot])++slot;}
        if(slot<0||slot>=16){kernel_.result(0x80000102);return;}
        if(power_callbacks_[slot]){kernel_.result(0x80000020);return;}
        power_callbacks_[slot]=callback;kernel_.notify(callback,power_flags_);kernel_.result(requested==-1?slot:0);
    });
    kernel.bind("scePower",0xDFA8BAF8,"scePowerUnregisterCallback",[this]{const auto slot=kernel_.arg(0);if(slot>=16||!power_callbacks_[slot]){kernel_.result(0x80000102);return;}power_callbacks_[slot]=0;kernel_.result(0);});
    auto power=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceSuspendForUser",nid,name,std::move(function));};
    power(0x090CCB3F,"sceKernelPowerTick",[this]{const auto type=kernel_.arg(0);if(type!=0&&type!=1&&type!=6){kernel_.result(0x80000107);return;}kernel_.power_idle_tick=kernel_.now();kernel_.result(0);});
    power(0xEADB1BD7,"sceKernelPowerLock",[this]{if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}++power_locks_;kernel_.result(0);});
    power(0x3AEE7261,"sceKernelPowerUnlock",[this]{if(kernel_.arg(0)||!power_locks_){kernel_.result(0x800200d2);return;}--power_locks_;kernel_.result(0);});
    power(0x3E0271D3,"sceKernelVolatileMemLock",[this]{
        if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}
        const auto address=kernel_.arg(1),size=kernel_.arg(2);
        kernel_.wait_device([this,address,size]()->std::optional<unsigned>{if(volatile_locked_)return {};volatile_locked_=true;if(address)kernel_.memory.store32(address,0x08400000);if(size)kernel_.memory.store32(size,0x00400000);return 0;});
    });
    power(0xA569E425,"sceKernelVolatileMemUnlock",[this]{if(kernel_.arg(0)||!volatile_locked_){kernel_.result(0x800200d2);return;}volatile_locked_=false;kernel_.result(0);});
    auto umd=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceUmdUser",nid,name,std::move(function));};
    umd(0x46EBB729,"sceUmdCheckMedium",[this]{kernel_.result(disc_present_?1:0);});
    umd(0x6B4A146C,"sceUmdGetDriveStat",[this]{kernel_.result(umd_state());});
    umd(0x20628E6F,"sceUmdGetErrorStat",[this]{kernel_.result(umd_error_);});
    umd(0xC6183D47,"sceUmdActivate",[this]{
        const auto mode=kernel_.arg(0);const auto target=kernel_.memory.read_c_string(kernel_.arg(1),32);
        if(mode!=1||target!="disc0:"){kernel_.result(0x80000107);return;}
        if(!disc_present_){kernel_.result(0x80210001);return;}
        const bool changed=!disc_active_;disc_active_=true;if(changed&&umd_callback_)kernel_.notify(umd_callback_,umd_state());kernel_.result(0);
    });
    auto wait_umd=[this](bool timed,bool callbacks){
        const auto mask=kernel_.arg(0);if(!(mask&0x3b)){kernel_.result(0x80010016);return;}
        const auto timeout=timed?kernel_.arg(1):0;const auto due=timeout?kernel_.now()+timeout:0;
        kernel_.wait_device([this,mask,due]()->std::optional<unsigned>{
            if(umd_state()&mask)return 0;
            if(due&&kernel_.now()>=due)return 0x800201a8;
            return {};
        },callbacks);
    };
    umd(0x8EF08FCE,"sceUmdWaitDriveStat",[wait_umd]{wait_umd(false,false);});
    umd(0x56202973,"sceUmdWaitDriveStatWithTimer",[wait_umd]{wait_umd(true,false);});
    umd(0x4A9E5E29,"sceUmdWaitDriveStatCB",[wait_umd]{wait_umd(true,true);});
    umd(0xAEE7404D,"sceUmdRegisterUMDCallBack",[this]{const auto callback=kernel_.arg(0);if(!kernel_.has_callback(callback)){kernel_.result(0x800201a1);return;}umd_callback_=callback;kernel_.result(0);});
}
}
