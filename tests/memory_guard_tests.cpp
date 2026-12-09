#include "psprecomp/guest_memory.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <utility>

int main() {
    try {
        psprecomp::GuestMemory memory;
        constexpr unsigned code=0x08804000;
        memory.store32(code,0x03e00008);
        memory.protect_executable(code,16);
        auto rejects=[&](auto operation) {
            bool failed=false;
            try { operation(); } catch (const std::exception&) { failed=true; }
            if (!failed || memory.load32(code)!=0x03e00008) throw std::runtime_error("Executable write was accepted");
        };
        rejects([&]{memory.store8(code,1);});
        rejects([&]{memory.store16(code|0x80000000u,1);});
        rejects([&]{memory.aot_store32(code|0x40000000u,1);});
        rejects([&]{memory.aot_fast_view().aot_store8(code,1);});
        rejects([&]{memory.aot_fast_view().aot_store16(code,1);});
        rejects([&]{memory.aot_fast_view().aot_store32(code,1);});
        rejects([&]{memory.zero(code-8,16);});
        rejects([&]{std::array<std::uint8_t,8> bytes{};memory.copy_in(code-4,bytes);});
        rejects([&]{memory.aot_copy_lz_match(code,code-16,4);});
        if (memory.raw_pointer(code,4) || !std::as_const(memory).raw_pointer(code,4)) throw std::runtime_error("Mutable executable pointer exposed");
        memory.aot_store32(code+16,123);
        if(memory.load32(code+16)!=123) throw std::runtime_error("Unprotected data write failed");
        // Generated stores test the guard before a resident cache line takes the write.
        memory.enable_data_cache();
        if(memory.aot_fast_view().aot_load32(code)!=0x03e00008) throw std::runtime_error("Cached code read failed");
        rejects([&]{memory.aot_fast_view().aot_store32(code,1);});
        rejects([&]{memory.aot_fast_view().aot_store8(code+3,1);});
        memory.aot_fast_view().aot_store32(code+32,9);
        if(memory.aot_fast_view().aot_load32(code+32)!=9) throw std::runtime_error("Cached data write beside code failed");
        std::cout << "CPU aliases, AOT views, bulk writes and mutable pointers preserve executable code\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
