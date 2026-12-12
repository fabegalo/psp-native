#include "disc_identity.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>

void require(bool value) {if(!value)throw std::runtime_error("Original disc/module identity regression");}
int main() {
    const auto root=std::filesystem::temp_directory_path()/("psp-disc-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    try {
        const std::vector<std::uint8_t> elf{0x7f,'E','L','F'};
        const auto path=root/"module";
        auto write=[&](const std::vector<std::uint8_t>& bytes){std::ofstream out(path,std::ios::binary);out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());};
        write(elf);
        {pspnative::Content disc(path);require(pspnative::disc_contains_module(disc,elf,""));}
        {pspnative::Content disc(path);require(!pspnative::disc_contains_module(disc,elf,std::string(64,'0')));}
        {pspnative::Content disc(path);require(!pspnative::disc_contains_module(disc,std::vector<std::uint8_t>{0x7f,'E','L','F',0},""));}
        write({'~','P','S','P'});
        {pspnative::Content disc(path);require(!pspnative::disc_contains_module(disc,elf,""));}
        {pspnative::Content disc(path);require(!pspnative::disc_contains_module(disc,elf,std::string(64,'0')));}
        {pspnative::Content disc(path);require(pspnative::disc_contains_module(disc,elf,"af30dc002d33306e3aed63498585e9679ad831a37bfe332ac6d0d94e614f368d"));}
        write({'~','P','S','P',0});
        {pspnative::Content disc(path);require(!pspnative::disc_contains_module(disc,elf,"af30dc002d33306e3aed63498585e9679ad831a37bfe332ac6d0d94e614f368d"));}
        std::filesystem::remove_all(root);
        std::cout<<"Plain and encrypted original identity, wrong disc and altered bytes passed\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<error.what()<<'\n';std::filesystem::remove_all(root);return 1;
    }
}
