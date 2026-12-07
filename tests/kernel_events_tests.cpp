#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include "psp_storage.hpp"
#include <iostream>
#include <stdexcept>
#include <source_location>

namespace {
pspnative::Kernel* kernel;
bool irq{};unsigned calls{},notify_argument{};
void require(bool value,const std::source_location where=std::source_location::current()){if(!value)throw std::runtime_error("Kernel event context regression at line "+std::to_string(where.line()));}
void callback(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {
    ++calls;require(cpu.gpr[4]==1&&cpu.gpr[5]==notify_argument);
    require(kernel->interrupts_enabled!=irq);cpu.gpr[16]=0x11111111;cpu.gpr[2]=0;cpu.pc=cpu.gpr[31];
}
void resume(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    require(calls==1&&cpu.gpr[16]==0xdeadbeef&&cpu.gpr[28]==0x08804100&&kernel->interrupts_enabled);
    require(cpu.gpr[2]==(irq?77u:0u));runtime.stop("event resumed");
}
void test(unsigned mode) {
    irq=mode==1;calls=0;notify_argument=mode==2?1:123;psprecomp::Runtime runtime;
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
    if(mode==0){owner.notify(id,123);delivered=true;}
    owner.pump=[&]{++pumps;if(delivered||mode==2)return;delivered=true;if(irq)require(owner.interrupt(0x08804010,1,123,0x12345678));};
    if(irq)owner.wait_device([&]()->std::optional<unsigned>{return pumps>=4?std::optional<unsigned>{77}:std::optional<unsigned>{};});
    else owner.wait_device([&]()->std::optional<unsigned>{return pumps>=4?std::optional<unsigned>{0}:std::optional<unsigned>{};},true);
    runtime.run(cpu.pc,64);require(runtime.stop_reason()=="event resumed");
    storage.reset();if(mode==2)require(std::filesystem::remove(directory));
}
}
int main(){try{test(0);test(1);test(2);std::cout<<"Callbacks, Memory Stick insertion and IRQs during device waits preserve the original thread context\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
