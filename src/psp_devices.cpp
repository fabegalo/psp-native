#include "psp_devices.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <ctime>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace pspnative {
namespace {
constexpr unsigned missing_registry=0x80082715,invalid_path=0x80082716,missing_category=0x80082718;
constexpr unsigned invalid_name=0x80082738,permission_denied=0x8008273b;
struct SystemKey {const char* category;const char* name;unsigned parameter;};
constexpr SystemKey system_keys[]={
    {"/CONFIG/DATE","date_format",4},{"/CONFIG/DATE","time_format",5},
    {"/CONFIG/DATE","time_zone_offset",6},{"/CONFIG/DATE","summer_time",7},
    {"/CONFIG/SYSTEM/XMB","language",8},{"/CONFIG/SYSTEM/XMB","button_assign",9}
};
}
void DeviceServices::register_registry(){
    // The firmware dialog reads the same settings as sceUtilityGetSystemParamInt.
    auto word=[this](unsigned p){return !(p&3)&&kernel_.memory.contains(p,4);};
    auto string_at=[this](unsigned p,unsigned limit)->std::optional<std::string>{
        std::string value;
        for(unsigned i=0;i<limit&&kernel_.memory.contains(p+i,1);++i){
            const auto c=kernel_.memory.load8(p+i);
            if(!c)return value;
            value.push_back(static_cast<char>(c));
        }
        return {};
    };
    auto bind=[this](unsigned nid,const char* name,auto service){
        kernel_.bind("sceReg",nid,name,[this,service]{kernel_.result(service());});
    };
    bind(0x92E41280,"sceRegOpenRegistry",[this,word,string_at]()->unsigned{
        const auto p=kernel_.arg(0),out=kernel_.arg(2);
        auto& m=kernel_.memory;
        if((p&3)||!m.contains(p,272)||!word(out))return UINT32_MAX;
        if(m.load32(p)!=1||m.load32(p+260)>256||string_at(p+4,256)!="/system")return missing_registry;
        if(kernel_.arg(1)!=2)return permission_denied;
        m.store32(out,0);++registry_users_;return 0;
    });
    bind(0xFA8A5739,"sceRegCloseRegistry",[this]()->unsigned{
        if(kernel_.arg(0)||!registry_users_)return missing_registry;
        if(!--registry_users_)categories_.clear();
        return 0;
    });
    bind(0x1D8A762E,"sceRegOpenCategory",[this,word,string_at]()->unsigned{
        const auto name=kernel_.arg(1),out=kernel_.arg(3);
        if(!word(out))return UINT32_MAX;
        if(kernel_.arg(0)||!registry_users_)return missing_registry;
        if(kernel_.arg(2)!=2)return permission_denied;
        const auto path=string_at(name,256);
        if(!path)return invalid_name;
        if(path->empty()||path=="/")return invalid_path;
        if(std::none_of(std::begin(system_keys),std::end(system_keys),
            [&](const auto& key){return path==key.category;}))return missing_category;
        if(categories_.size()>=1024)return 0x80082712;
        const auto handle=next_category_++;
        categories_.emplace(handle,*path);kernel_.memory.store32(out,handle);return 0;
    });
    bind(0x0CAE832B,"sceRegCloseCategory",[this]()->unsigned{
        return categories_.erase(kernel_.arg(0))?0:missing_category;
    });
    bind(0xD4475AA8,"sceRegGetKeyInfo",[this,word,string_at]()->unsigned{
        const auto cat=categories_.find(kernel_.arg(0));
        if(cat==categories_.end())return missing_category;
        const auto name=kernel_.arg(1);
        const auto text=string_at(name,27);
        if(!text)return UINT32_MAX;
        for(unsigned i=2;i<=4;++i)if(kernel_.arg(i)&&!word(kernel_.arg(i)))return UINT32_MAX;
        for(const auto& key:system_keys)if(cat->second==key.category&&text==key.name){
            const unsigned info[]={key.parameter,2,4};
            for(unsigned i=0;i<3;++i)if(const auto out=kernel_.arg(i+2))kernel_.memory.store32(out,info[i]);
            return 0;
        }
        return UINT32_MAX;
    });
    bind(0x28A8E98A,"sceRegGetKeyValue",[this,word]()->unsigned{
        const auto cat=categories_.find(kernel_.arg(0));
        if(cat==categories_.end())return missing_category;
        const auto handle=kernel_.arg(1),out=kernel_.arg(2);
        if(kernel_.arg(3)<4||!word(out))return UINT32_MAX;
        for(const auto& key:system_keys)if(key.parameter==handle&&cat->second==key.category){
            kernel_.memory.store32(out,static_cast<unsigned>(system_parameters_[key.parameter]));return 0;
        }
        return missing_category;
    });
}
unsigned DeviceServices::umd_state() const {return disc_present_?(disc_active_?0x32:0x12):1;}
DeviceServices::DeviceServices(Kernel& kernel,bool disc_present):kernel_(kernel),disc_present_(disc_present),disc_active_(disc_present) {
    auto rtc_clock=[this](bool local){
        using namespace std::chrono;
        const auto out=kernel_.arg(0);
        if(!kernel_.memory.contains(out,16)){kernel_.result(0x800200d3);return;}
        const auto now=system_clock::now();
        const auto whole=floor<seconds>(now);
        const auto stamp=system_clock::to_time_t(whole+minutes(local?0:int(kernel_.arg(1))));
        std::tm date{};
#ifdef _WIN32
        const bool ok=(local?localtime_s(&date,&stamp):gmtime_s(&date,&stamp))==0;
#else
        const bool ok=(local?localtime_r(&stamp,&date):gmtime_r(&stamp,&date))!=nullptr;
#endif
        if(!ok)throw psprecomp::Error("Unsupported RTC calendar range");
        const int parts[]={date.tm_year+1900,date.tm_mon+1,date.tm_mday,date.tm_hour,date.tm_min,date.tm_sec};
        for(unsigned i=0;i<6;++i)kernel_.memory.store16(out+2*i,static_cast<unsigned short>(parts[i]));
        kernel_.memory.store32(out+12,static_cast<unsigned>(duration_cast<microseconds>(now-whole).count()));
        kernel_.result(0);
    };
    kernel.bind("sceRtc",0x4CFA57B0,"sceRtcGetCurrentClock",[rtc_clock]{rtc_clock(false);});
    kernel.bind("sceRtc",0xE7C27D1B,"sceRtcGetCurrentClockLocalTime",[rtc_clock]{rtc_clock(true);});
    kernel.bind("sceRtc",0x3F7AD767,"sceRtcGetCurrentTick",[this]{
        using namespace std::chrono;
        const auto out=kernel_.arg(0);
        if(!kernel_.memory.contains(out,8)){kernel_.result(0x800200d3);return;}
        constexpr auto offset=duration_cast<microseconds>(sys_days{}-sys_days{year{1}/January/1});
        const auto ticks=(duration_cast<microseconds>(system_clock::now().time_since_epoch())+offset).count();
        kernel_.memory.store32(out,unsigned(ticks));
        kernel_.memory.store32(out+4,unsigned(ticks>>32));
        kernel_.result(0);
    });
    // Only the retail PSP-1000 profile is executable.
    kernel.bind("SysMemForKernel",0x07C586A1,"sceKernelGetModel",[this]{
        if(kernel_.memory.size()!=0x02000000)throw psprecomp::Error("Unknown PSP hardware model");
        kernel_.result(0);
    });
    kernel.bind("KDebugForKernel",0x47570AC5,"sceKernelIsToolMode",[this]{kernel_.result(0);});
    if(disc_present){
        kernel.bind("InitForKernel",0x7233B5BC,"sceKernelApplicationType",[this]{kernel_.result(0x200);});
        kernel.bind("InitForKernel",0x27932388,"sceKernelBootFrom",[this]{kernel_.result(0x20);});
    }
#ifdef _WIN32
    constexpr std::pair<WORD,int> languages[]={{LANG_JAPANESE,0},{LANG_ENGLISH,1},{LANG_FRENCH,2},{LANG_SPANISH,3},{LANG_GERMAN,4},{LANG_ITALIAN,5},{LANG_DUTCH,6},{LANG_PORTUGUESE,7},{LANG_RUSSIAN,8},{LANG_KOREAN,9}};
    const auto language=GetUserDefaultUILanguage();for(auto [host,psp]:languages)if(PRIMARYLANGID(language)==host)system_parameters_[8]=psp;
    if(PRIMARYLANGID(language)==LANG_CHINESE)system_parameters_[8]=(SUBLANGID(language)==SUBLANG_CHINESE_SIMPLIFIED||SUBLANGID(language)==SUBLANG_CHINESE_SINGAPORE)?11:10;
    TIME_ZONE_INFORMATION timezone{};const auto zone=GetTimeZoneInformation(&timezone);system_parameters_[6]=-timezone.Bias;system_parameters_[7]=zone==TIME_ZONE_ID_DAYLIGHT?1:0;
#endif
    impose_language_=system_parameters_[8];impose_buttons_=system_parameters_[9];
    register_registry();
    kernel.bind("sceImpose",0x36AA6E91,"sceImposeSetLanguageMode",[this]{const auto language=kernel_.arg(0),buttons=kernel_.arg(1);if(language>11||buttons>1){kernel_.result(0x800200d2);return;}impose_language_=language;impose_buttons_=buttons;kernel_.result(0);});
    kernel.bind("sceImpose",0x24FD7BCF,"sceImposeGetLanguageMode",[this]{kernel_.memory.store32(kernel_.arg(0),impose_language_);kernel_.memory.store32(kernel_.arg(1),impose_buttons_);kernel_.result(0);});
    kernel.bind("sceUtility",0xA5DA2406,"sceUtilityGetSystemParamInt",[this]{const auto id=kernel_.arg(0),pointer=kernel_.arg(1);if(id<2||id>9||!kernel_.memory.contains(pointer,4)){kernel_.result(0x80110103);return;}kernel_.memory.store32(pointer,static_cast<unsigned>(system_parameters_[id]));kernel_.result(0);});
    kernel.bind("UtilsForUser",0x79D1C3FA,"sceKernelDcacheWritebackAll",[this]{kernel_.memory.dcache_all(true,false);kernel_.result(0);});
    kernel.bind("UtilsForUser",0xB435DEC5,"sceKernelDcacheWritebackInvalidateAll",[this]{kernel_.memory.dcache_all(true,true);kernel_.result(0);});
    auto cache=[this](bool writeback,bool invalidate){
        const auto address=kernel_.arg(0),length=kernel_.arg(1);
        if(length&&!kernel_.memory.contains(address,length)){kernel_.result(0x800200d3);return;}
        kernel_.memory.dcache_range(address,length,writeback,invalidate);
        kernel_.result(0);
    };
    kernel.bind("UtilsForUser",0x34B9FA9E,"sceKernelDcacheWritebackInvalidateRange",[cache]{cache(true,true);});
    kernel.bind("UtilsForUser",0x3EE30821,"sceKernelDcacheWritebackRange",[cache]{cache(true,false);});
    kernel.bind("UtilsForUser",0xBFA98062,"sceKernelDcacheInvalidateRange",[cache]{cache(false,true);});
    auto dma=[this]{
        const auto dst=kernel_.arg(0),src=kernel_.arg(1),size=kernel_.arg(2);
        auto& mem=kernel_.memory;
        if(!size||!mem.contains(src,size)||!mem.contains(dst,size))
            throw psprecomp::Error("Unsupported DMA range");
        if(mem.canonical(dst)-mem.canonical(src)<size||mem.canonical(src)-mem.canonical(dst)<size)
            throw psprecomp::Error("Overlapping DMA requires hardware transfer order");
        // The device sees physical memory. Cache maintenance belongs to the caller.
        std::array<std::uint8_t,4096> buffer;
        for(unsigned offset=0;offset<size;){
            const auto n=std::min<unsigned>(size-offset,buffer.size());
            auto chunk=std::span(buffer).first(n);
            mem.device_copy_out(src+offset,chunk);
            mem.device_copy_in(dst+offset,chunk);
            offset+=n;
        }
        kernel_.result(0);
    };
    kernel.bind("sceDmac",0x617F3FE6,"sceDmacMemcpy",dma);
    kernel.bind("sceDmac",0xD97F94D8,"sceDmacTryMemcpy",dma);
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
    auto power=[&](unsigned nid,const char* name,std::function<void()> function){
        if(nid==0x3E0271D3||nid==0xA569E425||nid==0xEADB1BD7||nid==0x3AEE7261)
            kernel.bind("sceSuspendForKernel",nid,name,function);
        kernel.bind("sceSuspendForUser",nid,name,std::move(function));
    };
    power(0x090CCB3F,"sceKernelPowerTick",[this]{const auto type=kernel_.arg(0);if(type!=0&&type!=1&&type!=6){kernel_.result(0x80000107);return;}kernel_.power_idle_tick=kernel_.now();kernel_.result(0);});
    power(0xEADB1BD7,"sceKernelPowerLock",[this]{if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}++power_locks_;kernel_.result(0);});
    power(0x3AEE7261,"sceKernelPowerUnlock",[this]{if(kernel_.arg(0)||!power_locks_){kernel_.result(0x800200d2);return;}--power_locks_;kernel_.result(0);});
    power(0x3E0271D3,"sceKernelVolatileMemLock",[this]{
        if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}
        const auto address=kernel_.arg(1),size=kernel_.arg(2);
        kernel_.wait_device([this,address,size]()->std::optional<unsigned>{if(kernel_.volatile_locked)return {};kernel_.volatile_locked=true;if(address)kernel_.memory.store32(address,0x08400000);if(size)kernel_.memory.store32(size,0x00400000);return 0;});
    });
    power(0xA569E425,"sceKernelVolatileMemUnlock",[this]{if(kernel_.arg(0)||!kernel_.volatile_locked){kernel_.result(0x800200d2);return;}kernel_.volatile_locked=false;kernel_.result(0);});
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
