#include "fixture_elf.hpp"
#include "psp_storage.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <source_location>

void require(bool v,const std::source_location where=std::source_location::current()){if(!v)throw std::runtime_error("Storage contract regression at line "+std::to_string(where.line()));}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
int main(){try{
    const auto root=std::filesystem::temp_directory_path()/("psp-native-storage-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    {
        std::vector<std::uint8_t> iso(22*2048);
        auto both=[&](unsigned p,unsigned v){for(unsigned i=0;i<4;++i){iso[p+i]=v>>(8*i);iso[p+4+i]=v>>(24-8*i);}};
        constexpr unsigned pvd=16*2048,record=20*2048;
        iso[pvd]=1;std::copy_n("CD001",5,iso.begin()+pvd+1);iso[pvd+6]=1;both(pvd+80,22);iso[pvd+129]=8;iso[pvd+130]=8;
        iso[pvd+156]=34;iso[pvd+181]=2;both(pvd+158,20);both(pvd+166,2048);
        iso[record]=42;iso[record+32]=8;std::copy_n("DATA.BIN",8,iso.begin()+record+33);both(record+2,21);both(record+10,16);
        for(unsigned i=0;i<16;++i)iso[21*2048+i]=static_cast<std::uint8_t>(i);
        {std::ofstream output(root/"disc.iso",std::ios::binary);output.write(reinterpret_cast<const char*>(iso.data()),iso.size());require(bool(output));}
        pspnative::Content disc(root/"disc.iso");psprecomp::Runtime runtime;
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
        auto& m=runtime.memory();m.enable_data_cache();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
        pspnative::StorageServices storage(kernel,&disc,root/"ms0");
        auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;runtime.invoke_import("IoFileMgrForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
        constexpr unsigned name=0x08900000,result=0x08900100,data=0x08910000;
        auto path=[&](const std::string& value){m.copy_in(name,std::span(reinterpret_cast<const std::uint8_t*>(value.c_str()),value.size()+1));};
        path("disc0:/data.bin");const auto fd=call(0x89AA9906,{name,1,0777});require(fd<0x80000000);
        require(call(0x3251EA56,{fd,result})==1);require(call(0xA0B5A7C2,{fd,data,16})==0x80020329);
        storage.pump();require(call(0xE23EEC33,{fd,result})==0&&m.load32(result)==fd);
        m.store32(data,0xeeeeeeee);require(call(0xA0B5A7C2,{fd,data,32})==0&&m.load32(data)==0xeeeeeeee);
        storage.pump();require(m.load32(data)==0x03020100&&call(0xE23EEC33,{fd,result})==0&&m.load32(result)==16&&m.load32(result+4)==0);
        require(call(0x71B19E77,{fd,0,0xfffffffe,0xffffffff,2})==0);storage.pump();require(call(0xE23EEC33,{fd,result})==0&&m.load32(result)==14);
        require(call(0xA0B5A7C2,{fd,data,2})==0);storage.pump();require(call(0xE23EEC33,{fd,result})==0&&m.load16(data)==0x0f0e);
        require(call(0xFF5940B6,{fd})==0&&call(0x3251EA56,{fd,result})==1);storage.pump();require(call(0xE23EEC33,{fd,result})==0&&call(0x810C4BC3,{fd})==0x80020323);
        path("disc0:/missing.bin");const auto missing=call(0x89AA9906,{name,1,0});storage.pump();require(call(0xE23EEC33,{missing,result})==0&&m.load32(result)==0x80010002&&m.load32(result+4)==0xffffffff&&call(0xE23EEC33,{missing,result})==0x80020323);
        {std::ofstream output(root/"ms0"/"Save.dat",std::ios::binary);output<<"persist";require(bool(output));}
        path("ms0:/");const auto directory=call(0xB29DDF9C,{name});m.zero(data,352);
        require(call(0xE3EB004C,{directory,data})==1&&m.load32(data+8)==7&&m.read_c_string(data+88,256)=="Save.dat"&&call(0xE3EB004C,{directory,data})==0&&call(0xEB092469,{directory})==0);
        path("ms0:/../disc.iso");require(call(0xB29DDF9C,{name})==0x80010002);
        path("ms0:");m.store32(result,data);require(call(0x54F5FB11,{name,0x02425818,result,4,0,0})==0&&m.load32(data+4)<=m.load32(data)&&m.load32(data+12)==512&&m.load32(data+16)==64);
        require(std::filesystem::file_size(root/"disc.iso")==iso.size());
    }
    require(std::filesystem::equivalent(root.parent_path(),std::filesystem::temp_directory_path())&&root.filename().string().starts_with("psp-native-storage-"));
    std::filesystem::remove_all(root);
    std::cout<<"Read-only disc async completion, physical reads, seek/close, errors and persistent directory/capacity contracts passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
