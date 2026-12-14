#include "psp_devices.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <ctime>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
#include <unistd.h>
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
void DeviceServices::bind_vsh_boot(){
    // Direct flash startup, independent of the game and homebrew probes.
    if(disc_present_)throw psprecomp::Error("Cannot replace a disc boot with VSH startup");
    kernel_.bind("InitForKernel",0x7233B5BC,"sceKernelApplicationType",[this]{kernel_.result(0x100);});
    kernel_.bind("InitForKernel",0x27932388,"sceKernelBootFrom",[this]{kernel_.result(0);});
}
void DeviceServices::savedata_kirk(){
    constexpr unsigned bytes=20;
    const auto out=kernel_.arg(0),capacity=kernel_.arg(1),in=kernel_.arg(2);
    const auto length=kernel_.arg(3),command=kernel_.arg(4);
    auto& memory=kernel_.memory;
    // Only the nominal chnnlsv request observed on the firmware and via
    // sctrlKernelRand on hardware. Unknown forms have no verified error ABI.
    if(command!=0x0e||capacity!=bytes||in||length||(out&3)||
       memory.canonical(out)<0x08000000||!memory.contains(out,bytes)){
        auto reason="Unverified KIRK command "+psprecomp::hex32(command)+
            " input bytes="+std::to_string(length)+" output bytes="+std::to_string(capacity);
        // Record only header metadata for the next hardware comparison.
        if(command==4&&length>=20&&!(in&3)&&memory.canonical(in)>=0x08000000&&memory.contains(in,20)){
            reason+=" mode="+std::to_string(memory.load32(in))+
                " slot="+psprecomp::hex32(memory.load32(in+12))+
                " payload bytes="+std::to_string(memory.load32(in+16))+
                " in-place="+(out==in?"yes":"no");
        }
        kernel_.machine.stop(reason);
        return;
    }
    // KIRK 0x0E samples a nonzero big-endian scalar for the 0x0C-0x11
    // curve. Use host entropy and rejection sampling, never a timer seed.
    // https://www.psdevwiki.com/psp/Kirk
    constexpr std::array<std::uint8_t,bytes> order{
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfe,0xff,0xff,
        0xb5,0xae,0x3c,0x52,0x3e,0x63,0x94,0x4f,0x21,0x27};
    std::array<std::uint8_t,bytes> sample{};
    for(unsigned attempt=0;attempt<8;++attempt){
#ifdef _WIN32
        if(BCryptGenRandom(nullptr,sample.data(),bytes,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)break;
#else
        if(getentropy(sample.data(),bytes)!=0)break;
#endif
        if(sample>=order||std::all_of(sample.begin(),sample.end(),[](auto b){return b==0;}))continue;
        memory.dcache_range(out,bytes,true,true);
        memory.device_copy_in(out,sample);
        kernel_.result(0);
        return;
    }
    kernel_.machine.stop("No valid host entropy for savedata KIRK");
}
void DeviceServices::load_font_registry(const psprecomp::Elf32Image& vsh){
    // Read the VSH factory defaults from this firmware's file-backed segment.
    // Each category occupies 33 records of (name, type, capacity, value).
    if(!vsh.is_psp_prx()||registry_users_)throw psprecomp::Error("Invalid registry source or active registry");
    const auto& bytes=vsh.bytes();
    const auto& seg=vsh.segments().at(0);
    if(seg.type!=1||seg.vaddr||seg.file_size<528||seg.offset>bytes.size()||seg.file_size>bytes.size()-seg.offset)
        throw psprecomp::Error("Invalid VSH registry segment");
    const auto* data=bytes.data()+seg.offset;
    auto word=[&](unsigned p){
        if(p>seg.file_size-4)throw psprecomp::Error("Truncated VSH registry");
        return unsigned(data[p])|(unsigned(data[p+1])<<8)|(unsigned(data[p+2])<<16)|(unsigned(data[p+3])<<24);
    };
    auto text=[&](unsigned p)->std::string_view{
        if(!p||p>=seg.file_size)return {};
        const auto* s=reinterpret_cast<const char*>(data+p);
        const auto* end=s+std::min(64u,seg.file_size-p);
        const auto* stop=std::find(s,end,'\0');
        return stop==end?std::string_view{}:std::string_view(s,stop-s);
    };
    auto locate=[&](std::string_view first,std::string_view second){
        unsigned found=0;
        for(unsigned i=4;i<=seg.file_size-32;i+=4){
            if(text(word(i))!=first||text(word(i+16))!=second)continue;
            if(found)throw psprecomp::Error("Ambiguous VSH registry table");
            found=i;
        }
        if(!found)throw psprecomp::Error("Missing VSH registry table");
        return found;
    };
    std::vector<FontKey> keys;
    auto read=[&](const std::string& category,unsigned p,std::string_view name){
        const auto type=word(p+4),size=word(p+8),value=word(p+12);
        if(text(word(p))!=name||!((type==2&&size==4)||(type==3&&size==64)))
            throw psprecomp::Error("Unsupported VSH font registry record");
        const auto str=type==3?text(value):std::string_view{};
        if(type==3&&str.empty())throw psprecomp::Error("Missing VSH font string");
        keys.push_back({category,std::string(name),type,size,value,std::string(str)});
    };
    const auto root=locate("path_name","num_fonts"),resolution=locate("horizontal","vertical");
    read("/DATA/FONT",root,"path_name");read("/DATA/FONT",root+16,"num_fonts");
    read("/SYSPROFILE/RESOLUTION",resolution,"horizontal");read("/SYSPROFILE/RESOLUTION",resolution+16,"vertical");
    const auto count=keys[1].value;
    if(keys[0].text!="flash0:/font"||!count||std::uint64_t(count)+2>(seg.file_size-root)/528)
        throw psprecomp::Error("Invalid VSH font registry bounds");
    for(unsigned i=0;i<count;++i){
        const auto category="/DATA/FONT/PROPERTY/INFO"+std::to_string(i);
        auto p=root+528*(i+2);
        for(const auto name:{"h_size","v_size","h_resolution","v_resolution","extra_attributes","weight",
             "family_code","style","sub_style","language_code","region_code","country_code","font_name",
             "file_name","expire_date","shadow_option"}){
            read(category,p,name);p+=16;
        }
    }
    font_keys_=std::move(keys);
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
        // VSH uses the unnamed type-1 system registry. SDK clients also
        // supply the explicit /system path.
        const auto length=m.load32(p+260);
        const auto name=string_at(p+4,256);
        if(m.load32(p)!=1||length>256||!(name=="/system"||(length==0&&name=="")))return missing_registry;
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
        if(std::none_of(font_keys_.begin(),font_keys_.end(),[&](const auto& key){return path==key.category;})&&
           std::none_of(std::begin(system_keys),std::end(system_keys),
            [&](const auto& key){return path==key.category;}))return missing_category;
        if(categories_.size()>=1024)return 0x80082712;
        const auto handle=next_category_++;
        categories_.emplace(handle,*path);kernel_.memory.store32(out,handle);return 0;
    });
    bind(0x0CAE832B,"sceRegCloseCategory",[this]()->unsigned{
        return categories_.erase(kernel_.arg(0))?0:missing_category;
    });
    auto lookup=[this,string_at](const std::string& category)->unsigned{
        const auto name=string_at(kernel_.arg(1),27);
        if(!name)return UINT32_MAX;
        for(unsigned i=0;i<font_keys_.size();++i)
            if(category==font_keys_[i].category&&name==font_keys_[i].name)return 0x100+i;
        for(const auto& key:system_keys)if(category==key.category&&name==key.name)return key.parameter;
        return UINT32_MAX;
    };
    auto info=[this,word,lookup](bool named)->unsigned{
        const auto cat=categories_.find(kernel_.arg(0));
        if(cat==categories_.end())return missing_category;
        const unsigned handle=lookup(cat->second);
        if(handle==UINT32_MAX)return UINT32_MAX;
        const auto* key=handle>=0x100?&font_keys_[handle-0x100]:nullptr;
        const unsigned fields[]={handle,key?key->type:2u,key?key->size:4u};
        for(unsigned i=2;i<=4-named;++i)if(kernel_.arg(i)&&!word(kernel_.arg(i)))return UINT32_MAX;
        for(unsigned i=2;i<=4-named;++i)if(const auto out=kernel_.arg(i))kernel_.memory.store32(out,fields[i-2+named]);
        return 0;
    };
    bind(0xD4475AA8,"sceRegGetKeyInfo",[info]{return info(false);});
    bind(0xC5768D02,"sceRegGetKeyInfoByName",[info]{return info(true);});
    auto value=[this,word,lookup](bool named)->unsigned{
        const auto cat=categories_.find(kernel_.arg(0));
        if(cat==categories_.end())return missing_category;
        const auto handle=named?lookup(cat->second):kernel_.arg(1),out=kernel_.arg(2);
        if(named&&handle==UINT32_MAX)return UINT32_MAX;
        if(handle-0x100u<font_keys_.size()){
            const auto& key=font_keys_[handle-0x100u];
            if(cat->second!=key.category)return missing_category;
            if(kernel_.arg(3)<key.size||!kernel_.memory.contains(out,key.size))return UINT32_MAX;
            if(key.type==2)kernel_.memory.store32(out,key.value);
            else{
                kernel_.memory.zero(out,key.size);
                for(unsigned i=0;i<key.text.size();++i)kernel_.memory.store8(out+i,key.text[i]);
            }
            return 0;
        }
        if(kernel_.arg(3)<4||!word(out))return UINT32_MAX;
        for(const auto& key:system_keys)if(key.parameter==handle&&cat->second==key.category){
            kernel_.memory.store32(out,static_cast<unsigned>(system_parameters_[key.parameter]));return 0;
        }
        return missing_category;
    };
    bind(0x28A8E98A,"sceRegGetKeyValue",[value]{return value(false);});
    bind(0x30BE0259,"sceRegGetKeyValueByName",[value]{return value(true);});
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
