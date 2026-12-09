#include "psprecomp/runtime.hpp"
#include <iostream>
#include <stdexcept>

namespace {
unsigned pumps{};
void require(bool value) {if(!value) throw std::runtime_error("AOT checkpoint regression");}
void switch_thread(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {
    ++pumps;
    require(cpu.pc==0x08800010);
    require(cpu.gpr[16]==3);  // the fourth checkpoint of a four-dispatch interval reaches the boundary
    cpu.pc=0x08800020;
    cpu.gpr[16]=42;
    psprecomp::set_runtime_thread_identity(2,"next");
}
void loop(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    while(runtime.aot_checkpoint(cpu,0x08800010)) ++cpu.gpr[16];
}
void next(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu) {
    require(cpu.gpr[16]==42 && pumps==1);
    runtime.stop("switched");
}
}
int main() {
    try {
        psprecomp::Runtime runtime;
        runtime.register_function(0x08800010,&loop,"loop");
        runtime.register_function(0x08800020,&next,"next");
        psprecomp::set_runtime_thread_identity(1,"loop");
        psprecomp::set_runtime_starvation_hook(&switch_thread,4);
        runtime.run(0x08800010,16);
        psprecomp::set_runtime_starvation_hook(nullptr,0);
        require(runtime.stop_reason()=="switched");
        require(!runtime.aot_checkpoint(runtime.cpu(),0x08800030));
        std::cout<<"Native loops yield with the complete replacement thread context\n";
        return 0;
    } catch(const std::exception& e) {
        psprecomp::set_runtime_starvation_hook(nullptr,0);
        std::cerr<<e.what()<<'\n';return 1;
    }
}
