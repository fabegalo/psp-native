#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include "psp_storage.hpp"
#include "psp_devices.hpp"
#include <functional>
#include <iostream>
#include <map>
#include <vector>
#include <stdexcept>
#include <thread>
#include <source_location>

namespace {
pspnative::Kernel* kernel;
bool irq{},sleep_cb{};unsigned calls{},notify_argument{};
void require(bool value,const std::source_location where=std::source_location::current()){if(!value)throw std::runtime_error("Kernel event context regression at line "+std::to_string(where.line()));}
void callback(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    ++calls;require(cpu.gpr[4]==1&&cpu.gpr[5]==notify_argument);
    require(kernel->interrupts_enabled!=irq);cpu.gpr[16]=0x11111111;cpu.gpr[2]=0;cpu.pc=cpu.gpr[31];
    if(sleep_cb){cpu.gpr[4]=psprecomp::runtime_thread_uid();runtime.invoke_import("ThreadManForUser",0xD59EAD2F,cpu);}
}
void resume(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    require(calls==1&&cpu.gpr[16]==0xdeadbeef&&cpu.gpr[28]==0x08804100&&kernel->interrupts_enabled);
    require(cpu.gpr[2]==(irq?77u:0u));runtime.stop("event resumed");
}
void test(unsigned mode) {
    irq=mode==1;sleep_cb=mode==3;calls=0;notify_argument=mode==2||mode==6?1:mode==7?0x111:123;psprecomp::Runtime runtime;
    auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&resume,"resume");runtime.register_function(0x08804010,&callback,"callback");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"test");
    auto& cpu=runtime.cpu();cpu.gpr[31]=0x08804000;
    runtime.memory().store32(0x08804200,0x6263);cpu.gpr[4]=0x08804200;cpu.gpr[5]=0x08804010;cpu.gpr[6]=55;
    runtime.invoke_import("ThreadManForUser",0xE81CAF8F,cpu);const auto id=cpu.gpr[2];require(id<0x80000000);
    const auto directory=std::filesystem::temp_directory_path()/("psp-native-storage-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::optional<pspnative::StorageServices> storage;
    if(mode==2) {
        storage.emplace(owner,nullptr,directory);
        for(const auto [nid,value]:{std::pair{0x172D316Eu,0u},std::pair{0xA6BAB2E9u,1u},std::pair{0xF78BA90Au,2u}}) {
            runtime.invoke_import("StdioForUser",nid,cpu);require(cpu.gpr[2]==value);
        }
        runtime.memory().store32(0x08804200,0x6d746166);runtime.memory().store32(0x08804204,0x003a3073);
        runtime.memory().store32(0x08804210,id);cpu.gpr[4]=0x08804200;cpu.gpr[5]=0x02415821;cpu.gpr[6]=0x08804210;cpu.gpr[7]=4;
        runtime.invoke_import("IoFileMgrForUser",0x54F5FB11,cpu);require(cpu.gpr[2]==0);
        require(std::filesystem::is_directory(directory));
    }
    cpu.gpr[16]=0xdeadbeef;unsigned pumps=0;bool delivered=false;
    std::optional<pspnative::DeviceServices> devices;
    if(mode==4)devices.emplace(owner,true);
    if(mode==6){
        // Without a disc sceUmdActivate still succeeds and the drive notifies "not present" (1).
        devices.emplace(owner,false);const std::string disc="disc0:",other="disc1:";
        runtime.memory().copy_in(0x08804220,std::span(reinterpret_cast<const std::uint8_t*>(disc.c_str()),disc.size()+1));
        runtime.memory().copy_in(0x08804230,std::span(reinterpret_cast<const std::uint8_t*>(other.c_str()),other.size()+1));
        auto activate=[&](unsigned mode_arg,unsigned name){cpu.gpr[4]=mode_arg;cpu.gpr[5]=name;runtime.invoke_import("sceUmdUser",0xC6183D47,cpu);return cpu.gpr[2];};
        require(activate(3,0x08804220)==0x80010016&&activate(1,0x08804230)==0x80010016&&activate(1,0)==0x80010016);
        cpu.gpr[4]=id;runtime.invoke_import("sceUmdUser",0xAEE7404D,cpu);require(cpu.gpr[2]==0);
        require(activate(1,0x08804220)==0);
    }
    if(mode==7){
        // usb.prx: the bus driver starts once and a registered state callback hears 0x111 without a cable.
        devices.emplace(owner,false);const std::string bus="USBBusDriver",storage="USBStor";
        runtime.memory().copy_in(0x08804220,std::span(reinterpret_cast<const std::uint8_t*>(bus.c_str()),bus.size()+1));
        runtime.memory().copy_in(0x08804240,std::span(reinterpret_cast<const std::uint8_t*>(storage.c_str()),storage.size()+1));
        auto usb=[&](unsigned nid,unsigned arg){cpu.gpr[4]=arg;cpu.gpr[5]=0;cpu.gpr[6]=0;runtime.invoke_import("sceUsb",nid,cpu);return cpu.gpr[2];};
        require(usb(0xAE5DE6AF,0x08804240)==0x80243007&&usb(0xC2464FA0,0x08804220)==0x80243001&&usb(0xAE5DE6AF,0)==0x80000103);
        require(usb(0xAE5DE6AF,0x08804220)==0&&usb(0xAE5DE6AF,0x08804220)==0x80243001);
        require(usb(0x8BFC3DE8,0x12345)==0x80243002&&usb(0x89DE0DC5,id)==0x80243002);
        require(usb(0x8BFC3DE8,id)==0&&usb(0x8BFC3DE8,id)==0x80243003);
    }
    unsigned fpl{},fpl_data{};
    if(mode==5){
        fpl_data=owner.allocate(256);runtime.memory().store32(fpl_data,0x6c7066);runtime.memory().store32(fpl_data+4,0);
        cpu.gpr[4]=fpl_data;cpu.gpr[5]=2;cpu.gpr[6]=0;cpu.gpr[7]=16;cpu.gpr[8]=1;cpu.gpr[9]=0;
        runtime.invoke_import("ThreadManForUser",0xC07BB470,cpu);fpl=cpu.gpr[2];require(fpl<0x80000000);
    }
    if(mode==0||mode==4||mode==5){owner.notify(id,123);delivered=true;}
    owner.pump=[&]{++pumps;if(delivered||mode==2)return;delivered=true;if(sleep_cb)owner.notify(id,123);if(irq)require(owner.interrupt(0x08804010,1,123,0x12345678));};
    if(mode==4){cpu.gpr[4]=0x20;cpu.gpr[5]=1;runtime.invoke_import("sceUmdUser",0x4A9E5E29,cpu);}
    else if(mode==5){cpu.gpr[4]=fpl;cpu.gpr[5]=fpl_data+8;cpu.gpr[6]=fpl_data+4;runtime.invoke_import("ThreadManForUser",0xE7282CB6,cpu);}
    else if(sleep_cb)runtime.invoke_import("ThreadManForUser",0x82826F70,cpu);
    else if(irq)owner.wait_device([&]()->std::optional<unsigned>{return pumps>=4?std::optional<unsigned>{77}:std::optional<unsigned>{};});
    else owner.wait_device([&]()->std::optional<unsigned>{return pumps>=4?std::optional<unsigned>{0}:std::optional<unsigned>{};},true);
    runtime.run(cpu.pc,64);require(runtime.stop_reason()=="event resumed");
    if(mode==5)require(runtime.memory().load32(fpl_data+8)!=0&&runtime.memory().load32(fpl_data+4)==0);
    storage.reset();if(mode==2)require(std::filesystem::remove(directory));
}
void umd_timeout() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&resume,"resume");pspnative::Kernel owner(runtime,image,0x08804000);owner.boot(0x08804000,"UMD timeout");
    pspnative::DeviceServices devices(owner,false);auto& cpu=runtime.cpu();cpu.gpr[31]=0x08804000;
    auto reg=[&](unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import("sceReg",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
    };
    auto& mem=runtime.memory();
    constexpr unsigned param=0x08901000,path=param+300,key=path+64,out=key+32;
    auto text=[&](unsigned p,const std::string& value){
        mem.copy_in(p,std::span(reinterpret_cast<const std::uint8_t*>(value.c_str()),value.size()+1));
    };
    mem.zero(param,512);mem.store32(param,1);text(param+4,"/system");mem.store32(param+260,7);
    require(reg(0x92E41280,{param,2,out})==0&&mem.load32(out)==0);
    text(path,"/CONFIG/SYSTEM/XMB");text(key,"language");
    require(reg(0x1D8A762E,{0,path,2,out})==0);
    const auto category=mem.load32(out);
    require(reg(0xD4475AA8,{category,key,out,out+4,out+8})==0);
    const auto handle=mem.load32(out);
    require(mem.load32(out+4)==2&&mem.load32(out+8)==4);
    require(reg(0x28A8E98A,{category,handle,out,3})!=0&&mem.load32(out)==handle);
    require(reg(0x28A8E98A,{category,handle,out,4})==0);
    cpu.gpr[4]=8;cpu.gpr[5]=out+4;runtime.invoke_import("sceUtility",0xA5DA2406,cpu);
    require(cpu.gpr[2]==0&&mem.load32(out)==mem.load32(out+4));
    require(reg(0x0CAE832B,{category})==0&&reg(0x28A8E98A,{category,handle,out,4})==0x80082718);
    require(reg(0xFA8A5739,{0})==0&&reg(0x1D8A762E,{0,path,2,out})==0x80082715);
    for(auto nid:{0xEBD177D6u,0x469989ADu}){
        cpu.gpr[4]=333;cpu.gpr[5]=333;cpu.gpr[6]=166;runtime.invoke_import("scePower",nid,cpu);
        require(!runtime.stopped()&&cpu.gpr[2]==0&&owner.pll_mhz==333&&owner.cpu_mhz==333&&owner.bus_mhz==166);
        cpu.gpr[6]=167;runtime.invoke_import("scePower",nid,cpu);
        require(cpu.gpr[2]==0x80000107&&owner.bus_mhz==166);
    }
    cpu.gpr[4]=0;cpu.gpr[5]=2000;runtime.invoke_import("sceUmdUser",0x56202973,cpu);require(cpu.gpr[2]==0x80010016);
    cpu.gpr[4]=0x20;runtime.invoke_import("sceUmdUser",0x56202973,cpu);require(cpu.gpr[2]==0x800201a8&&!runtime.stopped());
    cpu.gpr[4]=1;runtime.invoke_import("sceUmdUser",0x8EF08FCE,cpu);require(cpu.gpr[2]==0&&!runtime.stopped());
}
// VTimers and alarms call their handlers in interrupt context, restore the waiting thread and end when a handler returns 0.
struct TimerCall {unsigned first,common,gp;std::uint64_t schedule,clock;bool vtimer,interrupt;};
std::vector<TimerCall> timer_calls;
std::uint64_t wide(psprecomp::GuestMemory& memory,unsigned at){return std::uint64_t(memory.load32(at+4))<<32|memory.load32(at);}
void vtimer_handler(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    auto& mem=runtime.memory();const auto id=cpu.gpr[4];
    timer_calls.push_back({id,cpu.gpr[7],cpu.gpr[28],wide(mem,cpu.gpr[5]),wide(mem,cpu.gpr[6]),true,kernel->in_interrupt()});
    runtime.invoke_import("ThreadManForUser",0xD0AEEE87,cpu);require(cpu.gpr[2]==0x800201bf);
    unsigned ticks=0;for(const auto& call:timer_calls)ticks+=call.vtimer;
    cpu.gpr[2]=ticks<3?2000:0;cpu.pc=cpu.gpr[31];
}
void alarm_handler(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {
    timer_calls.push_back({cpu.gpr[4],0,cpu.gpr[28],0,0,false,kernel->in_interrupt()});cpu.gpr[2]=0;cpu.pc=cpu.gpr[31];
}
void timers_done(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    require(cpu.gpr[16]==0xdeadbeef&&cpu.gpr[2]==0&&!kernel->in_interrupt());runtime.stop("timers done");
}
void timers() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&timers_done,"done");runtime.register_function(0x08804010,&vtimer_handler,"vtimer");
    runtime.register_function(0x08804018,&alarm_handler,"alarm");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"timers");timer_calls.clear();
    auto& cpu=runtime.cpu();cpu.gpr[31]=0x08804000;
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import("ThreadManForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
    };
    runtime.memory().store32(0x08804200,0x6263);
    const auto id=call(0x20FFF560,{0x08804200,0}),alarm=call(0x6652B8CA,{3000,0x08804018,77});
    require(id<0x80000000&&alarm<0x80000000&&call(0xC68D9437,{alarm})==0x800201be&&call(0x7E65B999,{id})==0x8002019f);
    require(call(0xC0B3FFD2,{id})==0&&cpu.gpr[3]==0&&call(0xC0B3FFD2,{1})==~0u&&cpu.gpr[3]==~0u);
    cpu.gpr[28]=0x1234;
    require(call(0x53B00E9A,{id,0,2000,0,0x08804010,55})==0);
    require(call(0xD0AEEE87,{id})==0&&call(0xC68D9437,{id})==0&&call(0xC68D9437,{id})==1);
    const auto cancelled=call(0x6652B8CA,{1000,0x08804018,1});
    require(call(0x7E65B999,{cancelled})==0&&call(0x7E65B999,{cancelled})==0x8002019f);
    cpu.gpr[16]=0xdeadbeef;call(0xCEADEB47,{30000});
    runtime.run(cpu.pc,64);require(runtime.stop_reason()=="timers done");
    unsigned alarms=0;std::vector<TimerCall> ticks;
    for(const auto& c:timer_calls){require(c.interrupt);if(c.vtimer)ticks.push_back(c);else{++alarms;require(c.first==77);}}
    require(alarms==1&&ticks.size()==3);
    for(unsigned i=0;i<ticks.size();++i)
        require(ticks[i].first==id&&ticks[i].common==55&&ticks[i].gp==0x1234&&ticks[i].schedule==2000u*(i+1)&&ticks[i].clock>=ticks[i].schedule);
}
// A USB class driver joins the bus, its own start function runs in the caller, and no cable ever attaches.
unsigned class_result{};
void class_start(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {
    require(cpu.gpr[4]==4&&cpu.gpr[5]==0x08901000);cpu.gpr[2]=class_result;cpu.pc=cpu.gpr[31];
}
void usb_returned(psprecomp::Runtime& runtime,psprecomp::AllegrexContext&) {runtime.stop("USB call returned");}
void usb_class_driver() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&usb_returned,"returned");runtime.register_function(0x08804010,&class_start,"class");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"usb");
    pspnative::DeviceServices devices(owner,false);auto& cpu=runtime.cpu();auto& mem=runtime.memory();
    auto call=[&](const char* library,unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import(library,nid,cpu);require(!runtime.stopped()||runtime.stop_reason()=="USB call returned");return cpu.gpr[2];
    };
    auto run=[&](unsigned nid,unsigned name){
        cpu.gpr[31]=0x08804000;call("sceUsb",nid,{name,4,0x08901000});
        runtime.run(cpu.pc,16);require(runtime.stop_reason()=="USB call returned");return cpu.gpr[2];
    };
    constexpr unsigned bus=0x08901100,name=0x08901120,driver=0x08901140,endpoints=0x089011c0;
    const std::string texts[]{"USBBusDriver","USBTest"};
    for(unsigned i=0;i<2;++i)mem.copy_in(i?name:bus,std::span(reinterpret_cast<const std::uint8_t*>(texts[i].c_str()),texts[i].size()+1));
    mem.zero(driver,68);mem.store32(driver,name);mem.store32(endpoints,~0u);mem.store32(endpoints+8,1);mem.store32(driver+12,endpoints);
    require(call("sceUsbBus_driver",0xB1644BE7,{driver})==0x80243002);
    mem.store32(driver+56,0x08804010);mem.store32(driver+60,0x08804010);
    require(call("sceUsbBus_driver",0xB1644BE7,{driver})==0&&call("sceUsbBus_driver",0xB1644BE7,{driver})==0x80243001);
    require(call("sceUsb",0x586DB82C,{0})==0x80243007&&call("sceUsb",0xAE5DE6AF,{bus,0,0})==0&&call("sceUsb",0x586DB82C,{0})==0x80243005);
    class_result=0x80000001;require(run(0xAE5DE6AF,name)==0x80000001);
    class_result=0;require(run(0xAE5DE6AF,name)==0&&call("sceUsb",0xAE5DE6AF,{name,4,0x08901000})==0x80243001);
    require(call("sceUsb",0xC21645A4,{})==0x111&&call("sceUsb",0x586DB82C,{0})==0&&call("sceUsb",0xC21645A4,{})==0x211);
    require(call("sceUsb",0xC2464FA0,{name,4,0x08901000})==0x80243006&&call("sceUsb",0xC572A9C8,{})==0&&call("sceUsb",0xC572A9C8,{})==0x80243001);
    require(call("sceUsbBus_driver",0xC1E2A540,{driver})==0x80243006&&run(0xC2464FA0,name)==0);
    require(call("sceUsbBus_driver",0xC1E2A540,{driver})==0&&call("sceUsbBus_driver",0xC1E2A540,{driver})==0x80243005);
    // DMA operations come from a pool of 32 and go back to it once.
    std::vector<unsigned> operations;
    while(const auto operation=call("DmacManForKernel",0x59615199,{}))operations.push_back(operation);
    require(operations.size()==32&&call("DmacManForKernel",0x745E19EF,{0})==0x800202cf);
    require(call("DmacManForKernel",0x745E19EF,{operations[5]})==0&&call("DmacManForKernel",0x745E19EF,{operations[5]})==0x800202c3);
    require(call("DmacManForKernel",0x59615199,{})==operations[5]&&call("DmacManForKernel",0x59615199,{})==0);
    // Tick arithmetic across a leap day: 2024-01-31 12:00 plus a month is 2024-02-29, plus a year 2025-02-28.
    constexpr unsigned date=0x08902000,tick=date+16;
    auto set=[&](unsigned year,unsigned month,unsigned day){
        const unsigned parts[]={year,month,day,12,0,0,7,0};for(unsigned i=0;i<8;++i)mem.store16(date+2*i,static_cast<std::uint16_t>(parts[i]));
        require(call("sceRtc",0x6FF40ACC,{date,tick})==0);
    };
    auto shows=[&](unsigned year,unsigned month,unsigned day,unsigned hour){
        require(call("sceRtc",0x7ED29E40,{date,tick})==0);
        return mem.load16(date)==year&&mem.load16(date+2)==month&&mem.load16(date+4)==day&&mem.load16(date+6)==hour&&mem.load32(date+12)==7;
    };
    set(2024,1,31);require(call("sceRtc",0xDBF74F1B,{tick,tick,1})==0&&shows(2024,2,29,12));
    require(call("sceRtc",0x42842C77,{tick,tick,1})==0&&shows(2025,2,28,12)&&call("sceRtc",0xDBF74F1B,{tick,tick,~0u-13})==0&&shows(2023,12,28,12));
    require(call("sceRtc",0xE51B4B7A,{tick,tick,4})==0&&shows(2024,1,1,12)&&call("sceRtc",0x26D7A24A,{tick,tick,~0u-12})==0&&shows(2023,12,31,23));
    require(call("sceRtc",0xE6605BCA,{tick,tick,120,0})==0&&shows(2024,1,1,1)&&call("sceRtc",0xF2A4AFE5,{tick,tick,~0u-3599,~0u})==0&&shows(2024,1,1,0));
    require(call("sceRtc",0x57726BC1,{2026,12,29})==2&&call("sceRtc",0x42307A17,{2024})==1&&call("sceRtc",0x42307A17,{2100})==0);
    mem.store32(tick,~0u);require(call("sceWlanDrv",0x0C622081,{tick})==0x80000108&&mem.load32(tick)==0);
    // The WLAN switch is off, so attaching the driver fails as on the console.
    require(call("sceWlanDrv_lib",0x482CAE9A,{})==0x80410d0c);
}
void cancelled_waits() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&timers_done,"done");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"status");
    auto& cpu=runtime.cpu();auto& mem=runtime.memory();
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import("ThreadManForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
    };
    constexpr unsigned name=0x08804200,info=0x08901000;mem.store32(name,0x616d6573);mem.store32(name+4,0);
    const auto sema=call(0xD6DA4BA1,{name,0x100,2,5,0});
    require(call(0x58B1F937,{sema,1})==0);mem.zero(info,64);mem.store32(info,56);
    require(call(0xBC6FEBC5,{sema,info})==0&&mem.load32(info)==56&&mem.load32(info+4)==0x616d6573&&mem.load32(info+36)==0x100);
    require(mem.load32(info+40)==2&&mem.load32(info+44)==1&&mem.load32(info+48)==5&&mem.load32(info+52)==0);
    require(call(0xBC6FEBC5,{1,info})==0x80020199);
    // The firmware keeps 31 characters of a longer name (the Internet Browser passes one).
    for(unsigned i=0;i<64;++i)mem.store8(info+128+i,'x');
    const auto named=call(0x55C20A00,{info+128,0,0,0});mem.zero(info,64);mem.store32(info,52);
    require(named<0x80000000&&call(0xA66B0120,{named,info})==0&&mem.load8(info+34)=='x'&&mem.load8(info+35)==0);
    const auto event=call(0x55C20A00,{name,0,1,0}),mailbox=call(0x8125221D,{name,0,0});
    mem.store32(info,9);require(call(0xCD203292,{event,6,info})==0&&mem.load32(info)==0);
    require(call(0x30FD48F0,{event,6,0,0,0})==0&&call(0xCD203292,{1,0,0})==0x8002019a);
    mem.store32(info,9);require(call(0x87D4DD36,{mailbox,info})==0&&mem.load32(info)==0&&call(0x87D4DD36,{1,0})==0x8002019b);
    require(call(0xC11BA8C4,{1,0})==0x800201a1);
    // Waiting for a thread that never started answers at once: the PlayStation Network items wait for one.
    const auto idle=call(0x446D8DE6,{name,0x08804000,0x30,0x1000,0x80000000,0});
    require(idle<0x80000000&&call(0x278C0DF5,{idle,0})==0x800201a2&&call(0x3B183E26,{idle})==0x800201a2);
    require(call(0x278C0DF5,{0,0})==0x80020197&&call(0x278C0DF5,{1,0})==0x80020198&&call(0x3B183E26,{1})==0x80020198);
    require(call(0x2C34E053,{0})==0x80020197&&call(0x2C34E053,{1})==0x80020198&&call(0x2C34E053,{idle})==0x800201a6);
    require(call(0xF475845D,{idle,0,0})==0&&call(0x3B183E26,{idle})==0x800201a4&&call(0x616403BA,{idle})==0&&call(0x3B183E26,{idle})==0x800201ac);
    auto system=[&](const char* library,unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import(library,nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
    };
    require(system("ThreadManForKernel",0x57CF62DD,{sema})==2&&system("ThreadManForKernel",0x57CF62DD,{1})==0x800200d2);
    require(system("SysMemForKernel",0xC90B0992,{event,info})==0&&mem.load32(mem.load32(info)+12)==event&&mem.load8(mem.load32(info)+22)==0xff);
    require(system("SysMemForKernel",0xC90B0992,{1,info})==0x800200cb);
    auto text=[&](unsigned at,const char* value){unsigned i=0;do mem.store8(at+i,static_cast<std::uint8_t>(value[i]));while(value[i++]);};
    text(info+128,"  -0x1Fz");
    require(system("SysclibForKernel",0x47DD934D,{info+128,info,0})==static_cast<unsigned>(-31)&&mem.load32(info)==info+128+7);
    text(info+128,"779");require(system("SysclibForKernel",0x47DD934D,{info+128,info,8})==63&&mem.load32(info)==info+128+2);
    text(info+128,"n=%d %s");text(info+192,"ok");
    require(system("SysclibForKernel",0x7661E728,{info+256,info+128,7,info+192})==6&&mem.read_c_string(info+256,16)=="n=7 ok");
    // Hashing in pieces, across block and padding boundaries, equals the RFC 1321 and FIPS 180 digests.
    struct Hash {unsigned init,update,finish,once,size,word;};
    for(const auto& hash:{Hash{0x9E5C5086,0x61E1E525,0xB8D24E78,0xC8186A58,16,0x98500190},Hash{0xF8FCD5BA,0x346F6DA8,0x585F1C09,0x840259F1,20,0x363e99a9}}){
        constexpr unsigned context=0x08903000,data=context+128,out=context+512;
        for(unsigned i=0;i<200;++i)mem.store8(data+i,static_cast<std::uint8_t>(i<3?'a'+i:i));
        for(const unsigned length:{0u,3u,55u,56u,64u,119u,200u}){
            require(system("UtilsForUser",hash.init,{context})==0);
            for(unsigned at=0;at<length;at+=37)require(system("UtilsForUser",hash.update,{context,data+at,std::min(37u,length-at)})==0);
            require(system("UtilsForUser",hash.finish,{context,out})==0&&system("UtilsForUser",hash.finish,{context,out+32})==0);
            require(system("UtilsForKernel",hash.once,{data,length,out+64})==0);
            for(unsigned i=0;i<hash.size;++i)require(mem.load8(out+i)==mem.load8(out+64+i)&&mem.load8(out+i)==mem.load8(out+32+i));
            if(length==3)require(mem.load32(out)==hash.word);
        }
        require(system("UtilsForUser",hash.update,{context,data,1})==~0u&&system("UtilsForUser",hash.init,{0})==0x800200d3);
    }
    require(system("SysclibForKernel",0xEC6F1CF2,{info+320,info+256})==info+320&&mem.read_c_string(info+320,16)=="n=7 ok");
    system("SysclibForKernel",0x097049BD,{info+256,info+336,7});require(mem.read_c_string(info+336,16)=="n=7 ok");
    system("SysclibForKernel",0x86FEFCE9,{info+338,2});require(mem.read_c_string(info+336,16)=="n="&&mem.read_c_string(info+340,16)=="ok");
}
}
// Message pipes: each peer thread, less urgent than the main one, makes one blocking call between its steps.
struct PipePeer {unsigned nid;std::array<unsigned,6> args;std::optional<unsigned> value;};
std::map<unsigned,PipePeer> pipe_peers;
std::vector<std::function<void()>> pipe_steps;
unsigned pipe_barrier{},pipe_join{};
void pipe_peer(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    const auto& peer=pipe_peers.at(psprecomp::runtime_thread_uid());
    for(unsigned i=0;i<6;++i)cpu.gpr[4+i]=peer.args[i];
    cpu.pc=cpu.gpr[31]=0x08804018;runtime.invoke_import("ThreadManForUser",peer.nid,cpu);
}
void pipe_peer_done(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    pipe_peers.at(psprecomp::runtime_thread_uid()).value=cpu.gpr[2];
    cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0xAA73C935,cpu);
}
void pipe_step(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    if(pipe_steps.empty()){runtime.stop("pipes done");return;}
    const auto step=std::move(pipe_steps.front());pipe_steps.erase(pipe_steps.begin());step();
    // A thread less urgent than every peer runs only after all ready peers have blocked or exited.
    // Join a timed receiver directly. With a fixed driver delay both deadlines may expire at once
    // and the higher-priority driver can run before the receiver records its timeout.
    if(!pipe_join) {
        cpu.gpr[4]=pipe_barrier;cpu.gpr[5]=cpu.gpr[6]=0;
        runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);require(cpu.gpr[2]==0);
    }
    constexpr unsigned watchdog=0x08904084;
    runtime.memory().store32(watchdog,1'000'000);
    cpu.pc=cpu.gpr[31]=0x08804004;cpu.gpr[4]=pipe_join?pipe_join:pipe_barrier;cpu.gpr[5]=watchdog;
    pipe_join=0;
    runtime.invoke_import("ThreadManForUser",0x278C0DF5,cpu); // sceKernelWaitThreadEnd
}
void message_pipes() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&pipe_step,"step");runtime.register_function(0x08804010,&pipe_peer,"peer");
    runtime.register_function(0x08804018,&pipe_peer_done,"peer done");
    runtime.register_function(0x08804004,[](psprecomp::Runtime& rt,psprecomp::AllegrexContext& ctx){
        require(ctx.gpr[2]==0); // Joined successfully, not via the watchdog.
        pipe_step(rt,ctx);
    },"pipe resume");
    runtime.register_function(0x0880401c,[](psprecomp::Runtime& rt,psprecomp::AllegrexContext& ctx){
        ctx.gpr[4]=0;rt.invoke_import("ThreadManForUser",0xAA73C935,ctx);
    },"pipe barrier");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"pipes");
    auto& cpu=runtime.cpu();auto& mem=runtime.memory();
    auto call=[&](unsigned nid,std::initializer_list<unsigned> args){
        unsigned i=4;for(auto a:args)cpu.gpr[i++]=a;
        runtime.invoke_import("ThreadManForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
    };
    constexpr unsigned create=0x7C0DC2A0,send=0x876DBFAD,try_send=0x884C9F90,receive=0x74829B76,try_receive=0xDF52098F,cancel=0x349B864D,
        status=0x33BE4024,name=0x08804200,source=0x08901000,target=0x08902000,count=0x08903000,info=0x08904000;
    constexpr unsigned full=0x800201b3,empty=0x800201b4;
    mem.store32(name,0x65706970);mem.store32(name+4,0);
    auto text=[&](unsigned at,const std::string& value){for(unsigned i=0;i<value.size();++i)mem.store8(at+i,static_cast<std::uint8_t>(value[i]));return at;};
    auto shows=[&](unsigned at,const std::string& value){for(unsigned i=0;i<value.size();++i)if(mem.load8(at+i)!=static_cast<std::uint8_t>(value[i]))return false;return true;};
    auto refer=[&](unsigned id,unsigned free,unsigned senders,unsigned receivers){
        mem.zero(info,56);mem.store32(info,56);require(call(status,{id,info})==0&&mem.load32(info)==56&&mem.load32(info+4)==0x65706970);
        return mem.load32(info+44)==free&&mem.load32(info+48)==senders&&mem.load32(info+52)==receivers;
    };
    auto peer=[&](unsigned priority,unsigned nid,std::array<unsigned,6> args){
        const auto id=call(0x446D8DE6,{name,0x08804010,priority,0x1000,0x80000000,0});require(id<0x80000000);
        pipe_peers[id]={nid,args,{}};require(call(0xF475845D,{id,0,0})==0);return id;
    };
    auto value=[&](unsigned id){return pipe_peers.at(id).value;};
    // Mode 0 moves everything or nothing, mode 1 what fits.
    require(call(create,{name,2,0x2000,8,0})==0x80020191&&call(create,{0,2,0,8,0})==0x80020001);
    const auto pipe=call(create,{name,2,0,8,0});require(pipe<0x80000000&&refer(pipe,8,0,0));
    text(source,"abcdefghij");
    require(call(try_send,{pipe,source,6,0,count})==0&&mem.load32(count)==6&&call(try_send,{pipe,source+6,4,0,count})==full);
    require(call(try_send,{pipe,source+6,4,1,count})==0&&mem.load32(count)==2&&call(try_send,{pipe,source,1,1,count})==full&&mem.load32(count)==0);
    require(refer(pipe,0,0,0)&&call(try_send,{pipe,source,9,1,count})==0x800201bc&&call(try_send,{pipe,source,1,2,count})==0x80020195);
    require(call(try_send,{1,source,1,1,count})==0x8002019e&&call(status,{1,info})==0x8002019e);
    require(call(try_receive,{pipe,target,5,0,count})==0&&shows(target,"abcde")&&call(try_receive,{pipe,target,4,0,count})==empty);
    require(call(try_receive,{pipe,target,8,1,count})==0&&mem.load32(count)==3&&shows(target,"fgh")&&call(try_receive,{pipe,target,1,1,0})==empty);
    unsigned a=0,b=0,c=0,ranked=0;pipe_peers.clear();
    pipe_barrier=call(0x446D8DE6,{name,0x0880401c,0x60,0x1000,0x80000000,0});require(pipe_barrier<0x80000000);
    // A receiver of six bytes takes four, then two; the rest of the second message stays in the ring, wrapped.
    pipe_steps.push_back([&]{mem.store32(count+16,~0u);a=peer(0x58,receive,{pipe,target+64,6,0,count+16,0});});
    pipe_steps.push_back([&]{
        require(!value(a)&&refer(pipe,8,0,1)&&mem.load32(count+16)==0);text(source,"ABCDEFGHIJ");
        require(call(try_send,{pipe,source,4,1,count})==0&&mem.load32(count)==4&&refer(pipe,8,0,1)&&mem.load32(count+16)==4);
        require(call(try_send,{pipe,source+4,6,0,count})==0&&mem.load32(count)==6);
    });
    // Two senders wait for room; one call empties the ring, takes from the first and stores the rest of both.
    pipe_steps.push_back([&]{
        require(value(a)==0&&shows(target+64,"ABCDEF")&&mem.load32(count+16)==6&&refer(pipe,4,0,0));
        text(source+64,"123456");text(source+80,"xy");
        b=peer(0x58,send,{pipe,source+64,6,0,count+20,0});c=peer(0x59,send,{pipe,source+80,2,1,count+24,0});
    });
    pipe_steps.push_back([&]{
        require(!value(b)&&!value(c)&&refer(pipe,4,2,0));
        require(call(try_receive,{pipe,target,8,0,count})==0&&mem.load32(count)==8&&shows(target,"GHIJ1234")&&refer(pipe,4,0,0));
    });
    pipe_steps.push_back([&]{
        require(value(b)==0&&value(c)==0&&mem.load32(count+20)==6&&mem.load32(count+24)==2);
        require(call(try_receive,{pipe,target,8,1,count})==0&&mem.load32(count)==4&&shows(target,"56xy"));
        // With attribute 0x100 the better priority goes first although it came later.
        ranked=call(create,{name,2,0x100,4,0});require(call(try_send,{ranked,source,4,0,0})==0);
        b=peer(0x59,send,{ranked,source+64,4,0,0,0});
    });
    pipe_steps.push_back([&]{c=peer(0x58,send,{ranked,source+4,4,0,0,0});});
    pipe_steps.push_back([&]{
        require(refer(ranked,0,2,0)&&call(try_receive,{ranked,target,4,0,0})==0&&shows(target,"ABCD")&&refer(ranked,0,1,0));
        require(call(try_receive,{ranked,target,4,0,0})==0&&shows(target,"EFGH")&&refer(ranked,0,0,0));
        mem.store32(info+128,1000);a=peer(0x58,receive,{pipe,target,1,1,0,info+128});pipe_join=a;
    });
    // Timeout, cancellation (which also empties the ring) and deletion each answer the waiters.
    pipe_steps.push_back([&]{
        require(value(a)==0x800201a8);require(mem.load32(info+128)==0);
        a=peer(0x58,receive,{pipe,target,1,1,0,0});b=peer(0x58,send,{ranked,source,2,0,0,0});
    });
    pipe_steps.push_back([&]{
        require(call(cancel,{pipe,count,count+4})==0&&mem.load32(count)==0&&mem.load32(count+4)==1);
        require(call(cancel,{ranked,count,count+4})==0&&mem.load32(count)==1&&mem.load32(count+4)==0&&refer(ranked,4,0,0));
    });
    pipe_steps.push_back([&]{require(value(a)==0x800201a9&&value(b)==0x800201a9);a=peer(0x58,receive,{pipe,target,1,1,0,0});});
    pipe_steps.push_back([&]{require(call(0xF0B7DA1C,{pipe})==0&&call(0xF0B7DA1C,{pipe})==0x8002019e&&call(0xF0B7DA1C,{ranked})==0);});
    pipe_steps.push_back([&]{require(value(a)==0x800201b5);});
    cpu.pc=0x08804000;
    runtime.run(cpu.pc,4096);
    if(runtime.stop_reason()!="pipes done")throw std::runtime_error("Message pipes stopped: "+runtime.stop_reason());
}
// A module request stops the runtime; the native frames above it unwind through chained calls, which reach the
// scheduler's observation hook. A more urgent thread whose wait has ended must not take the requester's place.
void urgent_wait(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    cpu.gpr[4]=1000;cpu.pc=cpu.gpr[31]=0x08804010;runtime.invoke_import("ThreadManForUser",0xCEADEB47,cpu);
}
void chained_leaf(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {cpu.pc=cpu.gpr[31];}
void stopped_request(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    auto& mem=runtime.memory();mem.store32(0x08804200,0x74677275);mem.store32(0x08804204,0);
    const unsigned create[]{0x08804200,0x08804010,0x10,0x1000,0x80000000,0};
    for(unsigned i=0;i<6;++i)cpu.gpr[4+i]=create[i];
    cpu.gpr[31]=0x08804004;runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);
    const auto id=cpu.gpr[2];require(id<0x80000000);
    cpu.gpr[4]=id;cpu.gpr[5]=cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);
}
void requester(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    const auto self=psprecomp::runtime_thread_uid();
    runtime.stop("module request");
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for(unsigned i=0;i<1024;++i){cpu.pc=0x08804020;cpu.gpr[31]=0x08804004;(void)runtime.invoke_chained_call(cpu);}
    require(psprecomp::runtime_thread_uid()==self&&cpu.pc==0x08804004);
}
void stopped_scheduler() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&stopped_request,"request");runtime.register_function(0x08804004,&requester,"requester");
    runtime.register_function(0x08804010,&urgent_wait,"urgent");runtime.register_function(0x08804020,&chained_leaf,"recomp_unit_leaf");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"stopped");
    runtime.run(0x08804000,4096);
    require(runtime.stop_reason()=="module request");
}
// Choosing Pause Game sends the drivers every event of a sleep and of the waking that follows, newest handler first and
// only the types it asked for. One that is not ready to sleep is asked again, and the game goes on meanwhile.
std::vector<std::pair<char,unsigned>> sleep_events;unsigned sleep_refusals{};
void sleep_handler(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu,char who,unsigned gp) {
    const auto event=cpu.gpr[4];auto& mem=runtime.memory();
    require(cpu.gpr[28]==gp&&cpu.gpr[6]&&mem.load32(cpu.gpr[6])==(event<0x10000?64u:56u));
    require(event<0x10000||mem.load32(mem.load32(cpu.gpr[6]+4)+4)!=0x80000000);
    sleep_events.emplace_back(who,event);cpu.gpr[2]=who=='a'&&event==0x402&&sleep_refusals?(--sleep_refusals,~0u):0;cpu.pc=cpu.gpr[31];
}
void sleep_all(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu){sleep_handler(runtime,cpu,'a',0x1111);}
void sleep_wake(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu){sleep_handler(runtime,cpu,'w',0x2222);}
void ask_pause(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu){
    cpu.gpr[4]=1;cpu.pc=cpu.gpr[31]=0x08804004;runtime.invoke_import("scePower_driver",0xD79B0122,cpu);
}
void keep_playing(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu){
    require(cpu.gpr[2]==0);cpu.gpr[4]=200000;cpu.pc=cpu.gpr[31]=0x08804008;runtime.invoke_import("ThreadManForUser",0xCEADEB47,cpu);
}
void slept(psprecomp::Runtime& runtime,psprecomp::AllegrexContext&){runtime.stop("the game went on");}
void refused_pause() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&ask_pause,"pause");runtime.register_function(0x08804004,&keep_playing,"play");
    runtime.register_function(0x08804008,&slept,"slept");runtime.register_function(0x08804010,&sleep_all,"all");
    runtime.register_function(0x08804020,&sleep_wake,"wake");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"pause");
    pspnative::DeviceServices devices(owner,true);
    owner.pump=[&]{devices.pump();};
    auto& cpu=runtime.cpu();cpu.gpr[31]=0x08804000;auto& mem=runtime.memory();
    const auto add=[&](unsigned area,unsigned types,unsigned entry,unsigned gp){
        mem.store32(area,64);mem.store32(area+8,types);mem.store32(area+12,entry);cpu.gpr[28]=gp;cpu.gpr[4]=area;
        runtime.invoke_import("sceSysEventForKernel",0xCD9E4BB5,cpu);require(cpu.gpr[2]==0);
    };
    add(0x08804200,0xffff00,0x08804010,0x1111);add(0x08804240,0xff0000,0x08804020,0x2222);
    sleep_events.clear();sleep_refusals=2;
    runtime.run(0x08804000,4096);require(runtime.stop_reason()=="the game went on");
    std::vector<unsigned> all,wake;for(const auto& [who,event]:sleep_events)(who=='a'?all:wake).push_back(event);
    std::vector<unsigned> expected{0x100,0x102,0x210};
    for(unsigned i=16;i--;)expected.push_back(0x200+i);
    for(const auto event:{0x400u,0x402u,0x402u,0x402u,0x1000u})expected.push_back(event);
    for(unsigned i=16;i--;)expected.push_back(0x4000+i);
    std::vector<unsigned> waking;for(unsigned i=0;i<16;++i)waking.push_back(0x10000+i);
    for(const auto event:{0x40000u,0x100000u,0x100001u,0x100002u,0x400000u})waking.push_back(event);
    expected.insert(expected.end(),waking.begin(),waking.end());
    require(all==expected&&wake==waking);
    for(std::size_t i=1;i<sleep_events.size();++i)
        if(sleep_events[i].first=='a'&&sleep_events[i].second>=0x10000)require(sleep_events[i-1]==std::pair('w',sleep_events[i].second));
}
// A line the game left dirty reaches memory once every thread sleeps, as the original kernel's own work pushes it out.
void idle_writeback() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&slept,"slept");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"writeback");
    auto& cpu=runtime.cpu();cpu.gpr[31]=0x08804000;auto& mem=runtime.memory();
    mem.enable_data_cache();mem.store32(0x48900000,0);mem.store32(0x08900000,0x12345678);
    require(mem.load32(0x48900000)==0);
    cpu.gpr[4]=1000;runtime.invoke_import("ThreadManForUser",0xCEADEB47,cpu);
    runtime.run(cpu.pc,64);require(runtime.stop_reason()=="the game went on"&&mem.load32(0x48900000)==0x12345678);
}
int main(){try{refused_pause();idle_writeback();message_pipes();stopped_scheduler();for(unsigned mode=0;mode<8;++mode)test(mode);umd_timeout();timers();usb_class_driver();cancelled_waits();std::cout<<"VTimers, alarms, USB class drivers, callbacks, sleep/wakeup, ready FPL/UMD waits, message pipes, discless UMD activation, USB state callback, UMD timeout, Memory Stick insertion and IRQs preserve the original thread context\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
