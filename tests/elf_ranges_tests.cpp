#include "fixture_elf.hpp"
#include "psprecomp/program_analysis.hpp"
#include <iostream>
#include <stdexcept>

void require(bool value) {if(!value)throw std::runtime_error("Executable section regression");}
int main() {
    try {
        auto bytes=fixture_elf();
        auto image=psprecomp::Elf32Image::from_bytes(bytes);
        psprecomp::GuestMemory memory;image.load_into(memory);
        auto program=psprecomp::analyze_program(image,memory,0x08804000);
        require(program.executable_ranges.size()==1);
        require(program.executable_ranges[0].start==0x08804000 && program.executable_ranges[0].end==0x08804020);
        require(!program.covered_entry_labels.contains(0x08804100));
        memory.protect_executable(0x08804000,32);memory.store32(0x08804100,123);
        fixture32(bytes,0x374,0x08805000);
        bool failed=false;
        try {auto bad=psprecomp::Elf32Image::from_bytes(bytes);(void)psprecomp::analyze_program(bad,memory,0x08804000);}catch(const std::exception&){failed=true;}
        require(failed);
        bytes=fixture_elf();bytes[48]=0;bytes[50]=0;
        image=psprecomp::Elf32Image::from_bytes(bytes);
        program=psprecomp::analyze_program(image,memory,0x08804000);
        require(program.executable_ranges.size()==1 && program.executable_ranges[0].end==0x08804200);
        std::cout<<"Mixed code/data segments, invalid sections and stripped-image fallback passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
