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
        // Code on a page strictly inside a longer span, and data sharing a page with code, keep exact range checks.
        auto rejects_at=[&](unsigned target,auto operation){bool failed=false;try{operation();}catch(const std::exception&){failed=true;}if(!failed||memory.load32(target)!=0x03e00008)throw std::runtime_error("Executable page was written");};
        const unsigned inner=0x08900000+3*4096+128;memory.store32(inner,0x03e00008);memory.protect_executable(inner,8);
        auto rejects_inner=[&](auto operation){rejects_at(inner,operation);};
        rejects_inner([&]{memory.zero(0x08900000,5*4096);});
        rejects_inner([&]{std::array<std::uint8_t,3*4096> bytes{};memory.copy_in(0x08900000+4096+64,bytes);});
        memory.aot_fast_view().aot_store32(inner+64,7);memory.zero(inner+8,8);
        if(memory.load32(inner+64)!=7) throw std::runtime_error("Data beside executable code was rejected");
        // A short write ending in code that starts a page begins on the page before it.
        const unsigned edge=0x08A00000;memory.store32(edge,0x03e00008);memory.protect_executable(edge,8);
        rejects_at(edge,[&]{memory.zero(edge-4,8);});
        rejects_at(edge,[&]{std::array<std::uint8_t,2> bytes{};memory.copy_in(edge-1,bytes);});
        memory.store8(edge-1,5);if(memory.load8(edge-1)!=5) throw std::runtime_error("Data before executable code was rejected");
        // Generated stores test the guard before a resident cache line takes the write.
        memory.enable_data_cache();
        if(memory.aot_fast_view().aot_load32(code)!=0x03e00008||memory.aot_fast_view().aot_load32(inner)!=0x03e00008) throw std::runtime_error("Cached code read failed");
        rejects([&]{memory.aot_fast_view().aot_store32(code,1);});
        rejects([&]{memory.aot_fast_view().aot_store8(code+3,1);});
        rejects_inner([&]{memory.aot_fast_view().aot_store16(inner+6,1);});
        memory.aot_fast_view().aot_store32(code+32,9);
        if(memory.aot_fast_view().aot_load32(code+32)!=9) throw std::runtime_error("Cached data write beside code failed");
        std::cout << "CPU aliases, AOT views, bulk writes and mutable pointers preserve executable code\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
