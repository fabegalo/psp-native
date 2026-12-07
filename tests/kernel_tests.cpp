#include "fixture_elf.hpp"
#include "psp_kernel.hpp"
#include <iostream>
#include <stdexcept>

void require(bool value) {if(!value)throw std::runtime_error("Kernel thread ABI regression");}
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
        require(memory.read_c_string(args,512)==arguments);
        require(memory.load32(local+4)==0 && memory.load32(local+192)==psprecomp::runtime_thread_uid());
        require(memory.load32(local+248)==UINT32_MAX && memory.load32(local+252)==UINT32_MAX);
        require(memory.load32(memory.load32(local+200))==psprecomp::runtime_thread_uid());
        const auto data=kernel.allocate(129,512);require(data && !(data&511));
        memory.store32(data,0x1234);kernel.release(data,129);
        require(kernel.allocate(129,512)==data && memory.load32(data)==0);
        std::cout<<"Thread-local ABI, copied arguments, stack layout and partition reuse passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
