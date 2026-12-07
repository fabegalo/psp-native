#pragma once
#include <cstdint>
#include <string>
#include <vector>

inline void fixture32(std::vector<std::uint8_t>& bytes,unsigned at,unsigned value) {
    for(unsigned i=0;i<4;++i)bytes.at(at+i)=static_cast<std::uint8_t>(value>>(i*8));
}
inline std::vector<std::uint8_t> fixture_elf() {
    std::vector<std::uint8_t> bytes(0x500);
    auto u32=[&](unsigned at,unsigned value){fixture32(bytes,at,value);};
    auto u16=[&](unsigned at,unsigned value){bytes.at(at)=value&255;bytes.at(at+1)=(value>>8)&255;};
    auto text=[&](unsigned at,const std::string& value){for(char c:value)bytes.at(at++)=c;};
    text(0,std::string("\x7f" "ELF"));bytes[4]=1;bytes[5]=1;bytes[6]=1;
    u16(16,2);u16(18,8);u32(20,1);u32(24,0x08804000);u32(28,52);u32(32,0x340);
    u16(40,52);u16(42,32);u16(44,1);u16(46,40);u16(48,5);u16(50,4);
    u32(52,1);u32(56,0x100);u32(60,0x08804000);u32(64,0x08804000);
    u32(68,0x200);u32(72,0x1000);u32(76,7);u32(80,16);
    u32(0x100,0x03e00008);u32(0x110,0x03e00008);
    text(0x184,"kernel_test");u32(0x1a0,0x08804100);
    const char raw_names[]="\0.text\0.sceModuleInfo\0.data\0.shstrtab\0";
    const std::string names(raw_names,sizeof(raw_names));text(0x300,names);
    auto section=[&](unsigned i,const char* name,unsigned flags,unsigned address,unsigned offset,unsigned size,unsigned type=1) {
        const unsigned at=0x340+40*i;u32(at,static_cast<unsigned>(names.find(name)));u32(at+4,type);
        u32(at+8,flags);u32(at+12,address);u32(at+16,offset);u32(at+20,size);u32(at+32,4);
    };
    section(1,".text",6,0x08804000,0x100,32);
    section(2,".sceModuleInfo",3,0x08804080,0x180,52);
    section(3,".data",3,0x08804100,0x200,32);
    section(4,".shstrtab",0,0,0x300,static_cast<unsigned>(names.size()),3);
    return bytes;
}
