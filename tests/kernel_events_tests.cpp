#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include "psp_storage.hpp"
#include "psp_devices.hpp"
#include <iostream>
#include <stdexcept>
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
}
int main(){try{for(unsigned mode=0;mode<8;++mode)test(mode);umd_timeout();std::cout<<"Callbacks, sleep/wakeup, ready FPL/UMD waits, discless UMD activation, USB state callback, UMD timeout, Memory Stick insertion and IRQs preserve the original thread context\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
