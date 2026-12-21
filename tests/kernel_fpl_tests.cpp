#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <vector>

namespace {
pspnative::Kernel* kernel;
unsigned pool,block,output,timeout,second_thread,main_thread,expected_thread;
unsigned expected_result;
bool deleting;
void require(bool value,const std::source_location where=std::source_location::current()) {
    if(!value)throw std::runtime_error("FPL regression at line "+std::to_string(where.line()));
}
unsigned call(psprecomp::Runtime& runtime,unsigned nid,std::initializer_list<unsigned> args,unsigned resume=0x08804000) {
    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=resume;
    unsigned i=4;for(auto arg:args)cpu.gpr[i++]=arg;
    runtime.invoke_import("ThreadManForUser",nid,cpu);return cpu.gpr[2];
}
void noop(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
void complete(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    require(cpu.gpr[2]==expected_result);
    require(psprecomp::runtime_thread_uid()==expected_thread);
    if(!expected_result)require(kernel->memory.load32(output+(expected_thread==second_thread?4:0))==block);
    else require(kernel->memory.load32(output)==0xdeadbeef);
    if(expected_result==0x800201a8)require(kernel->memory.load32(timeout)==0);
    runtime.stop("FPL scenario completed");
}
void worker_free(psprecomp::Runtime& runtime,psprecomp::AllegrexContext&) {
    if(deleting)call(runtime,0xED1410E0,{pool});
    else call(runtime,0xF6414A71,{pool,block});
}
void worker_start(psprecomp::Runtime& runtime,psprecomp::AllegrexContext&) {
    call(runtime,0xF475845D,{second_thread,0,0},0x08804030);
}
void second_wait(psprecomp::Runtime& runtime,psprecomp::AllegrexContext&) {
    call(runtime,0xD979E9BF,{pool,output+4,0},0x08804020);
}
void basics() {
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&noop,"entry");pspnative::Kernel owner(runtime,image,0x08804000);owner.boot(0x08804000,"FPL");
    const auto data=owner.allocate(256);auto& memory=runtime.memory();memory.store32(data,0x6c7066);
    require(call(runtime,0xC07BB470,{data,2,0x200,5,3,0})==0x80020191);
    require(call(runtime,0xC07BB470,{data,2,0,UINT32_MAX,3,0})==0x800201b7);
    const auto id=call(runtime,0xC07BB470,{data,2,0,5,3,0});require(id<0x80000000);
    require(call(runtime,0xD979E9BF,{id,data+16,0})==0);const auto a=memory.load32(data+16);
    require(call(runtime,0x623AE665,{id,data+20})==0);const auto b=memory.load32(data+20);require(b==a+8);
    require(call(runtime,0xF6414A71,{id,a})==0);
    require(call(runtime,0x623AE665,{id,data+24})==0);require(memory.load32(data+24)==a+16);
    require(call(runtime,0xF6414A71,{id,a})==0x800201b6);
    require(call(runtime,0xF6414A71,{id,b+1})==0x800201b6);
    require(call(runtime,0x623AE665,{id,data+28})==0&&memory.load32(data+28)==a);
    memory.store32(data+32,0xdeadbeef);
    require(call(runtime,0x623AE665,{id,data+32})==0x80020190&&memory.load32(data+32)==0xdeadbeef);
    memory.store32(data+36,0);
    require(call(runtime,0xD979E9BF,{id,data+32,data+36})==0x800201a8);
    require(call(runtime,0xD979E9BF,{id,0xffffffff,0})==0x800200d3);
    owner.interrupts_enabled=false;require(call(runtime,0xD979E9BF,{id,data+32,0})==0x800201a7);owner.interrupts_enabled=true;
    require(call(runtime,0xED1410E0,{id})==0);
    require(call(runtime,0x623AE665,{id,data+32})==0x8002019d);
    require(owner.allocate(24)==a);
    // A thread option names its stack partition like an FPL: the locked volatile partition is
    // used even when the user partition cannot hold the stack (a game owning its memory).
    memory.store32(data+40,8);memory.store32(data+44,5);
    require(call(runtime,0x446D8DE6,{data,0x08804000,32,0x10000,0,data+40})==0x800200d2);
    owner.volatile_locked=true;
    std::vector<unsigned> held;while(const auto b=owner.allocate(0x8000))held.push_back(b);require(!held.empty());
    require(call(runtime,0x446D8DE6,{data,0x08804000,32,0x10000,0,0})==0x80020190);
    const auto thread=call(runtime,0x446D8DE6,{data,0x08804000,32,0x10000,0,data+40});require(thread<0x80000000);
    require(call(runtime,0x9FA03CD3,{thread})==0);
    memory.store32(data+44,0);
    require(call(runtime,0x446D8DE6,{data,0x08804000,32,0x10000,0,data+40})==0x80020190);
    memory.store32(data+44,3);
    require(call(runtime,0x446D8DE6,{data,0x08804000,32,0x10000,0,data+40})==0x800200d1);
    for(const auto b:held)owner.release(b,0x8000);
    require(!runtime.stopped());
}
// A lower-priority worker releases or deletes a pool while the original caller waits.
// In ordering cases that worker first starts a higher-priority second waiter.
void waiting(unsigned mode) {
    deleting=mode==1;second_thread=0;
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
    runtime.register_function(0x08804000,&noop,"entry");runtime.register_function(0x08804010,&second_wait,"second");
    runtime.register_function(0x08804020,&complete,"complete");runtime.register_function(0x08804030,&worker_free,"free");
    runtime.register_function(0x08804040,&worker_start,"start-second");
    pspnative::Kernel owner(runtime,image,0x08804000);kernel=&owner;owner.boot(0x08804000,"FPL wait");
    main_thread=psprecomp::runtime_thread_uid();const auto data=owner.allocate(256);owner.memory.store32(data,0x6c7066);
    output=data+16;timeout=data+32;owner.memory.store32(output,0xdeadbeef);
    pool=call(runtime,0xC07BB470,{data,2,mode==4?0x100u:0u,32,1,0});require(pool<0x80000000);
    require(call(runtime,0x623AE665,{pool,data+12})==0);block=owner.memory.load32(data+12);
    if(mode>=3)second_thread=call(runtime,0x446D8DE6,{data,0x08804010,16,4096,0,0});
    if(mode!=2) {
        const auto worker=call(runtime,0x446D8DE6,{data,mode>=3?0x08804040u:0x08804030u,48,4096,0,0});require(worker<0x80000000);
        require(call(runtime,0xF475845D,{worker,0,0})==0);
    }
    expected_thread=mode==4?second_thread:main_thread;
    expected_result=mode==1?0x800201b5u:mode==2?0x800201a8u:0;
    owner.memory.store32(timeout,2000);
    call(runtime,mode==5?0xE7282CB6:0xD979E9BF,{pool,output,mode==2?timeout:0},0x08804020);
    runtime.run(runtime.cpu().pc,64);require(runtime.stop_reason()=="FPL scenario completed");kernel=nullptr;
}
}
int main() {
    try {basics();for(unsigned mode=0;mode<6;++mode)waiting(mode);std::cout<<"FPL ownership, rotation, waits, free/delete wakeups, timeout and FIFO/priority order passed\n";return 0;}
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
