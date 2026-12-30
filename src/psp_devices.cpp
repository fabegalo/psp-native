#include "psp_devices.hpp"
#include "psp_clock.hpp"
#include "psprecomp/common.hpp"
#include <chrono>
#include <algorithm>
#include <bit>
#include <climits>
#include <cstring>
#include <ctime>
#include <iostream>
#include <utility>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
// getentropy(): <sys/random.h> on macOS (10.12+) and glibc (2.25+); glibc also declares it in <unistd.h>.
#include <sys/random.h>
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
DriverServices::DriverServices(Kernel& kernel):kernel_(kernel){
    auto hprm=[&](unsigned nid,const char* name,std::function<void()> f){kernel.bind("sceHprm_driver",nid,name,std::move(f));};
    // hpremote_01g+0x1760 returns the word sceHprmInit stores as the constant 0x31 (state+0x1BC); hpremote_02g
    // stores 0x131 (+0x60) and adds 0x1000 (+0x7C) for a Tachyon above 0x4FFFFF, which every PSP-2000 has;
    // hpremote_03g also sets 0x10000 (+0x90).
    hprm(0x9BDE174B,"sceHprm_driver_9BDE174B",[this]{kernel_.result(kernel_.profile.remote_state);});
    // hpremote_01g+0x1290 reports the attached remote's identity words, or
    // 0x80000025 while no remote has been detected (state+0x1D4 is zero).
    hprm(0x0B83352B,"sceHprm_driver_0B83352B",[this]{kernel_.result(0x80000025);});
    // hpremote_02g+0x1F88: two bits and a flag that its thread sends to an attached accessory; a negative argument
    // keeps that part. Without one the driver only stores them and returns the previous byte; hpremote_01g and _11g return 0.
    hprm(0x301063CC,"sceHprm_driver_301063CC",[this]{
        if(!kernel_.profile.video_out){kernel_.result(0);return;}
        const auto old=hprm_output_;const auto bits=kernel_.arg(0),flag=kernel_.arg(1);
        hprm_output_=std::uint8_t((int(bits)<0?old&3u:bits)|(int(flag)<0?old&4u:flag?4u:0u));kernel_.result(old);
    });
    // The rest of the accessory's state while nothing is plugged in. hpremote+0x2360 takes its two pending events,
    // +0x2340 sets the times it is polled with (hpremote_01g has neither: zeros and success), +0x22A0 names the
    // video cable syscon reports, read only with a plug present, and +0x1D60 the keys now held on the remote.
    hprm(0x8C728BB4,"sceHprm_driver_8C728BB4",[this]{
        for(const auto out:{kernel_.arg(0),kernel_.arg(1)})if(out)kernel_.memory.store32(out,0);
        kernel_.result(0);
    });
    hprm(0xDC895B2B,"sceHprm_driver_DC895B2B",[this]{kernel_.result(0);});
    if(kernel.profile.model)hprm(0xB2BEADB8,"sceHprm_driver_B2BEADB8",[this]{kernel_.result(0);});
    // hpremote_05g+0x1940: its second headphone input. The earlier drivers return 0 as well.
    hprm(0x1C3525DD,"sceHprm_driver_1C3525DD",[this]{kernel_.result(0);});
    for(const auto* library:{"sceHprm","sceHprm_driver"})
        kernel.bind(library,0x1910B327,"sceHprmPeekCurrentKey",[this]{
            const auto out=kernel_.arg(0);
            if(kernel_.user_level()!=8&&(out&0x80000000u)){kernel_.result(0x80000023);return;}
            kernel_.memory.store32(out,0);kernel_.result(0);
        });
    // hpremote_01g+0x16B4 records one accessory-change handler (entry, gp, argument).
    // The host console never attaches or removes an accessory, so it never runs.
    hprm(0x8AEC8EE9,"sceHprm_driver_8AEC8EE9",[this]{kernel_.result(0);});
    // hpremote_01g+0x1370 (sceHprmPeekLatch) and +0x144C (sceHprmReadLatch): copy the latch words, which
    // user callers see limited to keys 0x8D, and return the sample count; Read then clears both.
    auto latch=[this](bool clear){
        const auto out=kernel_.arg(0);
        if(kernel_.user_level()!=8&&(out&0x80000000u)){kernel_.result(0x80000023);return;}
        if(!kernel_.memory.contains(out,16))throw psprecomp::Error("Invalid sceHprm latch output");
        for(unsigned i=0;i<4;++i)kernel_.memory.store32(out+4*i,kernel_.user_level()==8?hprm_latch_[i]:hprm_latch_[i]&0x8d);
        const auto samples=hprm_samples_;
        if(clear){hprm_latch_={};hprm_samples_=0;}
        kernel_.result(samples);
    };
    for(const auto* library:{"sceHprm","sceHprm_driver"})
        kernel.bind(library,library[7]?0xE9B776BEu:0x40D2F9F0u,"sceHprmReadLatch",[latch]{latch(true);});
    kernel.bind("sceHprm",0x2BCEC83E,"sceHprmPeekLatch",[latch]{latch(false);});
    auto codec=[&](unsigned nid,const char* name,std::function<void()> f){kernel.bind("sceCodec_driver",nid,name,std::move(f));};
    codec(0x261C6EE8,"sceCodecSetOutputVolume",[this]{
        const auto volume=kernel_.arg(0);
        if(volume>30){kernel_.result(0x80000102);return;}
        codec_volume_=volume;kernel_.result(0);
    });
    // codec_01g+0xB8C: argument 0 selects attenuation row 0 and reapplies the volume; codec_02g also takes 1, row 2.
    codec(0xE4456BC3,"sceCodec_driver_E4456BC3",[this]{
        const auto output=kernel_.arg(0);
        if(output>(kernel_.profile.model?1u:0u)){kernel_.result(0x80000102);return;}
        codec_row_=2*output;kernel_.result(0);
    });
    // codec_05g+0xE64 turns the amplifier on or off for a cradle, which is never attached; the others return 0.
    codec(0xE61A4623,"sceCodec_driver_E61A4623",[this]{kernel_.result(kernel_.profile.bluetooth&&kernel_.arg(0)>1?0x80000102:0);});
    codec(0x856E7487,"sceCodecOutputEnable",[this]{
        codec_muted_=!(kernel_.arg(0)|kernel_.arg(1));kernel_.result(0);
    });
}
// modulemgr+0x4F4C: during boot init.prx owns the callback lists; queued calls
// return 1. Afterwards the callback runs at once.
void DeviceServices::bind_init_callbacks(){
    init_running_=true;
    kernel_.bind("InitForKernel",0x9F9AE99C,"sceKernelSetInitCallback",[this]{
        const auto entry=kernel_.arg(0),level=kernel_.arg(1);
        if(!init_running_)throw psprecomp::Error("sceKernelSetInitCallback after boot is not implemented");
        if(entry&3)throw psprecomp::Error("Misaligned init callback");
        init_callbacks_.push_back({entry,level,kernel_.machine.cpu().gpr[28]});
        kernel_.result(1);
    });
}
// A game boot (sceKernelLoadExecVSHDisc): init.prx starts the game-mode modules with the same callback lists.
void DeviceServices::bind_game_boot(){bind_init_callbacks();}
// bsman.prx over the controller of a console that has one, with its radio usable and nothing in range or paired: each
// function answers what the firmware's own state gives without a device. A function that would need an answer from a
// device, or the controller's own address, stays unbound.
void DeviceServices::bind_bluetooth(){
    auto host=[&](unsigned nid,const char* name,std::function<void()> f){kernel_.bind("sceUsbHost_driver",nid,name,std::move(f));};
    host(0x433B2626,"sceUsbHost_driver_433B2626",[this]{kernel_.result(std::exchange(usb_host_,true)?0x80300001:0);});
    host(0xF29704D3,"sceUsbHost_driver_F29704D3",[this]{kernel_.result(std::exchange(usb_host_,false)?0:0x80300002);});
    auto radio=[&](unsigned nid,const char* name,std::function<void()> f){kernel_.bind("sceBSMan_driver",nid,name,std::move(f));};
    radio(0xE7E88A6D,"sceBSMan_driver_E7E88A6D",[this]{bluetooth_on_=true;kernel_.result(0);});
    radio(0xD2BB25DC,"sceBSMan_driver_D2BB25DC",[this]{bluetooth_on_=false;kernel_.result(0);});
    // The audio devices' keys: flags of a registration, the current and answering device, and connecting to one.
    radio(0x2C3D9F25,"sceBSMan_driver_2C3D9F25",[this]{kernel_.result(kernel_.arg(0)-1<8?0:0x802f0101);});
    for(const auto nid:{0x2F5CA89Du,0x65E4D75Bu})radio(nid,nid==0x2F5CA89D?"sceBSMan_driver_2F5CA89D":"sceBSMan_driver_65E4D75B",[this]{kernel_.result(0);});
    radio(0x877713AC,"sceBSMan_driver_877713AC",[this]{kernel_.result(0x802f0174);});
    // Connecting to and leaving a named device: only the check of its number, since none can be registered.
    for(const auto nid:{0x26C3CAE7u,0x9C5CBF22u})radio(nid,nid==0x26C3CAE7?"sceBSMan_driver_26C3CAE7":"sceBSMan_driver_9C5CBF22",[this]{
        if(kernel_.arg(0)-1<8)throw psprecomp::Error("Bluetooth device connection is not implemented");
        kernel_.result(0x802f0101);
    });
    radio(0xB1C185C9,"sceBSMan_driver_B1C185C9",[this]{kernel_.result(0x802f0172);});
    radio(0xBAC31FE5,"sceBSMan_driver_BAC31FE5",[this]{kernel_.result(0x802f0172);});
    radio(0xE2B6E3F6,"sceBSMan_driver_E2B6E3F6",[this]{kernel_.result(0x802f0172);});
    radio(0x6C41AF9C,"sceBSMan_driver_6C41AF9C",[this]{
        if(kernel_.arg(0)>30){kernel_.result(0x802f0101);return;}
        bluetooth_volume_=kernel_.arg(0);kernel_.result(0);
    });
    radio(0xD7DFF53A,"sceBSMan_driver_D7DFF53A",[this]{
        const auto device=kernel_.arg(0)-1,setting=kernel_.arg(1);
        if(device>=8||setting>3){kernel_.result(0x802f0101);return;}
        bluetooth_settings_[device]=setting;kernel_.result(0);
    });
    auto user=[&](unsigned nid,const char* name,std::function<void()> f){kernel_.bind("sceBSMan",nid,name,std::move(f));};
    // The controller is attached while its power is on, and ready (1, otherwise 2) once it answered bsman's setup.
    user(0x93274AD7,"sceBSMan_93274AD7",[this]{kernel_.result(usb_host_&&bluetooth_on_?1:0);});
    user(0xED295515,"sceBSMan_ED295515",[this]{kernel_.result(usb_host_&&bluetooth_on_?1:2);});
    user(0x46ACDAE3,"sceBSMan_46ACDAE3",[this]{kernel_.result(0x802f011b);});
    user(0x23E3A9B6,"sceBSMan_23E3A9B6",[this]{kernel_.result(0);});
    // The Bluetooth menus with no device around. Their searches run for the inquiry time the Bluetooth access profile
    // recommends and end without a result; bsman reports the end through the waiting reader (error 0x183 without a
    // search) and a cancelled search ends the same way. Whatever needs a registered or found device stops.
    static constexpr std::uint64_t inquiry_us=10'240'000;
    auto ready=[this]{const bool on=usb_host_&&bluetooth_on_;if(!on)kernel_.result(0x802f0203);return on;};
    auto pointer=[this](unsigned at,unsigned size,bool optional=false){
        const bool ok=(optional&&!at)||(kernel_.memory.contains(at,size)&&(kernel_.user_level()==8||!(at&0x80000000u)));
        if(!ok)kernel_.result(0x802f0103);
        return ok;
    };
    auto registered=[this](unsigned device){
        if(device-1<8)throw psprecomp::Error("A registered Bluetooth device is not implemented");
        kernel_.result(0x802f0101);
    };
    auto searching=[this]{return bluetooth_search_end_&&kernel_.now()<bluetooth_search_end_;};
    user(0x0D22C74D,"sceBSMan_0D22C74D",[this,ready]{if(ready())kernel_.result(0);});  // registered devices
    user(0x1722CC21,"sceBSMan_1722CC21",[this,ready,registered]{if(ready())registered(kernel_.arg(0));});
    // bsman+0x4480: the registration in a slot, all zeros after its size for an empty one, as all eight are.
    user(0xCBD232D1,"sceBSMan_CBD232D1",[this,ready,pointer]{
        if(!ready())return;
        if(kernel_.arg(0)-1>=8){kernel_.result(0x802f0101);return;}
        if(!pointer(kernel_.arg(1),80))return;
        kernel_.memory.zero(kernel_.arg(1)+4,76);kernel_.result(0);
    });
    for(const auto nid:{0x1238F36Eu,0x0F3FDE3Bu,0x68327A27u,0xF188A405u})
        user(nid,"sceBSMan_device",[this,registered]{registered(kernel_.arg(0));});
    user(0xCCED8471,"sceBSMan_CCED8471",[this]{kernel_.result(kernel_.arg(0)-1<8?0:0x802f0101);});
    user(0x249C7FCB,"sceBSMan_249C7FCB",[this]{const auto device=kernel_.arg(0)-1;kernel_.result(device<8?bluetooth_settings_[device]:0);});
    user(0x340EA58E,"sceBSMan_340EA58E",[this]{
        const auto device=kernel_.arg(0)-1,setting=kernel_.arg(1);
        if(device>=8||setting>3){kernel_.result(0x802f0101);return;}
        bluetooth_settings_[device]=setting;kernel_.result(0);
    });
    user(0xB26CE1A5,"sceBSMan_B26CE1A5",[this,ready,pointer,searching]{
        if(!ready())return;
        if(kernel_.arg(1)>8){kernel_.result(0x802f0101);return;}
        if(!pointer(kernel_.arg(0),3))return;
        if(searching()){kernel_.result(0x802f0182);return;}
        bluetooth_search_end_=kernel_.now()+inquiry_us;kernel_.result(0);
    });
    user(0x399B322D,"sceBSMan_399B322D",[this,ready]{if(!ready())return;bluetooth_search_end_=0;kernel_.result(0);});
    user(0xB49DE610,"sceBSMan_B49DE610",[this,pointer,searching]{
        const auto devices=kernel_.arg(0),count=kernel_.arg(1),timeout=kernel_.arg(2);
        if(!devices){kernel_.result(0x802f0101);return;}
        if(!pointer(devices,count*84)||!pointer(timeout,4,true))return;
        if(!searching()){kernel_.result(0x802f0183);return;}
        const auto due=timeout?kernel_.now()+kernel_.memory.load32(timeout):0;
        kernel_.wait_device([this,searching,due]()->std::optional<unsigned>{
            if(!searching())return 0;
            if(due&&kernel_.now()>=due)return 0x800201a8;
            return {};
        });
    });
    // Two callers' event flags, chosen by the lowest of six bits, are told when a device connects or leaves.
    auto listener=[this](bool add){
        const auto mask=kernel_.arg(0)&0x3f,event=kernel_.arg(1);
        if(!mask||!kernel_.has_event_flag(event)){kernel_.result(0x802f0101);return;}
        auto& slot=bluetooth_listeners_[std::countr_zero(mask)];
        if(add?slot!=0:slot!=event){kernel_.result(add?0x802f0104:0x802f0101);return;}
        slot=add?event:0;kernel_.result(0);
    };
    user(0xC87D668C,"sceBSMan_C87D668C",[listener]{listener(true);});
    user(0xA1668C86,"sceBSMan_A1668C86",[listener]{listener(false);});
    user(0xF747FC88,"sceBSMan_F747FC88",[this]{kernel_.result(0);});
    // Restoring the default settings resets the controller, which is off for two seconds.
    user(0x5A5BF52F,"sceBSMan_5A5BF52F",[this]{
        if(!usb_host_||!bluetooth_on_){kernel_.result(0x802f0102);return;}
        bluetooth_search_end_=0;
        kernel_.wait_device([this,due=kernel_.now()+2'000'000]()->std::optional<unsigned>{if(kernel_.now()<due)return {};return 0;});
    });
}
void DeviceServices::bind_vsh_boot(){
    // Direct flash startup, independent of the game and homebrew probes.
    // A disc in the drive stays inactive until the VSH activates it through sceUmdActivate.
    disc_active_=false;
    kernel_.application_type=0x100;
    kernel_.bind("InitForKernel",0x7233B5BC,"sceKernelApplicationType",[this]{kernel_.result(kernel_.application_type);});
    kernel_.bind("InitForKernel",0x27932388,"sceKernelBootFrom",[this]{kernel_.result(0);});
    bind_init_callbacks();
    // mesg_led_01g sceResmgr_9DC14891(buffer, size, &plain_size) (+0x2C74, used by vshmain for
    // flash0:/vsh/etc/index_<model>.dat): a user caller's kernel pointers fail with -0x6E; the decryptor
    // (+0xE0, with the profile's own tag) rejects a null buffer or size pointer (-0xC9), size < 0x160 (-0xCA), a buffer
    // not 64-byte aligned (-0xCB) or outside main RAM (-0xCC) and a header whose tag at +0xD0 differs
    // (-0x12D); it stores the plaintext size from +0xB0 (-0xCE when the container cannot hold it), decrypts
    // in place with KIRK command 1 and returns 0, clearing the bytes from the plaintext end to 0x150. That
    // decryption needs console key material the runtime does not carry: a container whose bytes equal one
    // imported with its plaintext (decrypted outside the runtime) gets that plaintext; others stop.
    kernel_.bind("sceResmgr",0x9DC14891,"sceResmgr_9DC14891",[this]{
        const auto buffer=kernel_.arg(0),size=kernel_.arg(1),plain=kernel_.arg(2);
        auto& memory=kernel_.memory;
        const bool user=kernel_.user_level()!=8;
        if(user&&((buffer|size|(buffer+size)|plain|(plain+4))&0x80000000u)){kernel_.result(0xFFFFFF92);return;}
        if(!buffer||!plain){kernel_.result(0xFFFFFF37);return;}
        if(size<0x160){kernel_.result(0xFFFFFF36);return;}
        if(buffer&0x3f){kernel_.result(0xFFFFFF35);return;}
        if(!((0x00220202u>>(buffer>>27))&1)){kernel_.result(0xFFFFFF34);return;}  // main RAM in any segment
        if(memory.load32(buffer+0xD0)!=kernel_.profile.index_tag){kernel_.result(0xFFFFFED3);return;}
        const auto bytes=memory.load32(buffer+0xB0);memory.store32(plain,bytes);
        if(size-0x150<bytes){kernel_.result(0xFFFFFF32);return;}
        std::vector<std::uint8_t> data(size);
        for(unsigned i=0;i<size;++i)data[i]=memory.load8(buffer+i);
        for(const auto& [container,text]:decrypted_resources_){
            if(container!=data||text.size()!=bytes)continue;
            for(unsigned i=0;i<0x150||i<bytes;++i)memory.store8(buffer+i,i<bytes?text[i]:0);
            kernel_.result(0);return;
        }
        throw psprecomp::Error("Resource decryption (mesg_led index tag, KIRK command 1) needs console key material; import the decrypted index");
    });
}
void DeviceServices::add_decrypted_resource(std::vector<std::uint8_t> container,std::vector<std::uint8_t> plaintext){
    if(container.size()<0x160||container.size()-0x150<plaintext.size()||plaintext.empty())throw psprecomp::Error("Invalid decrypted resource");
    std::uint32_t declared{};std::memcpy(&declared,container.data()+0xB0,4);
    if(declared!=plaintext.size())throw psprecomp::Error("Decrypted resource size differs from its container");
    decrypted_resources_.emplace_back(std::move(container),std::move(plaintext));
}
std::vector<std::pair<unsigned,unsigned>> DeviceServices::finish_init(){
    init_running_=false;
    auto queued=std::move(init_callbacks_);init_callbacks_.clear();
    // List A holds levels 0-3 and list B the rest; init.prx matches level&3 within each.
    auto key=[](const InitCallback& c){return std::pair(c.level>=4,c.level&3);};
    std::stable_sort(queued.begin(),queued.end(),[&](const auto& a,const auto& b){return key(a)<key(b);});
    std::vector<std::pair<unsigned,unsigned>> calls;
    for(const auto& c:queued)calls.push_back({c.entry,c.gp});
    return calls;
}
void DeviceServices::load_idstorage(std::map<unsigned,std::vector<std::uint8_t>> leaves){
    // idstorage's index holds 512 keys of at most 0xFFEF.
    if(leaves.size()>0x200)throw psprecomp::Error("IdStorage has more keys than its index");
    for(const auto& [key,leaf]:leaves)
        if(key>0xffef||leaf.size()!=0x200)throw psprecomp::Error("Invalid IdStorage leaf");
    if(idstorage_source_!=IdStorageSource::absent)throw psprecomp::Error("The logical console already has IdStorage data");
    if(leaves.empty())throw psprecomp::Error("Empty IdStorage");
    idstorage_=std::move(leaves);
    idstorage_source_=IdStorageSource::original;
}
void DeviceServices::configure_region(const std::string& region){
    // chkreg+0x0 reads keys 0x102-0x106 (each falling back to 0x122+i) into one 0xA00 buffer and takes the
    // region table at +0xB0 (uOFW idstorage.h ..._OPEN_PSID_3_UMD_1_OFFSET_REGION_CODES): 256 (code, flags)
    // words; the first (1, 0) or (1, 0x70000000) pair ends it. CheckRegion(+0x390) answers 1 for a pair
    // (media type | region, 0x80000000). vshmain asks media type 0 for game discs (UMD type 0x10) and 0x20
    // for video discs, region codes 0xF and 0-0xA, and needs a code whose bit is in the disc's PARAM.SFO
    // REGION; retail game discs carry only bit 15, so every console that boots them lists (0xF, 0x80000000).
    // Region 1 is North America (uOFW chkreg.h SCE_PSP_REGION_NORTH_AMERICA). The end pair's flags are 0;
    // chkreg treats 0 and 0x70000000 alike and nothing else reads the table.
    if(region!="us")throw psprecomp::Error("Unsupported logical console region: "+region);
    if(idstorage_source_!=IdStorageSource::absent)throw psprecomp::Error("The logical console already has IdStorage data");
    constexpr std::array<std::pair<unsigned,unsigned>,4> table{{{0x01,0x80000000},{0x0F,0x80000000},{0x21,0x80000000},{0x01,0}}};
    std::vector<std::uint8_t> umd(5*0x200);
    for(std::size_t i=0;i<table.size();++i)
        for(unsigned b=0;b<4;++b){
            umd[0xB0+i*8+b]=static_cast<std::uint8_t>(table[i].first>>(8*b));
            umd[0xB0+i*8+4+b]=static_cast<std::uint8_t>(table[i].second>>(8*b));
        }
    for(unsigned i=0;i<5;++i){
        std::vector<std::uint8_t> leaf(umd.begin()+i*0x200,umd.begin()+(i+1)*0x200);
        idstorage_[0x102+i]=leaf;idstorage_[0x122+i]=std::move(leaf);
    }
    idstorage_source_=IdStorageSource::regional;
}
unsigned DeviceServices::read_idstorage_leaf(unsigned key,unsigned output,unsigned offset,unsigned size){
    if(idstorage_.empty())return 0x80000108;
    // idstorage+0x474: a key missing from the index.
    const auto leaf=idstorage_.find(key);
    if(leaf==idstorage_.end())return 0x80000025;
    if(size&&!kernel_.memory.contains(output,size))throw psprecomp::Error("IdStorage output outside guest memory");
    for(unsigned i=0;i<size;++i)kernel_.memory.store8(output+i,leaf->second[offset+i]);
    return 0;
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
    for(unsigned attempt=0;attempt<entropy_attempts;++attempt){
        if(!entropy_(sample.data(),bytes)){kernel_.machine.stop("Host entropy source failed for savedata KIRK");return;}
        if(sample>=order||std::all_of(sample.begin(),sample.end(),[](auto b){return b==0;}))continue;
        memory.dcache_range(out,bytes,true,true);
        memory.device_copy_in(out,sample);
        kernel_.result(0);
        return;
    }
    kernel_.machine.stop("No valid host entropy for savedata KIRK after "+std::to_string(entropy_attempts)+" samples");
}
bool DeviceServices::system_entropy(std::uint8_t* bytes,std::size_t size){
#ifdef _WIN32
    return size<=ULONG_MAX&&BCryptGenRandom(nullptr,bytes,static_cast<ULONG>(size),BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0;
#else
    return size<=256&&getentropy(bytes,size)==0;  // getentropy serves at most 256 bytes per call
#endif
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
std::uint64_t DeviceServices::rtc_tick(){
    using namespace std::chrono;
    constexpr auto offset=duration_cast<microseconds>(sys_days{}-sys_days{year{1}/January/1});
    return std::uint64_t((duration_cast<microseconds>(system_clock::now().time_since_epoch())+offset).count());
}
// power+0x1BF4 (power_05g): the system events the power thread sends around a sleep, in its order. No device
// loses power, so the game's own power callbacks are not told. impose closes the HOME menu at 0x400E and takes its
// buttons back at 0x100000.
void DeviceServices::advance_sleep(){
    static constexpr unsigned events[]{0x100,0x102,0x210,0x20f,0x20e,0x20d,0x20c,0x20b,0x20a,0x209,0x208,0x207,0x206,0x205,0x204,
        0x203,0x202,0x201,0x200,0x400,0x402,0x1000,0x400f,0x400e,0x400d,0x400c,0x400b,0x400a,0x4009,0x4008,0x4007,0x4006,0x4005,
        0x4004,0x4003,0x4002,0x4001,0x4000,0x10000,0x10001,0x10002,0x10003,0x10004,0x10005,0x10006,0x10007,0x10008,0x10009,0x1000a,
        0x1000b,0x1000c,0x1000d,0x1000e,0x1000f,0x40000,0x100000,0x100001,0x100002,0x400000};
    auto& s=*sleep_;auto& m=kernel_.memory;
    if(s.call){
        if(!kernel_.call_done(s.call))return;
        // A device still busy at 0x402 or 0x100002 is asked again.
        s.busy|=*kernel_.collect_call(s.call)<0;s.call=0;
        if(!s.handlers.empty())s.handlers.erase(s.handlers.begin());
        if(s.handlers.empty()){
            const auto event=events[s.step];
            if(s.busy&&(event==0x402||event==0x100002)&&++s.tries<100)s.next=kernel_.now()+10000;
            else{++s.step;s.tries=0;}
        }
    }
    if(kernel_.now()<s.next)return;
    while(s.handlers.empty()){
        if(s.step==std::size(events)){sleep_.reset();return;}
        s.handlers=kernel_.system_event_handlers(events[s.step]);s.busy=false;
        if(s.handlers.empty())++s.step;
    }
    if(!sleep_block_){
        sleep_block_=kernel_.allocate_kernel(0x140);
        if(!sleep_block_)throw psprecomp::Error("No kernel memory for a sleep's parameters");
    }
    // power+0x1C80 and +0x2388: the parameters of the two halves; word 1 of the wake half points to the wake factors.
    const auto p=sleep_block_,event=events[s.step];
    if(event==0x100){
        m.zero(p,0x140);
        m.store32(p,64);m.store32(p+4,1);m.store32(p+16,p+0x80);m.store32(p+20,p+0xa0);
        m.store32(p+0x40,56);m.store32(p+0x44,p+0x120);m.store32(p+0xa0,128);m.store32(p+0xa4,0x06060110);
    }
    const auto [entry,gp]=s.handlers.front();
    if(!kernel_.machine.has_function(entry))throw psprecomp::Error("Unprepared system event handler");
    s.call=kernel_.start_call("ScePowerMain",entry,gp,event,0,event<0x10000?p:p+0x40,16,0x1000,1);
}
void DeviceServices::pump(){
    if(sleep_)advance_sleep();
    // The syscon alarm interrupt: rtc notifies its callback with the alarm state.
    if(rtc_alarm_&&!rtc_alarmed_&&rtc_tick()>=rtc_alarm_){
        rtc_alarmed_=true;
        if(rtc_callback_)kernel_.notify(*rtc_callback_,1);
    }
    const auto now=kernel_.now();
    if(vblank_index(now)!=idle_vblank_){
        idle_vblank_=vblank_index(now);idle_now_=now;
        const bool ac=power_flags_&0x1000;
        for(unsigned i=0;i<idle_.size();++i){
            auto& s=idle_[i];
            if(!s.entry||!((idle_enabled_>>i)&1))continue;
            if(ac&&!(s.flags&0x100)){s.reset=true;s.start=now;}
            if(s.reset){
                s.reset=false;
                if(s.fired){s.fired=0;idle_calls_.push_back({s.entry,i,0,s.gp,s.argument});}
            }else if(s.fired!=1&&now-s.start>=s.threshold){
                s.fired=1;idle_calls_.push_back({s.entry,i,unsigned(now-s.start),s.gp,s.argument});
            }
        }
    }
    while(!idle_calls_.empty()){
        const auto& call=idle_calls_.front();
        if(!kernel_.machine.has_function(call.entry))throw psprecomp::Error("Unprepared idle timer callback");
        if(!kernel_.interrupt(call.entry,call.slot,call.elapsed,call.gp,call.argument))break;
        idle_calls_.pop_front();
    }
}
void DeviceServices::power_tick(unsigned type){
    for(unsigned i=0;i<idle_.size();++i){
        auto& s=idle_[i];
        if(!((type>>i)&1)&&(type||(s.flags&0x200)))continue;
        if(!s.reset){s.reset=true;s.start=idle_now_;}
    }
    kernel_.power_idle_tick=kernel_.now();
}
DeviceServices::~DeviceServices(){kernel_.power_tick=nullptr;}
unsigned DeviceServices::umd_state() const {return disc_present_?(disc_active_?0x32:0x12):1;}
DeviceServices::DeviceServices(Kernel& kernel,bool disc_present):kernel_(kernel),disc_present_(disc_present),disc_active_(disc_present) {
    auto rtc_clock=[this](bool local){
        using namespace std::chrono;
        const auto out=kernel_.arg(0);
        if(!kernel_.memory.contains(out,16)){kernel_.result(0x800200d3);return;}
        const auto now=system_clock::now();
        const auto whole=floor<seconds>(now);
        // Firmware sets the registry time zone with sceRtcSetConf; direct game
        // sessions without it follow the host zone the HLE registry reports.
        const bool host_local=local&&!rtc_conf_;
        const int offset=local?(rtc_conf_?int((*rtc_conf_)[2]+(*rtc_conf_)[3]):0):int(kernel_.arg(1));
        const auto stamp=system_clock::to_time_t(whole+minutes(offset));
        std::tm date{};
#ifdef _WIN32
        const bool ok=(host_local?localtime_s(&date,&stamp):gmtime_s(&date,&stamp))==0;
#else
        const bool ok=(host_local?localtime_r(&stamp,&date):gmtime_r(&stamp,&date))!=nullptr;
#endif
        if(!ok)throw psprecomp::Error("Unsupported RTC calendar range");
        const int parts[]={date.tm_year+1900,date.tm_mon+1,date.tm_mday,date.tm_hour,date.tm_min,date.tm_sec};
        for(unsigned i=0;i<6;++i)kernel_.memory.store16(out+2*i,static_cast<unsigned short>(parts[i]));
        kernel_.memory.store32(out+12,static_cast<unsigned>(duration_cast<microseconds>(now-whole).count()));
        kernel_.result(0);
    };
    kernel.bind("sceRtc",0x4CFA57B0,"sceRtcGetCurrentClock",[rtc_clock]{rtc_clock(false);});
    kernel.bind("sceRtc",0xE7C27D1B,"sceRtcGetCurrentClockLocalTime",[rtc_clock]{rtc_clock(true);});
    kernel.bind("sceRtc_driver",0xDFF30673,"sceRtcSetConf",[this]{
        rtc_conf_={kernel_.arg(0),kernel_.arg(1),kernel_.arg(2),kernel_.arg(3)};kernel_.result(0);
    });
    // rtc+0xE54: one callback slot. Registration notifies it at once with the alarm state.
    kernel.bind("sceRtc",0xFB3B18CD,"sceRtcRegisterCallback",[this]{
        const auto callback=kernel_.arg(0);
        if(!kernel_.has_callback(callback)){kernel_.result(0x80000100);return;}
        if(rtc_callback_){kernel_.result(0x80000020);return;}
        rtc_callback_=callback;kernel_.notify(callback,rtc_alarmed_);kernel_.result(0);
    });
    // rtc+0xD5C: the armed alarm tick (0 when none was set).
    kernel.bind("sceRtc",0xC2DDBEB5,"sceRtcGetAlarmTick",[this]{
        const auto out=kernel_.arg(0);
        if(!out){kernel_.result(0x80000103);return;}
        if(!kernel_.memory.contains(out,8)){kernel_.result(0x80000023);return;}
        kernel_.memory.store32(out,unsigned(rtc_alarm_));kernel_.memory.store32(out+4,unsigned(rtc_alarm_>>32));kernel_.result(0);
    });
    kernel.bind("sceRtc",0x6A676D2D,"sceRtcUnregisterCallback",[this]{
        if(!rtc_callback_||*rtc_callback_!=kernel_.arg(0)){kernel_.result(0x80000025);return;}
        rtc_callback_.reset();kernel_.result(0);
    });
    // rtc+0xB28: NULL or 0 disarms. Kernel callers may arm a past tick (the syscon
    // alarm then fires at once); user callers must stay within [now, now+1 day].
    auto set_alarm=[this](bool user){
        const auto in=kernel_.arg(0);
        if(in&&!kernel_.memory.contains(in,8)){kernel_.result(0x80000023);return;}
        const std::uint64_t tick=in?kernel_.memory.load32(in)|std::uint64_t(kernel_.memory.load32(in+4))<<32:0;
        if(tick&&user){
            const auto now=rtc_tick();
            if(tick<now||tick-now>0x141dd75fffull){kernel_.result(0x800001fe);return;}
        }
        rtc_alarm_=tick;rtc_alarmed_=false;kernel_.result(0);
    };
    kernel.bind("sceRtc",0x7D1FBED3,"sceRtcSetAlarmTick",[set_alarm]{set_alarm(true);});
    kernel.bind("sceRtc_driver",0xE09880CF,"sceRtcSetAlarmTick",[set_alarm]{set_alarm(false);});
    // rtc+0xDA0: set once the armed tick has passed (the syscon alarm line).
    kernel.bind("sceRtc",0x81FCDA34,"sceRtcIsAlarmed",[this]{kernel_.result(rtc_alarmed_);});
    kernel.bind("sceRtc",0x3F7AD767,"sceRtcGetCurrentTick",[this]{
        const auto out=kernel_.arg(0);
        if(!kernel_.memory.contains(out,8)){kernel_.result(0x800200d3);return;}
        const auto ticks=rtc_tick();
        kernel_.memory.store32(out,unsigned(ticks));
        kernel_.memory.store32(out+4,unsigned(ticks>>32));
        kernel_.result(0);
    });
    // rtc+0x1D74 and +0x16F8 check the user pointers like every rtc user export (kernel addresses give
    // 0x80000023); unmapped user addresses fault on hardware.
    auto rtc_pointers=[this](std::initializer_list<unsigned> addresses){
        for(const auto address:addresses){
            if(address&0x80000000){kernel_.result(0x80000023);return false;}
            if(!kernel_.memory.contains(address,8))throw psprecomp::Error("sceRtc pointer outside guest memory");
        }
        return true;
    };
    auto load_tick=[this](unsigned address){return kernel_.memory.load32(address)|std::uint64_t(kernel_.memory.load32(address+4))<<32;};
    // wlan+0x3C58 reports the physical WLAN switch (its state word equals 1 when on). psp-native has no wireless
    // device, so the console's switch is off and games take their own "WLAN switch is off" path.
    kernel.bind("sceWlanDrv",0xD7763699,"sceWlanGetSwitchState",[this]{kernel_.result(0);});
    // wlan+0x944: the MAC address of IdStorage leaf 0x44; a failed lookup clears it and is returned.
    kernel.bind("sceWlanDrv",0x0C622081,"sceWlanGetEtherAddr",[this]{
        const auto out=kernel_.arg(0);
        if((out|(out+8))&0x80000000){kernel_.result(0x80410d13);return;}
        if(!kernel_.memory.contains(out,6))throw psprecomp::Error("WLAN address outside guest memory");
        const auto status=read_idstorage_leaf(0x44,out,0,6);
        if(status)kernel_.memory.zero(out,6);
        kernel_.result(status);
    });
    // wlan.prx+0x17664/+0x177EC: without an attached device there is no pending work and no interface counters.
    kernel.bind("sceWlanDrv_driver",0x2519EAA7,"sceWlanDrv_driver_2519EAA7",[this]{kernel_.result(0);});
    kernel.bind("sceWlanDrv_driver",0xB6A9700D,"sceWlanDrv_driver_B6A9700D",[this]{
        const auto first=kernel_.arg(0),second=kernel_.arg(1);
        if(!first||!second){kernel_.result(0x80410003);return;}
        kernel_.memory.store32(first,0);kernel_.memory.store32(second,0);kernel_.result(0);
    });
    // wlan.prx+0x3E4C keeps a receive setting with zero low bits; +0x6C0 refuses to attach with the switch off, and
    // +0x834 then has nothing to detach.
    kernel.bind("sceWlanDrv_lib",0x8D5F551B,"sceWlanDrv_lib_8D5F551B",[this]{
        kernel_.result(kernel_.arg(0)&0xffffff?0x80410d83:0);
    });
    kernel.bind("sceWlanDrv_lib",0x482CAE9A,"sceWlanDevAttach",[this]{kernel_.result(0x80410d0c);});
    kernel.bind("sceWlanDrv_lib",0xC9A8CAB7,"sceWlanDevDetach",[this]{kernel_.result(0);});
    // sysmem+0xF754/+0xF794/+0xF7F0 forward to the handlers rtc registers (rtc+0x3C04/+0x3C24/+0x3B40) after
    // rejecting kernel pointers from user mode (time returns 0, gettimeofday 1). clock is the low word of the
    // current tick; time the UTC seconds since 1970; gettimeofday only the UTC time of day, tz zeroed.
    kernel.bind("UtilsForUser",0x91E4F6A7,"sceKernelLibcClock",[this]{kernel_.result(static_cast<unsigned>(rtc_tick()));});
    kernel.bind("UtilsForUser",0x27CC57F0,"sceKernelLibcTime",[this]{
        const auto out=kernel_.arg(0);if(out&0x80000000){kernel_.result(0);return;}
        if(out&&!kernel_.memory.contains(out,4))throw psprecomp::Error("sceKernelLibcTime pointer outside guest memory");
        constexpr std::uint64_t unix_epoch=62135596800ull;  // seconds from 0001-01-01 to 1970-01-01
        const auto seconds=static_cast<unsigned>(rtc_tick()/1000000-unix_epoch);
        if(out)kernel_.memory.store32(out,seconds);
        kernel_.result(seconds);
    });
    kernel.bind("UtilsForUser",0x71EC4271,"sceKernelLibcGettimeofday",[this]{
        const auto tv=kernel_.arg(0),tz=kernel_.arg(1);if((tv|tz)&0x80000000){kernel_.result(1);return;}
        if((tv&&!kernel_.memory.contains(tv,8))||(tz&&!kernel_.memory.contains(tz,8)))throw psprecomp::Error("sceKernelLibcGettimeofday pointer outside guest memory");
        const auto tick=rtc_tick();
        if(tv){kernel_.memory.store32(tv,static_cast<unsigned>(tick/1000000%86400));kernel_.memory.store32(tv+4,static_cast<unsigned>(tick%1000000));}
        if(tz){kernel_.memory.store32(tz,0);kernel_.memory.store32(tz+4,0);}
        kernel_.result(0);
    });
    // rtc+0x2968 compares the two ticks without checking the pointers: -1, 0 or 1 for first <, ==, > second.
    kernel.bind("sceRtc",0x9ED0AE87,"sceRtcCompareTick",[this,load_tick]{
        const auto first=load_tick(kernel_.arg(0)),second=load_tick(kernel_.arg(1));
        kernel_.result(first<second?UINT32_MAX:first>second?1u:0u);
    });
    // rtc+0x1D74: microseconds since 0001-01-01 into the proleptic Gregorian fields; every tick is accepted.
    auto store_date=[this](unsigned date,std::uint64_t value){
        const auto micro=value%1000000,seconds=value/1000000;
        // Days since 0001-01-01 to the civil date (days-from-civil inverse, March-based years).
        const std::int64_t z=std::int64_t(seconds/86400)+306,era=z/146097,doe=z-era*146097;
        const std::int64_t yoe=(doe-doe/1460+doe/36524-doe/146096)/365,doy=doe-(365*yoe+yoe/4-yoe/100),mp=(5*doy+2)/153;
        const unsigned day=unsigned(doy-(153*mp+2)/5+1),month=unsigned(mp<10?mp+3:mp-9);
        const auto year=std::uint64_t(yoe+era*400+(month<=2?1:0));
        const unsigned parts[]={unsigned(year),month,day,unsigned(seconds/3600%24),unsigned(seconds/60%60),unsigned(seconds%60)};
        for(unsigned i=0;i<6;++i)kernel_.memory.store16(date+2*i,static_cast<unsigned short>(parts[i]));
        kernel_.memory.store32(date+12,unsigned(micro));
    };
    kernel.bind("sceRtc",0x7ED29E40,"sceRtcSetTick",[this,rtc_pointers,load_tick,store_date]{
        const auto date=kernel_.arg(0),tick=kernel_.arg(1);
        if(!rtc_pointers({date,tick}))return;
        store_date(date,load_tick(tick));kernel_.result(0);
    });
    // rtc+0x20B0: the inverse of sceRtcSetTick. Only the year is validated; the month is clamped to 1-12 and the
    // other fields are added up as they are.
    auto date_tick=[this](unsigned date)->std::optional<std::uint64_t>{
        if(!kernel_.memory.contains(date,16))throw psprecomp::Error("sceRtc pointer outside guest memory");
        const int year=kernel_.memory.load16(date),day=kernel_.memory.load16(date+4);
        const unsigned month=std::clamp<unsigned>(kernel_.memory.load16(date+2),1,12);
        if(year<1||year>9999)return {};
        // Days from 0001-01-01 (days-from-civil, March-based years).
        const std::int64_t y=std::int64_t(year)-(month<=2),era=y/400,yoe=y-era*400;
        const std::int64_t doy=(153*(month>2?month-3:month+9)+2)/5+day-1,doe=yoe*365+yoe/4-yoe/100+doy;
        const auto days=std::uint64_t(era*146097+doe-306);
        return ((days*86400+kernel_.memory.load16(date+6)*3600ull+kernel_.memory.load16(date+8)*60ull+kernel_.memory.load16(date+10))*1000000ull)
            +kernel_.memory.load32(date+12);
    };
    kernel.bind("sceRtc",0x6FF40ACC,"sceRtcGetTick",[this,rtc_pointers,date_tick]{
        const auto date=kernel_.arg(0),tick=kernel_.arg(1);
        if(!rtc_pointers({date,tick}))return;
        const auto value=date_tick(date);
        if(!value){kernel_.result(0x800001fe);return;}
        kernel_.memory.store32(tick,unsigned(*value));kernel_.memory.store32(tick+4,unsigned(*value>>32));
        kernel_.result(0);
    });
    // rtc+0x1C3C/+0x1B34/+0x1A14: a date as seconds since 1970 in 32 or 64 bits, or as 100 ns units since 1601. An
    // earlier date gives 0 and a 32-bit overflow 0x7fffffff, both with an error; the output pointer is optional.
    constexpr std::uint64_t unix_ticks=62135596800ull*1000000ull;
    struct DateFormat {unsigned nid;const char* name;std::uint64_t epoch,multiply,divide;bool wide;};
    for(const auto format:{DateFormat{0x27C4594C,"sceRtcGetTime_t",unix_ticks,1,1000000,false},
            {0xE1C93E47,"sceRtcGetTime64_t",unix_ticks,1,1000000,true},
            {0xCF561893,"sceRtcGetWin32FileTime",50491123200ull*1000000ull,10,1,true}})
        kernel.bind("sceRtc",format.nid,format.name,[this,date_tick,format]{
            const auto date=kernel_.arg(0),out=kernel_.arg(1);
            if((date|out)&0x80000000){kernel_.result(0x80000023);return;}
            if(out&&!kernel_.memory.contains(out,format.wide?8:4))throw psprecomp::Error("sceRtc pointer outside guest memory");
            const auto tick=date_tick(date);
            // The firmware ignores this error and converts an uninitialised stack value.
            if(!tick)throw psprecomp::Error("sceRtc conversion of an invalid year is undefined");
            auto value=*tick<format.epoch?0:(*tick-format.epoch)*format.multiply/format.divide;
            bool valid=*tick>=format.epoch;
            if(!format.wide&&value>0x7fffffff){value=0x7fffffff;valid=false;}
            if(out){
                kernel_.memory.store32(out,unsigned(value));
                if(format.wide)kernel_.memory.store32(out+4,unsigned(value>>32));
            }
            kernel_.result(valid?0:0x800001fe);
        });
    // rtc+0x2778/+0x26DC: seconds since 1970 into the date fields; the 64-bit value is in $a2/$a3.
    for(const bool wide:{false,true})
        kernel.bind("sceRtc",wide?0x1909C99Bu:0x3A807CC8u,wide?"sceRtcSetTime64_t":"sceRtcSetTime_t",[this,store_date,wide]{
            const auto date=kernel_.arg(0);
            if(date&0x80000000){kernel_.result(0x80000023);return;}
            if(!kernel_.memory.contains(date,16))throw psprecomp::Error("sceRtc pointer outside guest memory");
            const auto seconds=wide?kernel_.arg(2)|std::uint64_t(kernel_.arg(3))<<32:std::uint64_t(kernel_.arg(1));
            store_date(date,seconds*1000000ull+unix_ticks);kernel_.result(0);
        });
    // rtc+0x1938: the FAT date and time; years outside 1980-2107 give the nearest limit and -1.
    kernel.bind("sceRtc",0x36075567,"sceRtcGetDosTime",[this]{
        const auto date=kernel_.arg(0),out=kernel_.arg(1);
        if((date|out)&0x80000000){kernel_.result(0x80000023);return;}
        auto& mem=kernel_.memory;
        if(!mem.contains(date,16)||(out&&!mem.contains(out,4)))throw psprecomp::Error("sceRtc pointer outside guest memory");
        const unsigned year=mem.load16(date);
        const bool valid=year>=1980&&year<2108;
        const unsigned packed=year<1980?0:!valid?0xff9fbf7d:((year-1980)<<25)|((mem.load16(date+2)&15u)<<21)|((mem.load16(date+4)&31u)<<16)
            |((mem.load16(date+6)&31u)<<11)|((mem.load16(date+8)&63u)<<5)|((mem.load16(date+10)>>1)&31u);
        if(out)mem.store32(out,packed);
        kernel_.result(valid?0:UINT32_MAX);
    });
    // rtc+0x2798..+0x2978: destination, source tick and a signed amount, 64-bit in $a2/$a3 up to minutes, 32-bit above.
    auto store_tick=[this](unsigned address,std::uint64_t value){
        kernel_.memory.store32(address,unsigned(value));kernel_.memory.store32(address+4,unsigned(value>>32));
    };
    struct TickUnit {unsigned nid;const char* name;std::uint64_t scale;bool wide;};
    for(const auto unit:{TickUnit{0x44F45E05,"sceRtcTickAddTicks",1,true},{0x26D25A5D,"sceRtcTickAddMicroseconds",1,true},
            {0xF2A4AFE5,"sceRtcTickAddSeconds",1000000,true},{0xE6605BCA,"sceRtcTickAddMinutes",60000000,true},
            {0x26D7A24A,"sceRtcTickAddHours",3600000000ull,false},{0xE51B4B7A,"sceRtcTickAddDays",86400000000ull,false},
            {0xCF3A2CA8,"sceRtcTickAddWeeks",604800000000ull,false}})
        kernel.bind("sceRtc",unit.nid,unit.name,[this,rtc_pointers,load_tick,store_tick,unit]{
            const auto out=kernel_.arg(0),in=kernel_.arg(1);
            if(!rtc_pointers({out,in}))return;
            const auto amount=unit.wide?kernel_.arg(2)|std::uint64_t(kernel_.arg(3))<<32
                                       :static_cast<std::uint64_t>(std::int64_t(static_cast<int>(kernel_.arg(2))));
            store_tick(out,load_tick(in)+amount*unit.scale);kernel_.result(0);
        });
    // rtc+0x2354/+0x2450: the day is clamped to the target month.
    for(const bool years:{false,true})
        kernel.bind("sceRtc",years?0x42842C77u:0xDBF74F1Bu,years?"sceRtcTickAddYears":"sceRtcTickAddMonths",[this,rtc_pointers,load_tick,store_tick,years]{
            const auto out=kernel_.arg(0),in=kernel_.arg(1);
            if(!rtc_pointers({out,in}))return;
            using namespace std::chrono;
            constexpr auto epoch=sys_days{year{1}/1/1}.time_since_epoch().count();
            constexpr std::uint64_t day_ticks=86400000000ull;
            const auto tick=load_tick(in);const auto amount=static_cast<int>(kernel_.arg(2));
            if(tick>=3652059*day_ticks||amount<-120000||amount>120000)throw psprecomp::Error("RTC date outside the calendar is unsupported");
            const year_month_day from{sys_days{days{epoch+std::int64_t(tick/day_ticks)}}};
            const auto month=from.year()/from.month()+months{years?12*amount:amount};
            if(!month.ok()||month.year()<year{1}||month.year()>year{9999})throw psprecomp::Error("RTC date outside the calendar is unsupported");
            const auto last=year_month_day_last{month.year(),month_day_last{month.month()}}.day();
            const auto date=sys_days{month/std::min(from.day(),last)}.time_since_epoch().count()-epoch;
            store_tick(out,std::uint64_t(date)*day_ticks+tick%day_ticks);kernel_.result(0);
        });
    // rtc+0x250C: 0 is Sunday.
    kernel.bind("sceRtc",0x57726BC1,"sceRtcGetDayOfWeek",[this]{
        const std::chrono::year_month_day date{std::chrono::year{static_cast<int>(kernel_.arg(0))},std::chrono::month{kernel_.arg(1)},std::chrono::day{kernel_.arg(2)}};
        if(!date.ok())throw psprecomp::Error("sceRtcGetDayOfWeek: date outside the calendar is unsupported");
        kernel_.result(std::chrono::weekday{std::chrono::sys_days{date}}.c_encoding());
    });
    kernel.bind("sceRtc",0x42307A17,"sceRtcIsLeapYear",[this]{
        const auto year=static_cast<int>(kernel_.arg(0));
        kernel_.result(year<=0?0x800001ff:std::chrono::year{year}.is_leap());
    });
    // rtc+0x2500 and +0x1660: ticks per second, and a clock that setting the date does not move.
    kernel.bind("sceRtc",0xC41C2853,"sceRtcGetTickResolution",[this]{kernel_.result(1000000);});
    kernel.bind("sceRtc",0x011F03C1,"sceRtcGetAccumulativeTime",[this]{kernel_.result(kernel_.now());});
    // rtc+0x16F8: sceRtcTickAddMinutes(local, utc, time zone + daylight saving minutes from sceRtcSetConf);
    // +0x1734 subtracts them.
    for(const bool to_utc:{false,true})
    kernel.bind("sceRtc",to_utc?0x779242A2u:0x34885E0Du,to_utc?"sceRtcConvertLocalTimeToUTC":"sceRtcConvertUtcToLocalTime",[this,rtc_pointers,load_tick,to_utc]{
        const auto utc=kernel_.arg(0),local=kernel_.arg(1);
        if(!rtc_pointers({local,utc}))return;
        const auto value=load_tick(utc);
        std::int64_t minutes=0;
        if(rtc_conf_)minutes=std::int64_t(std::int32_t((*rtc_conf_)[2]+(*rtc_conf_)[3]));
        else{
            // Without the firmware's sceRtcSetConf, direct game sessions follow the host zone.
            constexpr std::uint64_t unix_epoch=62135596800ull*1000000ull;
            const auto stamp=static_cast<std::time_t>((std::int64_t(value)-std::int64_t(unix_epoch))/1000000);
            std::tm utc_date{},local_date{};
#ifdef _WIN32
            const bool ok=gmtime_s(&utc_date,&stamp)==0&&localtime_s(&local_date,&stamp)==0;
            const auto utc_seconds=_mkgmtime(&utc_date),local_seconds=_mkgmtime(&local_date);
#else
            const bool ok=gmtime_r(&stamp,&utc_date)&&localtime_r(&stamp,&local_date);
            const auto utc_seconds=timegm(&utc_date),local_seconds=timegm(&local_date);
#endif
            if(!ok)throw psprecomp::Error("Unsupported RTC calendar range");
            minutes=(local_seconds-utc_seconds)/60;
        }
        const auto result=value+std::uint64_t((to_utc?-minutes:minutes)*60000000);
        kernel_.memory.store32(local,unsigned(result));kernel_.memory.store32(local+4,unsigned(result>>32));
        kernel_.result(0);
    });
    // sysmem+0x8F44 (vshbridge+0xAC0 passes it on): strncpy of the disc id (13 bytes to +0x44), a1 to +0x54,
    // a2 (10 bytes to +0xB4), a3 (7 bytes to +0xC4), t0/t1 to +0xD4/+0xD8 and t2 (7 bytes to +0x58), each
    // terminated, an empty string for a null pointer; flag bit 8 (+0x04) is set unless all are absent.
    kernel.bind("SysMemForKernel",0xEF29061C,"sceKernelGetGameInfo",[this]{kernel_.result(kernel_.game_info());});
    kernel.bind("SysMemForKernel",0x807179E7,"sceKernelSetGameInfo",[this]{
        auto& m=kernel_.memory;
        const auto disc=kernel_.arg(0),value=kernel_.arg(1),a2=kernel_.arg(2),a3=kernel_.arg(3),t2=kernel_.arg(6);
        const auto info=kernel_.game_info();
        auto copy=[&](unsigned source,unsigned offset,unsigned length){
            for(unsigned i=0;i<=length;++i)m.store8(info+offset+i,0);
            if(!source)return;
            for(unsigned i=0;i<length;++i){const auto c=m.load8(source+i);m.store8(info+offset+i,c);if(!c)break;}
        };
        copy(disc,0x44,13);m.store32(info+0x54,value);copy(a2,0xb4,10);copy(a3,0xc4,7);
        m.store32(info+0xd4,kernel_.arg(4));m.store32(info+0xd8,kernel_.arg(5));copy(t2,0x58,7);
        const auto flags=m.load32(info+4);
        m.store32(info+4,(!disc&&!value&&!(a2|a3|t2))?flags&~0x100u:flags|0x100u);
        kernel_.result(0);
    });
    // sysmem+0x9794: the UMD Cache setting, which the browser offers on a console with 64 MiB, for the game's start.
    // The firmware's umdcache.prx only shortens reads of the disc, which this runtime already serves from a file.
    kernel.bind("SysMemForKernel",0x1404C1AA,"SysMemForKernel_1404C1AA",[this]{
        auto& m=kernel_.memory;const auto info=kernel_.game_info();
        m.store32(info+0x60,kernel_.arg(0));m.store32(info+4,m.load32(info+4)|0x200u);kernel_.result(0);
    });
    kernel.bind("SysMemForKernel",0x07C586A1,"sceKernelGetModel",[this]{
        kernel_.result(kernel_.profile.model);
    });
    kernel.bind("KDebugForKernel",0x47570AC5,"sceKernelIsToolMode",[this]{kernel_.result(0);});
    // sysmem+0xFCBC/+0xFCE4: DVD mode needs a development-tool DIP switch (low word bit 28 or 30) and the
    // dipsw flag at +0x8D2; a retail console's switches are clear, so it is in UMD mode.
    kernel.bind("KDebugForKernel",0x27B23800,"sceKernelIsUMDMode",[this]{kernel_.result(1);});
    kernel.bind("KDebugForKernel",0xB41E2430,"sceKernelIsDVDMode",[this]{kernel_.result(0);});
    // mediaman+0xEE0 stores the mode and leaves $v0 as the caller had it.
    kernel.bind("sceUmd",0x816E656B,"sceUmdSetSuspendResumeMode",[this]{umd_resume_mode_=kernel_.arg(0);});
    kernel.bind("KDebugForKernel",0xB41E2430,"sceKernelIsDVDMode",[this]{kernel_.result(0);});
    // 6.61 openpsid+0x2B0 checks both endpoints before reading IdStorage.
    // At +0x18C and +0x1A8 a failed lookup of both copies of either leaf
    // returns 0xC0520002. The caller buffer is written only on success.
    auto open_psid=[this]{
        const auto out=kernel_.arg(0);
        if(kernel_.user_level()!=8&&((out|(out+16u))&0x80000000u)){
            kernel_.result(0x80000023);return;
        }
        for(const auto key:{0x101u,0x102u}){
            if(!idstorage_.contains(key)&&!idstorage_.contains(key+0x20)){
                kernel_.result(0xC0520002);return;
            }
        }
        throw psprecomp::Error("OpenPSID with original identity data needs verified hardware support");
    };
    for(const auto* library:{"sceOpenPSID","sceOpenPSID_driver"})
        kernel.bind(library,0xC69BEBCE,"sceOpenPSIDGetOpenPSID",open_psid);
    // openpsid+0x3B4: the same identity for the network library, whose only defined kind is 1.
    kernel.bind("sceOpenPSID_driver",0x19D579F0,"sceOpenPSID_driver_19D579F0",[this,open_psid]{
        if(kernel_.arg(1)!=1){kernel_.result(0x80000004);return;}
        open_psid();
    });
    // Without an imported IdStorage the logical console has no factory NAND area: it reports itself
    // unformatted, so certificate/region readers such as chkreg take their original error paths.
    kernel.bind("sceIdStorage_driver",0xFEFA40C2,"sceIdStorageIsFormatted",[this]{kernel_.result(idstorage_.empty()?0:1);});
    kernel.bind("sceIdStorage_driver",0xEB830733,"sceIdStorageGetLeafSize",[this]{kernel_.result(0x200);});
    // idstorage+0x1914: key and range checks, the format check, then the leaf (+0x8E4) or a slice of it.
    kernel.bind("sceIdStorage_driver",0x6FE062D1,"sceIdStorageLookup",[this]{
        const auto key=kernel_.arg(0)&0xffff,offset=kernel_.arg(1),size=kernel_.arg(3);
        if(key>0xffef){kernel_.result(0x80000100);return;}
        if(offset>=0x200||offset+size>0x200){kernel_.result(0x800001fe);return;}
        kernel_.result(read_idstorage_leaf(key,kernel_.arg(2),offset,size));
    });
    // idstorage+0x8E4: key check, the unformatted error, then the 512-byte leaf.
    kernel.bind("sceIdStorage_driver",0xEB00C509,"sceIdStorageReadLeaf",[this]{
        const auto key=kernel_.arg(0)&0xffff;
        kernel_.result(key>0xffef?0x80000100:read_idstorage_leaf(key,kernel_.arg(1),0,0x200));
    });
    // sysmem+0x9838 copies 8 bytes (or zeroes them for NULL) into a sysmem record
    // and sets its bit 0x80000; impose publishes its suspend parameters there.
    kernel.bind("SysMemForKernel",0x2A8B8B2D,"SysMemForKernel_2A8B8B2D",[this]{
        const auto in=kernel_.arg(0);
        if(in&&!kernel_.memory.contains(in,8))throw psprecomp::Error("Invalid SysMemForKernel_2A8B8B2D record");
        impose_record_={in?kernel_.memory.load32(in):0,in?kernel_.memory.load32(in+4):0};
        kernel_.result(0);
    });
    // Only POPS/ISO image boots publish a disc image descriptor; UMD and flash boots have none.
    kernel.bind("InitForKernel",0xA18A4A8B,"sceKernelInitDiscImage",[this]{kernel_.result(0);});
    // No headphone, remote or microphone accessory is attached to the host console.
    for(const auto [nid,name]:{std::pair{0x71B5FB67u,"sceHprmGetHpDetect"},{0x7E69EDA4u,"sceHprmIsHeadphoneExist"},
                               {0x208DB1BDu,"sceHprmIsRemoteExist"}})
        kernel.bind("sceHprm",nid,name,[this]{kernel_.result(0);});
    // hpremote_03g+0x1C7C answers user callers 1 for the built-in microphone; kernel callers, and everyone on the
    // earlier models, get whether an accessory brought one.
    for(const auto& [library,nid]:{std::pair{"sceHprm",0x219C58F1u},{"sceHprm_driver",0xAD158331u}})
        kernel.bind(library,nid,"sceHprmIsMicrophoneExist",[this]{kernel_.result(kernel_.profile.microphone&&kernel_.user_level()!=8?1:0);});
    if(disc_present){
        kernel.application_type=0x200;
        kernel.bind("InitForKernel",0x7233B5BC,"sceKernelApplicationType",[this]{kernel_.result(kernel_.application_type);});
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
    // sysmem+0x1DC0/+0x1DE0 forward to a debug GPIO handler (+0 GPI, +8 GPO with its mask at +0xC) and return 0
    // while none is registered, as on retail consoles; no module of this generation registers one.
    for(const auto* library:{"UtilsForUser","UtilsForKernel"}){
        kernel.bind(library,0x37FB5C42,"sceKernelGetGPI",[this]{kernel_.result(0);});
        kernel.bind(library,0x6AD345D7,"sceKernelSetGPO",[this]{kernel_.result(0);});
    }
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
    // Power supply state matches power_flags_: AC adapter online, battery present,
    // fully charged (100%) and therefore not charging. Kernel drivers reach these
    // through the driver NIDs that power_01g exports at the same code addresses.
    auto supply=[&](unsigned nid,const char* name,std::function<unsigned()> value){
        kernel.bind("scePower",nid,name,[this,value]{kernel_.result(value());});
    };
    supply(0x0AFD0D8B,"scePowerIsBatteryExist",[this]{return (power_flags_&0x80)?1u:0u;});
    supply(0x87440F5E,"scePowerIsPowerOnline",[this]{return (power_flags_&0x1000)?1u:0u;});
    supply(0x1E490401,"scePowerIsBatteryCharging",[]{return 0u;});
    supply(0xD3075926,"scePowerIsLowBattery",[]{return 0u;});
    // power_01g+0x582C: never while sceSysconIsAcSupplied reports the adapter; on battery it compares
    // the remaining charge with the suspend threshold.
    supply(0x78A1A796,"scePowerIsSuspendRequired",[this]{
        if(!(power_flags_&0x1000))throw psprecomp::Error("scePowerIsSuspendRequired on battery is not modelled");
        return 0u;
    });
    // power_01g+0x5910 estimates the minutes left only on battery; on the adapter there is no estimate.
    supply(0x8EFB3FA2,"scePowerGetBatteryLifeTime",[this]{
        if(!(power_flags_&0x1000))throw psprecomp::Error("scePowerGetBatteryLifeTime on battery is not modelled");
        return 0u;
    });
    // power_01g+0x5774: 0 is present and not charging, as this battery stays full on the adapter.
    supply(0xB4432BC8,"scePowerGetBatteryChargingStatus",[this]{return (power_flags_&0x80)?0u:0x802b0100u;});
    // power_01g+0x3088: microseconds since the slot's last activity and those left to its threshold.
    kernel.bind("scePower",0xEDC13FE5,"scePowerGetIdleTimer",[this]{
        const auto slot=kernel_.arg(0),elapsed_out=kernel_.arg(1),left_out=kernel_.arg(2);
        if(slot>=idle_.size()){kernel_.result(0x80000102);return;}
        for(const auto out:{elapsed_out,left_out})if(out&&!kernel_.memory.contains(out,8)){kernel_.result(0x80000023);return;}
        const std::uint64_t elapsed=kernel_.now()-idle_[slot].start,left=idle_[slot].threshold-elapsed;
        if(elapsed_out){kernel_.memory.store32(elapsed_out,static_cast<unsigned>(elapsed));kernel_.memory.store32(elapsed_out+4,static_cast<unsigned>(elapsed>>32));}
        if(left_out){kernel_.memory.store32(left_out,static_cast<unsigned>(left));kernel_.memory.store32(left_out+4,static_cast<unsigned>(left>>32));}
        kernel_.result(static_cast<unsigned>(elapsed));
    });
    // power+0x52C8: whether the console charges over USB. A PSP-1000 cannot; for the board revisions of a PSP-2000
    // power+0x15C takes bit 1 of byte 53 of its IdStorage key 4, which reads as zero without that key.
    kernel.bind("scePower_driver",0x5F5006D2,"scePower_driver_5F5006D2",[this]{
        const auto leaf=idstorage_.find(4);
        kernel_.result(kernel_.profile.model&&leaf!=idstorage_.end()&&(leaf->second[53]&2)?1:0);
    });
    supply(0x2085D15D,"scePowerGetBatteryLifePercent",[this]{return power_flags_&0x7f;});
    // power_01g: level 4 on AC, 3 on battery; the per-unit limit applies only while WLAN is active.
    supply(0x442BFBAC,"scePowerGetBacklightMaximum",[this]{return (power_flags_&0x1000)?4u:3u;});
    supply(0xFEE03A2F,"scePowerGetCpuClockFrequency",[this]{return kernel_.cpu_mhz;});
    supply(0xFDB5BFE9,"scePowerGetCpuClockFrequencyInt",[this]{return kernel_.cpu_mhz;});
    supply(0x478FE6F5,"scePowerGetBusClockFrequency",[this]{return kernel_.bus_mhz;});
    supply(0xBD681969,"scePowerGetBusClockFrequencyInt",[this]{return kernel_.bus_mhz;});
    supply(0xEA382A27,"scePowerGetPllClockFrequencyInt",[this]{return kernel_.pll_mhz;});
    auto power=[&](unsigned nid,const char* name,std::function<void()> function){
        if(nid==0x3E0271D3||nid==0xA14F40B2||nid==0xA569E425||nid==0xEADB1BD7||nid==0x3AEE7261)
            kernel.bind("sceSuspendForKernel",nid,name,function);
        kernel.bind("sceSuspendForUser",nid,name,std::move(function));
    };
    // power+0x2E0C: a word handed to the suspend path (power+0x1AE8 copies it into the
    // sleep parameters); suspend itself is not emulated, so it is only kept.
    // power+0x2CA0: returns and clears the pending power-switch request word. Nothing
    // in this runtime posts one (the switch thread is not modelled), so it stays 0.
    kernel.bind("scePower",0xDB62C9CF,"scePowerCancelRequest",[this]{kernel_.result(std::exchange(power_request_,0u));});
    kernel.bind("scePower",0x7FA406DD,"scePowerIsRequest",[this]{kernel_.result(power_request_);});
    kernel.bind("scePower_driver",0xBA566CD0,"scePower_driver_BA566CD0",[this]{power_suspend_word_=kernel_.arg(0);kernel_.result(0);});
    // power+0x3080: asks the power thread to pause the game (impose's Pause Game) and answers 0 at once. This host
    // cannot store a paused game, so the console wakes as soon as its drivers are ready to sleep.
    kernel.bind("scePower_driver",0xD79B0122,"scePower_driver_D79B0122",[this]{
        if(!sleep_){
            std::cout<<"Pausing a game is not supported: the console wakes at once and the game goes on"<<std::endl;
            sleep_=Sleep{};
        }
        kernel_.result(0);
    });
    kernel.bind("scePower_driver",0x1BA2FCAE,"scePowerSetIdleCallback",[this]{
        const auto slot=kernel_.arg(0);
        if(slot>=idle_.size()){kernel_.result(0x80000102);return;}
        auto& s=idle_[slot];
        if(kernel_.arg(4)&&s.entry){kernel_.result(0x80000020);return;}
        s={kernel_.arg(1),kernel_.arg(4),kernel_.machine.cpu().gpr[28],kernel_.arg(5),false,-1,
           kernel_.now(),std::uint64_t(kernel_.arg(2))|(std::uint64_t(kernel_.arg(3))<<32)};
        kernel_.result(0);
    });
    // power+0x2F94: every slot named by a type bit, or with type 0 every slot without flag 0x200,
    // restarts its idle time unless a restart is already pending; no type is rejected.
    kernel_.power_tick=[this](unsigned type){power_tick(type);};
    kernel.bind("scePower",0xEFD3C963,"scePowerTick",[this]{power_tick(kernel_.arg(0));kernel_.result(0);});
    auto idle_enable=[this](bool enable){
        const auto slot=kernel_.arg(0);
        if(slot>=idle_.size()){kernel_.result(0x80000102);return;}
        const auto previous=(idle_enabled_>>slot)&1;
        idle_enabled_=enable?idle_enabled_|(1u<<slot):idle_enabled_&~(1u<<slot);
        kernel_.result(previous);
    };
    kernel.bind("scePower",0x7F30B3B1,"scePowerIdleTimerEnable",[idle_enable]{idle_enable(true);});
    kernel.bind("scePower",0x972CE941,"scePowerIdleTimerDisable",[idle_enable]{idle_enable(false);});
    // sysmem+0xCC7C calls entry +4 of the handler table power+0x6F48 registered (BDE686CD): scePowerTick.
    power(0x090CCB3F,"sceKernelPowerTick",[this]{power_tick(kernel_.arg(0));kernel_.result(0);});
    power(0xEADB1BD7,"sceKernelPowerLock",[this]{if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}++power_locks_;kernel_.result(0);});
    power(0x3AEE7261,"sceKernelPowerUnlock",[this]{if(kernel_.arg(0)||!power_locks_){kernel_.result(0x800200d2);return;}--power_locks_;kernel_.result(0);});
    power(0x3E0271D3,"sceKernelVolatileMemLock",[this]{
        if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}
        const auto address=kernel_.arg(1),size=kernel_.arg(2);
        kernel_.wait_device([this,address,size]()->std::optional<unsigned>{if(kernel_.volatile_locked)return {};kernel_.volatile_locked=true;const auto part=kernel_.partition(5);if(address)kernel_.memory.store32(address,part.base);if(size)kernel_.memory.store32(size,part.size);return 0;});
    });
    // The non-blocking form reports a held area instead of waiting for it.
    power(0xA14F40B2,"sceKernelVolatileMemTryLock",[this]{
        if(kernel_.arg(0)){kernel_.result(0x800200d2);return;}
        if(kernel_.volatile_locked){kernel_.result(0x802b0200);return;}
        kernel_.volatile_locked=true;
        const auto part=kernel_.partition(5);
        if(kernel_.arg(1))kernel_.memory.store32(kernel_.arg(1),part.base);
        if(kernel_.arg(2))kernel_.memory.store32(kernel_.arg(2),part.size);
        kernel_.result(0);
    });
    power(0xA569E425,"sceKernelVolatileMemUnlock",[this]{if(kernel_.arg(0)||!kernel_.volatile_locked){kernel_.result(0x800200d2);return;}kernel_.volatile_locked=false;kernel_.result(0);});
    auto umd=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceUmdUser",nid,name,std::move(function));};
    umd(0x46EBB729,"sceUmdCheckMedium",[this]{kernel_.result(disc_present_?1:0);});
    umd(0x6B4A146C,"sceUmdGetDriveStat",[this]{kernel_.result(umd_state());});
    umd(0x20628E6F,"sceUmdGetErrorStat",[this]{kernel_.result(umd_error_);});
    // mediaman+0xA0C accepts modes 1 and 2 on "disc0:" (else 0x80010016) and returns 0 with or without a
    // disc. umdman's hook (+0x9FD0) notifies the UMD callback: mode 2 with 2 or 1 at once, mode 1 after its
    // drive thread has detected the medium (1 without a disc). The VSH waits for that notification.
    umd(0xC6183D47,"sceUmdActivate",[this]{
        const auto mode=kernel_.arg(0),name=kernel_.arg(1);
        bool disc0=name&&!(name&0x80000000);
        for(unsigned i=0;disc0&&i<7;++i)disc0=kernel_.memory.load8(name+i)==static_cast<std::uint8_t>("disc0:"[i]);
        if(mode-1>1||!disc0){kernel_.result(0x80010016);return;}
        if(mode==1&&disc_present_)disc_active_=true;
        if(umd_callback_)kernel_.notify(umd_callback_,mode==1?umd_state():disc_present_?2u:1u);
        kernel_.result(0);
    });
    // usb.prx+0x78B4/+0x7B3C: "USBBusDriver" starts and stops the bus (0x80243001 when already in that state);
    // other names are class drivers registered by modules such as usbstor, which need the bus (0x80243007) and an
    // inactive device (0x80243006). Their own start and stop functions run in the calling thread.
    auto usb_driver=[this](bool start){
        const auto name=kernel_.arg(0);
        if(!name||(name&0x80000000)){kernel_.result(0x80000103);return;}
        const auto driver=kernel_.memory.read_c_string(name,256);
        if(driver.compare(0,12,"USBBusDriver")==0){
            if(usb_bus_started_==start){kernel_.result(0x80243001);return;}
            usb_bus_started_=start;kernel_.result(0);return;
        }
        if(!usb_bus_started_){kernel_.result(0x80243007);return;}
        if(usb_active_){kernel_.result(0x80243006);return;}
        const auto find=[this,&driver](const std::vector<unsigned>& list){
            return std::find_if(list.begin(),list.end(),[&](unsigned at){return kernel_.memory.read_c_string(kernel_.memory.load32(at),256)==driver;});
        };
        auto& from=start?usb_registered_:usb_started_;auto& to=start?usb_started_:usb_registered_;
        const auto it=find(from);
        if(it==from.end()){kernel_.result(find(to)==to.end()?0x80243005:0x80243001);return;}
        const auto entry=*it;
        kernel_.result(0);kernel_.machine.cpu().pc=kernel_.machine.cpu().gpr[31];
        kernel_.invoke(kernel_.memory.load32(entry+(start?56:60)),kernel_.arg(1),kernel_.arg(2),0,[this,start,entry](unsigned status){
            if(status&0x80000000){kernel_.result(status);return;}
            auto& left=start?usb_registered_:usb_started_;auto& joined=start?usb_started_:usb_registered_;
            std::erase(left,entry);joined.insert(joined.begin(),entry);kernel_.result(0);
        });
    };
    // usb.prx+0x8224/+0x8364: a class driver joins with its name, interface and start and stop functions.
    if(kernel.profile.bluetooth)bind_bluetooth();
    kernel.bind("sceUsbBus_driver",0xB1644BE7,"sceUsbbdRegister",[this]{
        const auto driver=kernel_.arg(0);auto& mem=kernel_.memory;
        const auto name=driver&&mem.contains(driver,68)?mem.load32(driver):0;
        if(!name||!mem.load32(driver+56)||!mem.load32(driver+60)){kernel_.result(0x80243002);return;}
        const auto endpoints=mem.load32(driver+12);
        if(const auto first=mem.load32(endpoints);!(first&0x80000000)&&first+mem.load32(endpoints+8)>8){kernel_.result(0x80243002);return;}
        const auto text=mem.read_c_string(name,256);
        for(const auto* list:{&usb_registered_,&usb_started_})for(const auto other:*list)
            if(mem.read_c_string(mem.load32(other),256)==text){kernel_.result(0x80243001);return;}
        usb_registered_.insert(usb_registered_.begin(),driver);kernel_.result(0);
    });
    kernel.bind("sceUsbBus_driver",0xC1E2A540,"sceUsbbdUnregister",[this]{
        const auto driver=kernel_.arg(0);
        if(!driver){kernel_.result(0x80243002);return;}
        if(std::erase(usb_registered_,driver)){kernel_.result(0);return;}
        kernel_.result(std::find(usb_started_.begin(),usb_started_.end(),driver)==usb_started_.end()?0x80243005:0x80243006);
    });
    // dmacman+0x1964/+0x388: a pool of 32 operation records whose free list a driver takes from and returns to.
    // Linking and queueing a transfer stay unbound, so a driver that really starts one stops the session.
    kernel.bind("DmacManForKernel",0x59615199,"DmacManForKernel_59615199",[this]{
        auto& memory=kernel_.memory;
        if(!dma_operations_){
            dma_operations_=kernel_.allocate_kernel(33*64);
            memory.zero(dma_operations_,33*64);
            for(unsigned i=0;i<32;++i){
                const auto op=dma_operations_+64*i;
                memory.store32(op,i<31?op+64:0);memory.store32(op+4,i?op-64:0);
                memory.store32(op+24,1u<<i);memory.store16(op+28,0x1000);
            }
            memory.store32(dma_operations_+32*64,dma_operations_);
        }
        const auto head=dma_operations_+32*64,op=memory.load32(head);
        if(op){
            memory.store32(head,memory.load32(op));
            memory.store16(op+28,0);memory.store16(op+30,0xffff);memory.store16(op+52,0xffff);
            for(const auto field:{8u,12u,16u})memory.store32(op+field,0);
        }
        kernel_.result(op);
    });
    kernel.bind("DmacManForKernel",0x745E19EF,"DmacManForKernel_745E19EF",[this]{
        auto& memory=kernel_.memory;const auto op=kernel_.arg(0);
        if(!op){kernel_.result(0x800202cf);return;}
        if(!dma_operations_||op-dma_operations_>=32*64||(op-dma_operations_)%64)throw psprecomp::Error("Invalid DMA operation "+psprecomp::hex32(op));
        const auto flags=memory.load16(op+28);
        if(flags&0x1000){kernel_.result(0x800202c3);return;}
        if(flags&1){kernel_.result(0x800202be);return;}
        if(flags&2){kernel_.result(0x800202c0);return;}
        const auto head=dma_operations_+32*64,next=memory.load32(head);
        for(const auto field:{4u,16u,32u,36u,40u,44u,48u,56u})memory.store32(op+field,0);
        memory.store32(op,next);memory.store16(op+30,0xffff);memory.store16(op+28,0x1000);
        if(next)memory.store32(next+4,op);
        memory.store32(head,op);kernel_.result(0);
    });
    // usb.prx+0x8A3C..+0x8A98: usbacc enables the accessory port; one is only powered once it is attached, never here.
    kernel.bind("sceUsbBus_driver",0x90B82F55,"sceUsbBus_driver_90B82F55",[this]{usb_accessory_=true;kernel_.result(1);});
    kernel.bind("sceUsbBus_driver",0x7B87815D,"sceUsbBus_driver_7B87815D",[this]{usb_accessory_=false;kernel_.result(0);});
    kernel.bind("sceUsbBus_driver",0x48CCE3C1,"sceUsbBus_driver_48CCE3C1",[this]{kernel_.result(0);});
    kernel.bind("sceUsbBus_driver",0xFBA2072B,"sceUsbBus_driver_FBA2072B",[this]{usb_accessory_request_|=usb_accessory_;kernel_.result(1);});
    kernel.bind("sceUsbBus_driver",0x8A3EB5D2,"sceUsbBus_driver_8A3EB5D2",[this]{kernel_.result(usb_accessory_request_);});
    // usb.prx+0x78/+0x2A8: activation needs the bus and a started class driver; the callback hears the new state.
    auto usb_activate=[this](bool active){
        unsigned error=0;
        if(kernel_.in_interrupt())error=0x80020064;
        else if(!usb_bus_started_)error=0x80243007;
        else if(usb_active_==active)error=0x80243001;
        else if(active&&usb_started_.empty())error=0x80243005;
        if(error){kernel_.result(error);return;}
        usb_active_=active;if(usb_callback_)kernel_.notify(*usb_callback_,usb_state());kernel_.result(0);
    };
    kernel.bind("sceUsb",0x586DB82C,"sceUsbActivate",[usb_activate]{usb_activate(true);});
    kernel.bind("sceUsb",0xE20B23A6,"sceUsbActivateWithCharging",[this,usb_activate]{
        if(kernel_.arg(1)>1){kernel_.result(0x80243002);return;}
        usb_activate(true);  // the battery is always full, so the charging option changes nothing
    });
    kernel.bind("sceUsb",0xC572A9C8,"sceUsbDeactivate",[usb_activate]{usb_activate(false);});
    kernel.bind("sceUsb",0xC21645A4,"sceUsbGetState",[this]{kernel_.result(usb_state());});
    // usb.prx+0x3150: waits for state bits, all (0) or any (1) of them, up to an optional time.
    auto usb_wait=[this](bool callbacks){
        const auto mask=kernel_.arg(0),any=kernel_.arg(1),timeout=kernel_.arg(2);
        if(!usb_bus_started_){kernel_.result(0x80243007);return;}
        if(timeout&&!kernel_.memory.contains(timeout,4)){kernel_.result(0x800200d3);return;}
        const auto due=timeout?kernel_.now()+kernel_.memory.load32(timeout):0;
        kernel_.wait_device([this,mask,any,due,cancels=usb_cancels_]()->std::optional<unsigned>{
            const auto state=usb_state();
            if(any?(state&mask)!=0:(state&mask)==mask)return state;
            if(cancels!=usb_cancels_)return 0x80243009;
            if(due&&kernel_.now()>=due)return 0x80243008;
            return {};
        },callbacks);
    };
    kernel.bind("sceUsb",0x5BE0E002,"sceUsbWaitState",[usb_wait]{usb_wait(false);});
    kernel.bind("sceUsb",0x616F2B61,"sceUsbWaitStateCB",[usb_wait]{usb_wait(true);});
    kernel.bind("sceUsb",0x1C360735,"sceUsbWaitCancel",[this]{
        if(!usb_bus_started_){kernel_.result(0x80243007);return;}
        ++usb_cancels_;kernel_.result(0);
    });
    kernel.bind("sceUsb",0xAE5DE6AF,"sceUsbStart",[usb_driver]{usb_driver(true);});
    kernel.bind("sceUsb",0xC2464FA0,"sceUsbStop",[usb_driver]{usb_driver(false);});
    // usb.prx+0x448/+0x538 register and unregister the one state callback; registering notifies the state.
    kernel.bind("sceUsb",0x8BFC3DE8,"sceUsb_8BFC3DE8",[this]{
        const auto callback=kernel_.arg(0);
        if(!kernel_.has_callback(callback)){kernel_.result(0x80243002);return;}
        if(usb_callback_){kernel_.result(0x80243003);return;}
        usb_callback_=callback;kernel_.notify(callback,usb_state());kernel_.result(0);
    });
    kernel.bind("sceUsb",0x89DE0DC5,"sceUsb_89DE0DC5",[this]{
        const auto callback=kernel_.arg(0);
        if(callback&0x80000000||usb_callback_!=callback){kernel_.result(0x80243002);return;}
        usb_callback_.reset();kernel_.result(0);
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
    // mediaman+0x9A0: only the registered callback id unregisters (else 0x80010016); 0 for titles built with
    // SDK > 3.0, the id for older ones.
    umd(0xBD2BDE07,"sceUmdUnRegisterUMDCallBack",[this]{
        const auto callback=kernel_.arg(0);
        if(callback!=umd_callback_){kernel_.result(0x80010016);return;}
        umd_callback_=0;kernel_.result(kernel_.compiled_sdk>0x3000000?0:callback);
    });
    // mediaman+0xEEC/+0xF1C call umdman's replace hook (+0xE368, registered at its start) with 1 or 2.
    // umdman's start leaves disc replacement permitted (2) in the VSH and prohibited (1) for a disc title;
    // prohibiting (+0xE39C) needs a ready drive (0x80210001 otherwise) and permitting (+0xE1DC) returns
    // to 2. Each changes sysmem's allow-replace flag; calls in the other state change nothing.
    auto replace_state=[this]()->unsigned&{
        if(!umd_replace_)umd_replace_=kernel_.application_type==0x100?2u:1u;
        return *umd_replace_;
    };
    umd(0x87533940,"sceUmdReplaceProhibit",[this,replace_state]{
        auto& state=replace_state();
        if(state==2){
            if(!(umd_state()&0x20)){kernel_.result(0x80210001);return;}
            state=1;
        }
        kernel_.result(0);
    });
    umd(0xCBE9F02A,"sceUmdReplacePermit",[this,replace_state]{
        auto& state=replace_state();
        if(state==1){
            // A present disc with error 0x80210007 is first reset by umdman (+0x96F4, +0xD108).
            if((umd_state()&2)&&umd_error_==0x80210007)throw psprecomp::Error("UMD replace permit after a drive error is not modelled");
            state=2;
        }
        kernel_.result(0);
    });
    umd(0xAEE7404D,"sceUmdRegisterUMDCallBack",[this]{const auto callback=kernel_.arg(0);if(!kernel_.has_callback(callback)){kernel_.result(0x800201a1);return;}umd_callback_=callback;kernel_.result(0);});
}
}
