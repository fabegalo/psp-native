#include "content.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>

void require(bool condition) { if (!condition) throw std::runtime_error("Content regression failed"); }
void put32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes[at+i] = static_cast<std::uint8_t>(value >> (8*i));
}
void put_both(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
    put32(bytes,at,value);
    for (unsigned i=0;i<4;++i) bytes[at+4+i]=static_cast<std::uint8_t>(value>>(8*(3-i)));
}
int main() {
    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() / ("psp-native-content-" + unique);
    std::filesystem::create_directory(root);
    auto write = [&](const std::vector<std::uint8_t>& b) {
        std::ofstream out(root/"input.pbp", std::ios::binary);
        out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        if (!out) throw std::runtime_error("Fixture write failed");
    };
    try {
        std::vector<std::uint8_t> pbp(44);
        pbp[1]='P'; pbp[2]='B'; pbp[3]='P'; put32(pbp,4,0x10000);
        for (unsigned i=0;i<8;++i) put32(pbp,8+4*i, i==7 ? 44 : 40);
        pbp[40]=0x7f;pbp[41]='E';pbp[42]='L';pbp[43]='F';
        write(pbp);
        {
            pspnative::Content c(root/"input.pbp");
            require(c.container()=="pbp" && c.entries().size()==1);
            require(c.entries()[0].path=="DATA.PSP" && c.format(c.entries()[0])=="elf");
            std::array<std::uint8_t,8> bytes{};
            require(c.read_entry(0,1,bytes)==3 && bytes[0]=='E' && bytes[2]=='F' && bytes[3]==0);
            require(c.read_entry(0,4,bytes)==0 && c.read_entry(0,UINT64_MAX,bytes)==0);
            require(c.byte_size()==44&&c.read_entry(pspnative::Entry{"raw",41,3},0,bytes)==3&&bytes[0]=='E'&&bytes[2]=='F');
            bool outside=false;try{c.read_entry(pspnative::Entry{"raw",44,UINT64_MAX},0,bytes);}catch(const std::exception&){outside=true;}require(outside);
            bool invalid=false;
            try { c.read_entry(1,0,bytes); } catch (const std::exception&) { invalid=true; }
            require(invalid);
            c.extract(c.entries()[0], root/"payload");
            require(std::filesystem::file_size(root/"payload")==4);
            bool rejected=false;
            try { c.extract(c.entries()[0],root/"payload"); } catch (const std::exception&) { rejected=true; }
            require(rejected && std::filesystem::file_size(root/"payload")==4);
        }
        put32(pbp,8+4*7,39); // Overlapping/backward payload boundary must not be accepted.
        write(pbp);
        bool rejected=false;
        try { pspnative::Content c(root/"input.pbp"); } catch (const std::exception&) { rejected=true; }
        require(rejected);
        pbp.resize(7);write(pbp);rejected=false;
        try { pspnative::Content c(root/"input.pbp"); } catch (const std::exception&) { rejected=true; }
        require(rejected);
        require(pspnative::json_string("a\n\"\\") == "\"a\\u000a\\\"\\\\\"");
        std::vector<std::uint8_t> iso(22*2048);
        const std::size_t pvd=16*2048;
        iso[pvd]=1;
        for (unsigned i=0;i<5;++i) iso[pvd+1+i]=static_cast<std::uint8_t>("CD001"[i]);
        iso[pvd+6]=1;put_both(iso,pvd+80,22);
        iso[pvd+129]=8;iso[pvd+130]=8;
        iso[pvd+156]=34;iso[pvd+181]=2;
        put_both(iso,pvd+158,20);put_both(iso,pvd+166,2048);
        const std::size_t record=20*2048;
        iso[record]=42;iso[record+32]=9;
        for (unsigned i=0;i<9;++i) iso[record+33+i]=static_cast<std::uint8_t>("EBOOT.BIN"[i]);
        put_both(iso,record+2,21);put_both(iso,record+10,4);
        iso[21*2048]=0x7f;iso[21*2048+1]='E';iso[21*2048+2]='L';iso[21*2048+3]='F';
        write(iso);
        {
            pspnative::Content c(root/"input.pbp");
            require(c.container()=="iso9660" && c.entries().size()==1);
            require(c.entries()[0].path=="EBOOT.BIN" && c.format(c.entries()[0])=="elf");
        }
        put_both(iso,record+10,0xFFFFFFFF);write(iso);rejected=false;
        try { pspnative::Content c(root/"input.pbp"); } catch (const std::exception&) { rejected=true; }
        require(rejected);
        put_both(iso,record+10,4);iso[record+6]^=1;write(iso);rejected=false;
        try { pspnative::Content c(root/"input.pbp"); } catch (const std::exception&) { rejected=true; }
        require(rejected);
        std::filesystem::remove_all(root);
        std::cout << "PBP/ISO extraction, malformed extents, no-overwrite and JSON escaping passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
