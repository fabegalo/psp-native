#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include "psp_modules.hpp"
#include <iostream>
#include <source_location>
#include <stdexcept>

void require(bool value,std::source_location at=std::source_location::current()) {
    if(!value)throw std::runtime_error("Kernel thread ABI regression at line "+std::to_string(at.line()));
}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
int main() {
    try {
        psprecomp::Runtime runtime;
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
        runtime.register_function(0x08804000,&entry,"entry");
        pspnative::Kernel kernel(runtime,image,0x08804000);
        const std::string arguments(511,'a');kernel.boot(0x08804000,arguments);
        auto& cpu=runtime.cpu();auto& memory=runtime.memory();
        const auto local=cpu.gpr[26],args=cpu.gpr[5];
        require(local && cpu.gpr[4]==512 && (cpu.gpr[29]&15)==0);
        require(args==cpu.gpr[29]+64 && args+512==local);
        // A thread returns into the kernel's own stub, which lies in the kernel partition rather than the game's.
        require(cpu.gpr[31]>=0x08000000&&cpu.gpr[31]<0x08400000);
        require(memory.read_c_string(args,512)==arguments);
        runtime.invoke_import("ThreadManForUser",0x293B45B8,cpu);
        const auto thread_id=cpu.gpr[2];
        runtime.invoke_import("Kernel_Library",0x293B45B8,cpu);
        require(!runtime.stopped()&&thread_id&&cpu.gpr[2]==thread_id);
        runtime.invoke_import("ThreadManForKernel",0x293B45B8,cpu);
        require(!runtime.stopped()&&cpu.gpr[2]==thread_id);
        // sceKernelCheckThreadStack: the stack still free below the caller's sp.
        runtime.invoke_import("Kernel_Library",0xD13BDE95,cpu);const auto free_stack=cpu.gpr[2];
        require(free_stack>=0x100&&free_stack<0x100000);
        cpu.gpr[29]-=0x100;runtime.invoke_import("ThreadManForUser",0xD13BDE95,cpu);
        require(cpu.gpr[2]==free_stack-0x100);cpu.gpr[29]+=0x100;
        cpu.gpr[4]=args;cpu.gpr[5]=0;cpu.gpr[6]=0;cpu.gpr[7]=1;
        runtime.invoke_import("ThreadManForKernel",0xD6DA4BA1,cpu);
        const auto sema=cpu.gpr[2];require(sema&&sema<0x80000000);
        cpu.gpr[4]=sema;cpu.gpr[5]=1;cpu.gpr[6]=0;
        runtime.invoke_import("ThreadManForUser",0x3F53E640,cpu);require(cpu.gpr[2]==0);
        runtime.invoke_import("ThreadManForKernel",0x4E3A1105,cpu);require(cpu.gpr[2]==0);
        // sceKernelWaitSemaCB takes a signalled count like sceKernelWaitSema and checks the ID the same way.
        cpu.gpr[4]=sema;cpu.gpr[5]=1;runtime.invoke_import("ThreadManForUser",0x3F53E640,cpu);require(cpu.gpr[2]==0);
        cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0x6D212BAC,cpu);require(cpu.gpr[2]==0);
        cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0x6D212BAC,cpu);require(cpu.gpr[2]==0x80020199);cpu.gpr[4]=sema;
        runtime.invoke_import("ThreadManForKernel",0x28B6489C,cpu);require(cpu.gpr[2]==0);
        require(memory.load32(local+4)==0 && memory.load32(local+192)==psprecomp::runtime_thread_uid());
        require(memory.load32(local+248)==UINT32_MAX && memory.load32(local+252)==UINT32_MAX);
        require(memory.load32(memory.load32(local+200))==psprecomp::runtime_thread_uid());
        const auto data=kernel.allocate(129,512);require(data && !(data&511));
        auto transfer=[&](unsigned nid,unsigned dest,unsigned value,unsigned size){
            cpu.gpr[4]=dest;cpu.gpr[5]=value;cpu.gpr[6]=size;
            runtime.invoke_import("Kernel_Library",nid,cpu);
            require(!runtime.stopped()&&cpu.gpr[2]==dest);
        };
        transfer(0xA089ECA4,data+1,0x1ab,13);
        transfer(0x1839852A,data+32,data+1,13);
        require(memory.load8(data)==0&&memory.load8(data+14)==0&&memory.load8(data+45)==0);
        for(unsigned i=0;i<13;++i)require(memory.load8(data+32+i)==0xab);
        transfer(0xA089ECA4,data,0,64);
        require(memory.load32(data+32)==0);
        transfer(0x1839852A,0,0,0);
        memory.store32(data,0x1234);kernel.release(data,129);
        require(kernel.allocate(129,512)==data && memory.load32(data)==0);
        memory.store32(data,0x7763);kernel.working_directory()="disc0:/PARENT/";
        cpu.gpr[4]=data;cpu.gpr[5]=0x200;cpu.gpr[6]=1;
        runtime.invoke_import("ThreadManForUser",0x55C20A00,cpu);const auto event=cpu.gpr[2];
        cpu.gpr[4]=event;cpu.gpr[5]=2;runtime.invoke_import("ThreadManForUser",0x1FB15A32,cpu);
        memory.store32(data+8,52);cpu.gpr[5]=data+8;runtime.invoke_import("ThreadManForUser",0xA66B0120,cpu);
        require(cpu.gpr[2]==0&&memory.load32(data+12)==0x7763&&memory.load32(data+44)==0x200);
        require(memory.load32(data+48)==1&&memory.load32(data+52)==3&&memory.load32(data+56)==0);
        cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=16;cpu.gpr[7]=512;cpu.gpr[8]=0;cpu.gpr[9]=0;
        runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);const auto child=cpu.gpr[2];require(child<0x80000000);
        runtime.invoke_import("Kernel_Library",0x092968F4,cpu);require(cpu.gpr[2]==1);
        runtime.invoke_import("Kernel_Library",0xB55249D2,cpu);require(cpu.gpr[2]==0);
        runtime.invoke_import("ThreadManForUser",0x3AD58B8C,cpu);require(cpu.gpr[2]==0x80000031);
        cpu.gpr[4]=1;runtime.invoke_import("Kernel_Library",0x5F10D406,cpu);
        runtime.invoke_import("ThreadManForUser",0x3AD58B8C,cpu);require(cpu.gpr[2]==1);
        runtime.invoke_import("ThreadManForUser",0x3AD58B8C,cpu);require(cpu.gpr[2]==0);
        runtime.invoke_import("Kernel_Library",0xB55249D2,cpu);require(cpu.gpr[2]==1);
        kernel.working_directory()="disc0:/NEW/";cpu.gpr[4]=child;cpu.gpr[5]=12;cpu.gpr[6]=data;
        runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);require(psprecomp::runtime_thread_uid()!=child);
        cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0x27E22EC2,cpu);require(psprecomp::runtime_thread_uid()!=child);
        cpu.gpr[4]=1;runtime.invoke_import("ThreadManForUser",0x27E22EC2,cpu);
        require(psprecomp::runtime_thread_uid()==child&&kernel.working_directory()=="disc0:/PARENT/");
        require(cpu.gpr[4]==12&&memory.load32(cpu.gpr[5])==0x7763&&cpu.gpr[5]==cpu.gpr[29]+64);
        cpu.gpr[4]=data;cpu.gpr[5]=0;cpu.gpr[6]=0;cpu.gpr[7]=1;
        runtime.invoke_import("ThreadManForUser",0xD6DA4BA1,cpu);const auto semaphore=cpu.gpr[2];
        cpu.gpr[4]=semaphore;cpu.gpr[5]=1;cpu.gpr[6]=0;
        runtime.invoke_import("ThreadManForUser",0x4E3A1105,cpu);require(psprecomp::runtime_thread_uid()!=child);
        memory.store32(data,108);memory.store32(data+104,0x12345678);
        cpu.gpr[4]=child;cpu.gpr[5]=data;
        runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
        require(cpu.gpr[2]==0&&memory.load32(data)==104&&memory.load32(data+104)==0x12345678);
        require(memory.load32(data+40)==4&&memory.load32(data+68)==3&&memory.load32(data+72)==semaphore);
        {   // sceKernelSysClock2USecWide: seconds and microseconds of a 64-bit clock passed in a0:a1.
            const std::uint64_t clock=0x123456789ull;cpu.gpr[4]=unsigned(clock);cpu.gpr[5]=unsigned(clock>>32);cpu.gpr[6]=data;cpu.gpr[7]=data+4;
            runtime.invoke_import("ThreadManForUser",0xE1619D7C,cpu);
            require(cpu.gpr[2]==0&&memory.load32(data)==clock/1000000&&memory.load32(data+4)==clock%1000000);
        }
        {   // sceKernelChangeCurrentThreadAttr: only the calling thread's VFPU attribute changes.
            auto change=[&](unsigned clear,unsigned set){cpu.gpr[4]=clear;cpu.gpr[5]=set;runtime.invoke_import("ThreadManForUser",0xEA748E31,cpu);return cpu.gpr[2];};
            auto attributes=[&]{memory.store32(data,108);cpu.gpr[4]=0;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);require(cpu.gpr[2]==0);return memory.load32(data+36);};
            const auto before=attributes();
            require(change(0,0x80000000)==0x8002006a&&change(0x100,0)==0x8002006a&&attributes()==before);
            require(change(0,0x4000)==0&&attributes()==(before|0x4000));
            require(change(0x4000,0)==0&&attributes()==(before&~0x4000u));
            require(change(0,before&0x4000)==0&&attributes()==before);
        }
        {   // Retail DIP switches leave the hardware profilers disabled: both references are NULL.
            runtime.invoke_import("ThreadManForUser",0x64D4540E,cpu);require(cpu.gpr[2]==0);
            runtime.invoke_import("ThreadManForUser",0x8218B4DD,cpu);require(cpu.gpr[2]==0);
        }
        {   // sceKernelSuspendThread/ResumeThread on the child waiting for the semaphore (threadman.prx states).
            auto call=[&](unsigned nid,unsigned id){cpu.gpr[4]=id;runtime.invoke_import("ThreadManForUser",nid,cpu);return cpu.gpr[2];};
            auto status=[&]{memory.store32(data,108);cpu.gpr[4]=child;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);require(cpu.gpr[2]==0);return memory.load32(data+40);};
            require(call(0x9944F31F,0)==0x80020197&&call(0x9944F31F,psprecomp::runtime_thread_uid())==0x80020197);
            require(call(0x9944F31F,0x7ffffff0)==0x80020198&&call(0x75156E8F,child)==0x800201a5);
            require(call(0x9944F31F,child)==0&&status()==12&&call(0x9944F31F,child)==0x800201a3);
            // The satisfied wait leaves the child suspended: it takes the count but is not dispatched.
            cpu.gpr[4]=semaphore;cpu.gpr[5]=1;runtime.invoke_import("ThreadManForUser",0x3F53E640,cpu);
            require(cpu.gpr[2]==0&&psprecomp::runtime_thread_uid()!=child&&status()==8);
            require(call(0x75156E8F,child)==0&&psprecomp::runtime_thread_uid()==child);
        }
        cpu.gpr[4]=semaphore;cpu.gpr[5]=1;
        runtime.invoke_import("ThreadManForUser",0x3F53E640,cpu);require(psprecomp::runtime_thread_uid()==child);
        kernel.working_directory()="disc0:/CHILD/";cpu.gpr[4]=0;cpu.gpr[5]=80;runtime.invoke_import("ThreadManForUser",0x71BC9871,cpu);
        require(psprecomp::runtime_thread_uid()!=child&&kernel.working_directory()=="disc0:/NEW/");
        cpu.gpr[4]=child;runtime.invoke_import("ThreadManForUser",0x616403BA,cpu);require(cpu.gpr[2]==0);
        runtime.invoke_import("ThreadManForUser",0x616403BA,cpu);require(cpu.gpr[2]==0x800201a2);
        cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
        require(cpu.gpr[2]==0&&memory.load32(data+40)==16&&memory.load32(data+80)==0x800201ac);
        runtime.invoke_import("ThreadManForUser",0x9FA03CD3,cpu);require(cpu.gpr[2]==0);
        memory.store32(data,0x6263);cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=123;
        runtime.invoke_import("ThreadManForUser",0xE81CAF8F,cpu);const auto callback=cpu.gpr[2];require(kernel.has_callback(callback));
        cpu.gpr[4]=callback;runtime.invoke_import("LoadExecForUser",0x4AC57943,cpu);require(kernel.exit_callback==callback);
        kernel.notify(callback,9);runtime.invoke_import("ThreadManForUser",0xEDBA5844,cpu);
        require(!runtime.stopped()&&cpu.gpr[2]==0&&!kernel.has_callback(callback)&&kernel.exit_callback==0);
        runtime.invoke_import("ThreadManForUser",0xEDBA5844,cpu);require(cpu.gpr[2]==0x800201a1);
        // impose's "quit the game" (loadexec+0x1920) without an exit callback keeps the request, and the
        // callback the application registers afterwards is notified at once with argument 0.
        runtime.invoke_import("LoadExecForKernel",0x1F08547A,cpu);require(cpu.gpr[2]==0x8002014d&&kernel.exit_requested);
        cpu.gpr[4]=0x7fff;runtime.invoke_import("LoadExecForUser",0x4AC57943,cpu);require(cpu.gpr[2]==0&&kernel.exit_callback==0);
        cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=0;
        runtime.invoke_import("ThreadManForUser",0xE81CAF8F,cpu);const auto exit_cb=cpu.gpr[2];
        cpu.gpr[4]=exit_cb;runtime.invoke_import("LoadExecForUser",0x4AC57943,cpu);
        require(cpu.gpr[2]==0&&kernel.exit_callback==exit_cb&&kernel.callback_notifications(exit_cb)==1);
        runtime.invoke_import("LoadExecForKernel",0x1F08547A,cpu);require(cpu.gpr[2]==0&&kernel.callback_notifications(exit_cb)==2);
        cpu.gpr[4]=exit_cb;runtime.invoke_import("ThreadManForUser",0xEDBA5844,cpu);require(cpu.gpr[2]==0);
        {
            // sceKernelCancelSema: a negative count restores the creation count, one above the maximum is
            // illegal, the woken count is reported.
            cpu.gpr[4]=data;cpu.gpr[5]=0;cpu.gpr[6]=1;cpu.gpr[7]=3;
            runtime.invoke_import("ThreadManForUser",0xD6DA4BA1,cpu);const auto cancel=cpu.gpr[2];
            cpu.gpr[4]=cancel;cpu.gpr[5]=1;runtime.invoke_import("ThreadManForUser",0x58B1F937,cpu);require(cpu.gpr[2]==0);
            memory.store32(data+0x40,7);cpu.gpr[4]=cancel;cpu.gpr[5]=unsigned(-1);cpu.gpr[6]=data+0x40;
            runtime.invoke_import("ThreadManForUser",0x8FFDF9A2,cpu);require(cpu.gpr[2]==0&&memory.load32(data+0x40)==0);
            cpu.gpr[4]=cancel;cpu.gpr[5]=2;runtime.invoke_import("ThreadManForUser",0x58B1F937,cpu);require(cpu.gpr[2]==0x800201ad);
            cpu.gpr[4]=cancel;cpu.gpr[5]=1;runtime.invoke_import("ThreadManForUser",0x58B1F937,cpu);require(cpu.gpr[2]==0);
            cpu.gpr[4]=cancel;cpu.gpr[5]=4;cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0x8FFDF9A2,cpu);require(cpu.gpr[2]==0x800201bd);
            cpu.gpr[4]=cancel;cpu.gpr[5]=3;runtime.invoke_import("ThreadManForUser",0x8FFDF9A2,cpu);require(cpu.gpr[2]==0);
            cpu.gpr[4]=cancel;cpu.gpr[5]=3;runtime.invoke_import("ThreadManForUser",0x58B1F937,cpu);require(cpu.gpr[2]==0);
            cpu.gpr[4]=0x7fff;runtime.invoke_import("ThreadManForUser",0x8FFDF9A2,cpu);require(cpu.gpr[2]==0x80020199);
            cpu.gpr[4]=cancel;runtime.invoke_import("ThreadManForUser",0x28B6489C,cpu);
        }
        {   // sceKernelExitDeleteThread deletes the exiting thread once another runs: its UID is gone and
            // its stack is free again (a firmware dialog creating short worker threads must not exhaust memory).
            const auto main=psprecomp::runtime_thread_uid();
            cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=16;cpu.gpr[7]=0x10000;cpu.gpr[8]=0;cpu.gpr[9]=0;
            runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);const auto worker=cpu.gpr[2];require(worker<0x80000000);
            memory.store32(data,108);cpu.gpr[4]=worker;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
            require(cpu.gpr[2]==0);const auto stack=memory.load32(data+48);
            cpu.gpr[4]=worker;cpu.gpr[5]=0;cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);
            require(psprecomp::runtime_thread_uid()==worker);
            cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0x809CE29B,cpu);
            require(!runtime.stopped()&&psprecomp::runtime_thread_uid()==main);
            memory.store32(data,108);cpu.gpr[4]=worker;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
            require(cpu.gpr[2]==0x80020198);
            const auto again=kernel.allocate(0x10000,256,true);require(again==stack);kernel.release(again,0x10000);
        }
        {   // A game may read the status of a thread asleep in a device wait (God of War: Ghost of Sparta does while a
            // disc read of its sound streamer is pending): it reports a wait on an existing kernel event.
            const auto main=psprecomp::runtime_thread_uid();
            cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=100;cpu.gpr[7]=0x1000;cpu.gpr[8]=0;cpu.gpr[9]=0;
            runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);const auto observer=cpu.gpr[2];require(observer<0x80000000);
            cpu.gpr[4]=observer;cpu.gpr[5]=0;cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);
            require(psprecomp::runtime_thread_uid()==main);
            bool arrived=false;kernel.wait_device([&]()->std::optional<unsigned>{return arrived?std::optional<unsigned>{7}:std::nullopt;});
            require(psprecomp::runtime_thread_uid()==observer);
            memory.store32(data,104);cpu.gpr[4]=main;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
            require(cpu.gpr[2]==0&&memory.load32(data+40)==4&&memory.load32(data+72)!=0);const auto event=memory.load32(data+72);
            memory.store32(data,52);cpu.gpr[4]=event;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0xA66B0120,cpu);
            require(cpu.gpr[2]==0&&memory.load32(data+48)==1);
            arrived=true;cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0x809CE29B,cpu);
            require(psprecomp::runtime_thread_uid()==main&&cpu.gpr[2]==7);
        }
        {   // The main module's start thread is deleted when it ends: its stack returns to the user partition
            // before the game sizes its heap from the memory still free (LEGO Batman's CHEMICALWORKS needs it).
            const auto boot=psprecomp::runtime_thread_uid();
            memory.store32(data,108);cpu.gpr[4]=boot;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
            require(cpu.gpr[2]==0);const auto stack=memory.load32(data+48),size=memory.load32(data+52);require(size==0x40000);
            cpu.gpr[4]=data;cpu.gpr[5]=0x08804000;cpu.gpr[6]=32;cpu.gpr[7]=0x1000;cpu.gpr[8]=0;cpu.gpr[9]=0;
            runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);const auto next=cpu.gpr[2];require(next<0x80000000);
            cpu.gpr[4]=next;cpu.gpr[5]=0;cpu.gpr[6]=0;runtime.invoke_import("ThreadManForUser",0xF475845D,cpu);
            require(psprecomp::runtime_thread_uid()==boot);
            cpu.gpr[4]=0;runtime.invoke_import("ThreadManForUser",0xAA73C935,cpu);
            require(!runtime.stopped()&&psprecomp::runtime_thread_uid()==next);
            memory.store32(data,108);cpu.gpr[4]=boot;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
            require(cpu.gpr[2]==0x80020198);
            const auto again=kernel.allocate(size,256,true);require(again==stack);kernel.release(again,size);
        }
        {   // module_start_thread_parameter {count, priority, stack size, attributes} sets the game's start thread
            // (LEGO Batman: 0x20, 1 KiB, user); missing or zero fields keep priority 32 and a 256 KiB stack.
            memory.store32(data,3);memory.store32(data+4,0x20);memory.store32(data+8,0x400);memory.store32(data+12,0x80000000);
            std::vector<pspnative::PrxFunction> variables{{"",0,0,0xF01D73A7,data+64},{"",0,0,0x0F7C276C,data}};
            auto start=pspnative::module_start_thread(memory,variables);
            require(start.priority==0x20&&start.stack_size==0x400&&start.attributes==0x80000000);
            memory.store32(data,1);memory.store32(data+4,0);start=pspnative::module_start_thread(memory,variables);
            require(start.priority==32&&start.stack_size==256*1024&&start.attributes==0);
            variables.pop_back();start=pspnative::module_start_thread(memory,variables);require(start.stack_size==256*1024);
            // SCE_KERNEL_TH_LOW_STACK takes the stack from the low end of the user partition.
            for(const unsigned attributes:{0u,0x00400000u}){
                cpu.gpr[4]=data+32;cpu.gpr[5]=0x08804000;cpu.gpr[6]=40;cpu.gpr[7]=0x1000;cpu.gpr[8]=attributes;cpu.gpr[9]=0;
                memory.store32(data+32,0x63617473);memory.store32(data+36,0x6b);  // "stack"
                runtime.invoke_import("ThreadManForUser",0x446D8DE6,cpu);const auto thread=cpu.gpr[2];require(thread<0x80000000);
                memory.store32(data,108);cpu.gpr[4]=thread;cpu.gpr[5]=data;runtime.invoke_import("ThreadManForUser",0x17C1684E,cpu);
                const auto base=memory.load32(data+48);require(attributes?base<0x09000000:base>0x09800000);
                cpu.gpr[4]=thread;runtime.invoke_import("ThreadManForUser",0x9FA03CD3,cpu);require(cpu.gpr[2]==0);
            }
        }
        runtime.invoke_import("SysMemUserForUser",0xACBD88CA,cpu);
        const auto partition_size=cpu.gpr[2];
        require(!runtime.stopped()&&partition_size==memory.size()-0x800000u);
        runtime.invoke_import("SysMemUserForUser",0xF919F628,cpu);
        require(!runtime.stopped()&&cpu.gpr[2]<partition_size);
        for(const auto version:{0x03070010u,0x0307ffffu}) {
            cpu.gpr[4]=version;runtime.invoke_import("SysMemUserForUser",0x342061E5,cpu);
            require(!runtime.stopped()&&cpu.gpr[2]==0&&kernel.compiled_sdk==version);
        }
        for(const auto version:{0x06030010u,0x06040000u,0x0605ffffu}){
            cpu.gpr[4]=version;runtime.invoke_import("SysMemUserForUser",0x1B4217BC,cpu);
            require(!runtime.stopped()&&cpu.gpr[2]==0&&kernel.compiled_sdk==version);
        }
        cpu.gpr[4]=0x03090500;runtime.invoke_import("SysMemUserForUser",0xEBD5C3E6,cpu);
        require(!runtime.stopped()&&cpu.gpr[2]==0&&kernel.compiled_sdk==0x03090500);
        runtime.invoke_import("SysMemUserForUser",0xFC114573,cpu);
        require(cpu.gpr[2]==kernel.compiled_sdk);
        cpu.gpr[4]=0x03080000;runtime.invoke_import("SysMemUserForUser",0x342061E5,cpu);
        require(runtime.stopped()&&kernel.compiled_sdk==0x03090500);
        std::cout<<"Thread-local ABI, copied arguments, partition reuse and SDK variant validation passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
