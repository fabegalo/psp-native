#include "fixture_elf.hpp"
#include "psp_storage.hpp"
#include <fstream>
#include <optional>
#include <iostream>
#include <stdexcept>
#include <source_location>

void require(bool v,const std::source_location where=std::source_location::current()){if(!v)throw std::runtime_error("Storage contract regression at line "+std::to_string(where.line()));}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
int main(){try{
    const auto root=std::filesystem::temp_directory_path()/("psp-native-storage-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    for(const std::string umd_data:{"UCUS-00000|0000000000000000|0001|G","UCUS-00000|0000000000000000|0001|V",""}){
        // UMD0: disc info (umd9660 devctl 0x01F20001): type word at out+4 from the disc's media class.
        std::vector<std::uint8_t> iso(22*2048);
        auto both=[&](unsigned p,unsigned v){for(unsigned i=0;i<4;++i){iso[p+i]=v>>(8*i);iso[p+4+i]=v>>(24-8*i);}};
        constexpr unsigned pvd=16*2048,record=20*2048;
        iso[pvd]=1;std::copy_n("CD001",5,iso.begin()+pvd+1);iso[pvd+6]=1;both(pvd+80,22);iso[pvd+129]=8;iso[pvd+130]=8;
        iso[pvd+156]=34;iso[pvd+181]=2;both(pvd+158,20);both(pvd+166,2048);
        const std::string file=umd_data.empty()?"OTHER.BIN":"UMD_DATA.BIN";
        iso[record]=std::uint8_t(34+file.size()+(file.size()%2?0:1));iso[record+32]=std::uint8_t(file.size());
        std::copy(file.begin(),file.end(),iso.begin()+record+33);both(record+2,21);both(record+10,unsigned(std::max<std::size_t>(umd_data.size(),1)));
        std::copy(umd_data.begin(),umd_data.end(),iso.begin()+21*2048);
        const auto image_path=root/"umd.iso";
        {std::ofstream output(image_path,std::ios::binary);output.write(reinterpret_cast<const char*>(iso.data()),iso.size());require(bool(output));}
        pspnative::Content disc(image_path);psprecomp::Runtime runtime;
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
        pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
        pspnative::StorageServices storage(kernel,&disc,root/"ms0");
        constexpr unsigned name=0x08900000,out=0x08910000;
        auto devctl=[&](unsigned output,unsigned length){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;
            cpu.gpr[4]=name;cpu.gpr[5]=0x01F20001;cpu.gpr[6]=0;cpu.gpr[7]=0;cpu.gpr[8]=output;cpu.gpr[9]=length;
            runtime.invoke_import("IoFileMgrForUser",0x54F5FB11,cpu);return cpu.gpr[2];};
        for(unsigned i=0;i<6;++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>("umd0:"[i]));
        runtime.memory().store32(out,8);runtime.memory().store32(out+4,0xdeadbeef);
        require(devctl(0,8)==0x80010016&&devctl(out,7)==0x80010016&&!runtime.stopped());
        if(umd_data.ends_with("|G")){
            require(devctl(out,8)==0&&!runtime.stopped()&&runtime.memory().load32(out)==8&&runtime.memory().load32(out+4)==0x10);
            // Drive region validation (devctl 0x01E18030): a null input is invalid; this disc has no PARAM.SFO
            // to reconstruct its region pairs from, so the request stops instead of answering.
            auto validate=[&](unsigned input){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;
                cpu.gpr[4]=name;cpu.gpr[5]=0x01E18030;cpu.gpr[6]=input;cpu.gpr[7]=16;cpu.gpr[8]=0;cpu.gpr[9]=0;
                runtime.invoke_import("IoFileMgrForUser",0x54F5FB11,cpu);return cpu.gpr[2];};
            require(validate(0)==0x80010016&&!runtime.stopped());
            runtime.memory().store32(out,16);runtime.memory().store32(out+4,0);runtime.memory().store32(out+8,0xF);
            bool stopped=false;try{validate(out);}catch(const std::exception&){stopped=true;}
            require(stopped||runtime.stopped());
        }else{
            // Video/audio discs and discs without UMD_DATA.BIN have no verified media class yet.
            bool stopped=false;try{devctl(out,8);}catch(const std::exception&){stopped=true;}
            require(stopped||runtime.stopped());
        }
    }
    {
        std::vector<std::uint8_t> iso(22*2048);
        auto both=[&](unsigned p,unsigned v){for(unsigned i=0;i<4;++i){iso[p+i]=v>>(8*i);iso[p+4+i]=v>>(24-8*i);}};
        constexpr unsigned pvd=16*2048,record=20*2048;
        iso[pvd]=1;std::copy_n("CD001",5,iso.begin()+pvd+1);iso[pvd+6]=1;both(pvd+80,22);iso[pvd+129]=8;iso[pvd+130]=8;
        iso[pvd+156]=34;iso[pvd+181]=2;both(pvd+158,20);both(pvd+166,2048);
        iso[record]=42;iso[record+32]=8;std::copy_n("DATA.BIN",8,iso.begin()+record+33);both(record+2,21);both(record+10,16);
        iso[record+42]=36;iso[record+42+25]=2;iso[record+42+32]=3;std::copy_n("DIR",3,iso.begin()+record+42+33);both(record+42+2,19);both(record+42+10,2048);
        const unsigned date[]={126,12,12,13,14,15,0};for(unsigned i=0;i<7;++i)iso[record+18+i]=date[i];
        for(unsigned i=0;i<16;++i)iso[21*2048+i]=static_cast<std::uint8_t>(i);
        {std::ofstream output(root/"disc.iso",std::ios::binary);output.write(reinterpret_cast<const char*>(iso.data()),iso.size());require(bool(output));}
        pspnative::Content disc(root/"disc.iso");psprecomp::Runtime runtime;
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
        auto& m=runtime.memory();m.enable_data_cache();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
        pspnative::StorageServices storage(kernel,&disc,root/"ms0");
        auto call=[&](unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;runtime.invoke_import("IoFileMgrForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
        constexpr unsigned name=0x08900000,result=0x08900100,data=0x08910000;
        auto savedata=[&](unsigned nid){
            auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=data;
            runtime.invoke_import("sceUtility",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
        };
        auto status=[&]{return savedata(0x8874DBE0);};
        m.zero(data,1536);m.store32(data,1536);m.store32(data+60,0x54534554);
        require(status()==0&&savedata(0xD4B95FFB)==0x80110001);
        require(savedata(0x50C4CD57)==0&&savedata(0x50C4CD57)==0x80110001);
        require(status()==1&&status()==2&&savedata(0xD4B95FFB)==0);
        require(status()==3&&m.load32(data+28)==0x80110307);
        require(savedata(0x9790B33C)==0&&status()==4&&status()==0);
        require(!std::filesystem::exists(root/"ms0"/"PSP"/"SAVEDATA"/"TEST"));
        auto path=[&](const std::string& value){m.copy_in(name,std::span(reinterpret_cast<const std::uint8_t*>(value.c_str()),value.size()+1));};
        path("ms0:/PSP/GAME/TEST/missing.edat");
        require(call(0x109F50BC,{name,0x40000001,0})==0x80010002);
        require(!std::filesystem::exists(root/"ms0"/"PSP"/"GAME"));
        require(disc.has_directory("")&&disc.has_directory("dir")&&!disc.has_directory("DATA.BIN"));
        path("disc0:/dir");require(call(0x55F4717D,{name})==0&&kernel.working_directory()=="disc0:/DIR/");
        path("missing");require(call(0x55F4717D,{name})==0x80010002&&kernel.working_directory()=="disc0:/DIR/");
        path("/data.bin");require(call(0x55F4717D,{name})==0x80010014);
        const auto absolute=call(0x109F50BC,{name,1,0});require(absolute<0x80000000&&call(0x810C4BC3,{absolute})==0);
        path("../data.bin");const auto relative=call(0x89AA9906,{name,1,0});require(relative<0x80000000);
        path("ms0:/");require(call(0x55F4717D,{name})==0);
        storage.pump();require(call(0xE23EEC33,{relative,result})==0&&m.load32(result)==relative&&call(0x810C4BC3,{relative})==0);
        path("disc0:/");require(call(0x55F4717D,{name})==0);
        const auto disc_directory=call(0xB29DDF9C,{name});require(disc_directory<0x80000000);m.zero(data,352);m.store32(data+68,0x12345678);m.store32(data+344,0xdeadbeef);
        require(call(0xE3EB004C,{disc_directory,data})==1&&m.read_c_string(data+88,256)=="DATA.BIN"&&m.load32(data+8)==16);
        require(m.load32(data)==(0x2000|0555)&&m.load32(data+4)==0x20&&m.load32(data+64)==21&&m.load32(data+68)==0x12345678&&m.load32(data+344)==0xdeadbeef);
        require(m.load16(data+16)==2026&&m.load16(data+18)==12&&m.load16(data+26)==15);
        std::array<std::uint8_t,88> listed{},queried{};m.copy_out(data,listed);m.store32(data+88,0x13579bdf);
        path("data.bin");require(call(0xACE946E8,{name,data})==0);m.copy_out(data,queried);
        require(queried==listed&&m.load32(data+88)==0x13579bdf);
        path("missing.bin");require(call(0xACE946E8,{name,data})==0x80010002);m.copy_out(data,queried);require(queried==listed);
        require(call(0xACE946E8,{name,0x09ffffc0})==0x8001000e&&call(0xACE946E8,{0,data})==0x8001000e);
        path("dir");require(call(0xACE946E8,{name,data})==0&&m.load32(data+4)==0x10&&m.load32(data+8)==2048&&m.load32(data+64)==19);
        path("disc0:/");require(call(0xACE946E8,{name,data})==0&&m.load32(data+4)==0x10&&m.load32(data+64)==20);
        require(call(0xE3EB004C,{disc_directory,data})==1&&m.read_c_string(data+88,256)=="DIR"&&m.load32(data+4)==0x10&&m.load32(data+64)==19);
        require(call(0xE3EB004C,{disc_directory,data})==0&&call(0xEB092469,{disc_directory})==0);
        path("dir");const auto empty=call(0xB29DDF9C,{name});require(empty<0x80000000&&call(0xE3EB004C,{empty,data})==0&&call(0xEB092469,{empty})==0);
        path("disc0:/sce_lbn0x15_size0x10");const auto raw=call(0x109F50BC,{name,1,0});require(raw<0x80000000);
        require(call(0x6A638D83,{raw,data,32})==16&&m.load32(data)==0x03020100&&m.load8(data+15)==15);
        // A disc read sleeps for the drive's transfer: 0x8800 bytes at 11 Mbit/s take 25321 us.
        {path("disc0:/sce_lbn0x0_size0x8800");const auto sectors=call(0x109F50BC,{name,1,0});require(sectors<0x80000000);
         const auto before=kernel.now();require(call(0x6A638D83,{sectors,data,0x8800})==0x8800&&kernel.now()-before>=25321);
         require(m.load8(data+0x8000)==1&&m.load8(data+0x8001)==0x43&&m.load8(data+0x8005)==0x31&&call(0x810C4BC3,{sectors})==0);}
        require(call(0x63632449,{UINT32_MAX,0x04100001,data,16})==0x80020323);
        require(call(0x63632449,{raw,0x04100010,0,0})==16);
        require(call(0x63632449,{raw,0x04100001,data,16})==0);
        require(call(0x6A638D83,{raw,data,1})==1&&m.load8(data)==0);
        require(call(0x68963324,{raw,2,0})==2&&call(0x6A638D83,{raw,data,1})==1&&m.load8(data)==2&&call(0x810C4BC3,{raw})==0);
        for(const auto bad:{"disc0:/sce_lbn0x15_size0x1000","disc0:/sce_lbn0xFFFFFFFFFFFFFFFF_size0x1","disc0:/sce_lbn0xz_size0x1"}) {
            path(bad);require(call(0x109F50BC,{name,1,0})==0x80010016);
        }
        require(call(0xB293727F,{UINT32_MAX,7})==0x80020193&&call(0xB293727F,{0x80010002,56})==0x80020323);
        auto raw_open=[&]{path("disc0:/sce_lbn0x15_size0x10");const auto value=call(0x109F50BC,{name,1,0});require(value<0x80000000);return value;};
        const auto low=raw_open(),high=raw_open();
        require(call(0xB293727F,{low,16})==0&&call(0xB293727F,{high,8})==0&&call(0x68963324,{high,1,0})==1);
        require(call(0xA0B5A7C2,{low,data,1})==0&&call(0xA0B5A7C2,{high,data,1})==0);
        storage.pump();require(m.load8(data)==1&&call(0x3251EA56,{high,result})==0&&call(0x3251EA56,{low,result})==1);
        storage.pump();require(m.load8(data)==0&&call(0x3251EA56,{low,result})==0);
        require(call(0xB293727F,{low,56})==0&&call(0xA0B5A7C2,{low,data,1})==0);
        storage.pump();require(call(0x3251EA56,{low,result})==1);
        kernel.pump=[&]{storage.pump();};require(call(0xE23EEC33,{low,result})==0&&m.load8(data)==1);kernel.pump={};
        require(call(0x810C4BC3,{low})==0&&call(0x810C4BC3,{high})==0);
        auto priority=[&](unsigned value){auto& cpu=runtime.cpu();cpu.gpr[4]=0;cpu.gpr[5]=value;runtime.invoke_import("ThreadManForUser",0x71BC9871,cpu);require(cpu.gpr[2]==0);};
        for(const auto sdk:{0x03070010u,0x04020000u}) {
            kernel.compiled_sdk=sdk;priority(32);require(call(0xB293727F,{UINT32_MAX,UINT32_MAX})==0);
            const auto inherited=raw_open(),explicit_priority=raw_open();require(call(0xB293727F,{explicit_priority,40})==0);
            require(call(0xA0B5A7C2,{inherited,data,1})==0);storage.pump();require(call(0x3251EA56,{inherited,result})==0);
            priority(48);require(call(0xA0B5A7C2,{inherited,data,1})==0&&call(0xA0B5A7C2,{explicit_priority,data+1,1})==0);
            const auto first=sdk<0x04020000?inherited:explicit_priority,second=sdk<0x04020000?explicit_priority:inherited;
            storage.pump();require(call(0x3251EA56,{first,result})==0&&call(0x3251EA56,{second,result})==1);
            storage.pump();require(call(0x3251EA56,{second,result})==0);
            require(call(0x810C4BC3,{inherited})==0&&call(0x810C4BC3,{explicit_priority})==0);
        }
        priority(32);kernel.compiled_sdk=0;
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
        path("ms0:/");const auto directory=call(0xB29DDF9C,{name});m.zero(data,352);m.store32(data+64,0x12345678);
        require(call(0xE3EB004C,{directory,data})==1&&m.load32(data+8)==7&&m.read_c_string(data+88,256)=="Save.dat"&&call(0xE3EB004C,{directory,data})==0&&call(0xEB092469,{directory})==0);
        require(m.load32(data+64)==0x12345678);
        const auto old_sdk=kernel.compiled_sdk;
        for(unsigned sdk:{0x03070110u,0x06060010u}){
            kernel.compiled_sdk=sdk;
            const auto dir=call(0xB29DDF9C,{name});
            constexpr unsigned extra=data+512;
            m.store32(data+344,0x09fffffc);
            require(call(0xE3EB004C,{dir,data})==0x8001000e);
            m.store32(data+344,extra);m.zero(extra,1044);m.store32(extra,1044);
            m.store32(extra+1044,0x87654321);
            require(call(0xE3EB004C,{dir,data})==1);
            const bool modern=sdk>=0x03080000;
            require(!modern||m.load32(extra)==1044);
            require(m.read_c_string(extra+(modern?4:0),13)=="SAVE~1.DAT");
            require(m.read_c_string(extra+(modern?20:13),256)=="Save.dat");
            require(m.load32(extra+1044)==0x87654321&&call(0xEB092469,{dir})==0);
            m.store32(data+344,0);
        }
        kernel.compiled_sdk=old_sdk;
        path("ms0:/save.DAT");require(call(0xACE946E8,{name,data})==0&&m.load32(data+8)==7&&m.load32(data+4)==0x20&&m.load32(data+64)==0x12345678);
        path("ms0:/missing");require(call(0xACE946E8,{name,data})==0x80010002);
        path("ms0:/");require(call(0xACE946E8,{name,data})==0&&m.load32(data+4)==0x10);
        path("ms0:/absent/nested");require(call(0x06A70004,{name,0777})==0x80010002);
        path("ms0:/NEW");require(call(0x06A70004,{name,0777})==0);
        path("fatms0:/new");require(call(0x06A70004,{name,0777})==0x80010011);
        path("ms0:/new/check.bin");
        const auto writer=call(0x109F50BC,{name,0x602,0777});
        require(writer<0x80000000);
        m.store32(data,0x78563412);
        require(call(0x42EC03AC,{writer,data,4})==4);
        path("ms0:");require(call(0xAB96437F,{name,0})==0);
        require(call(0x810C4BC3,{writer})==0);
        path("ms0");require(call(0xAB96437F,{name,0x10})==0);
        path("fatms0:/NEW/CHECK.BIN");
        require(call(0x109F50BC,{name,0x602,0777})==0x8001001e);
        const auto reader=call(0x109F50BC,{name,1,0});
        m.store32(data,0);
        require(call(0x6A638D83,{reader,data,4})==4&&m.load32(data)==0x78563412);
        require(call(0x810C4BC3,{reader})==0);
        auto rename_entry=[&](std::string source,std::string dest){
            path(source);
            m.copy_in(data,std::span(reinterpret_cast<const std::uint8_t*>(dest.c_str()),dest.size()+1));
            return call(0x779103A0,{name,data});
        };
        path("ms0:/SLOT");require(call(0x06A70004,{name,0777})==0);
        require(call(0xACE946E8,{name,data})==0&&m.load32(data)==0x11ff);
        const unsigned updated[]={2025,6,12,13,14,16};
        for(unsigned i=0;i<6;++i)m.store16(data+48+2*i,updated[i]);
        m.store32(data+60,0);
        require(call(0xB8A740F4,{name,data,0x21})==0);
        m.store16(data+50,13);
        require(call(0xB8A740F4,{name,data,0x21})==0x80010016);
        m.zero(data,64);
        require(call(0xACE946E8,{name,data})==0);
        for(unsigned i=0;i<6;++i)require(m.load16(data+48+2*i)==updated[i]);
        // savedata_utility restates a written file's FAT-writable mode (mask 1), then its time (0x21).
        path("ms0:/CHSTAT.BIN");const auto created=call(0x109F50BC,{name,0x602,0777});require(created<0x80000000);
        require(call(0x810C4BC3,{created})==0);
        m.zero(data,64);m.store32(data,0x21b6);require(call(0xB8A740F4,{name,data,1})==0);
        m.store32(data,0x2180);for(unsigned i=0;i<6;++i)m.store16(data+48+2*i,updated[i]);
        require(call(0xB8A740F4,{name,data,0x21})==0);
        m.zero(data,64);require(call(0xACE946E8,{name,data})==0&&m.load32(data)==0x21ff);
        for(unsigned i=0;i<6;++i)require(m.load16(data+48+2*i)==updated[i]);
        require(call(0xB8A740F4,{name,data,1})==0);
        path("ms0:/MISSING.BIN");require(call(0xB8A740F4,{name,data,1})==0x80010002);
        std::filesystem::remove(root/"ms0"/"CHSTAT.BIN");
        require(rename_entry("ms0:/new","ms0:/slot")==0x80010011);
        require(rename_entry("ms0:/new","ms0:/NEW")==0x80010011);
        require(rename_entry("ms0:/new","flash0:/slot")==0x80020322);
        require(rename_entry("ms0:/new","*")==0x80010016);
        require(rename_entry("ms0:/","moved")==0x80010016);
        require(std::filesystem::is_empty(root/"ms0"/"SLOT"));
        require(rename_entry("ms0:/new","ms0:/SLOT/FINAL")==0);
        require(rename_entry("ms0:/new","another")==0x80010002);
        require(std::filesystem::file_size(root/"ms0"/"FINAL"/"check.bin")==4);
        require(rename_entry("ms0:/FINAL","NEW")==0);
        // Deleting an item from the XMB: files go one by one, then each folder once it is empty.
        path("ms0:/NEW");require(call(0x1117C65F,{name})==0x8001005a&&call(0xF27A9C51,{name})==0x80010015);
        path("ms0:/NEW/check.bin");require(call(0x1117C65F,{name})==0x80010014&&call(0xF27A9C51,{name})==0&&call(0xF27A9C51,{name})==0x80010002);
        path("fatms0:/new");require(call(0x1117C65F,{name})==0&&call(0x1117C65F,{name})==0x80010002);
        require(!std::filesystem::exists(root/"ms0"/"NEW")&&!std::filesystem::exists(root/"ms0"/"FINAL"));
        path("ms0:/");require(call(0x1117C65F,{name})==0x80010016);
        path("ms0:/ASYNC.BIN");const auto queued=call(0x109F50BC,{name,0x602,0777});m.store32(data,0x04030201);
        require(call(0x0FACAB19,{queued,data,4})==0&&call(0x42EC03AC,{queued,data,4})==0x80020329);storage.pump();
        require(call(0xE23EEC33,{queued,result})==0&&m.load32(result)==4&&m.load32(result+4)==0&&call(0x810C4BC3,{queued})==0);
        require(std::filesystem::file_size(root/"ms0"/"ASYNC.BIN")==4&&call(0xF27A9C51,{name})==0);
        path("flash0:/NEW");require(call(0x06A70004,{name,0777})==0x8001001e);
        require(call(0x1117C65F,{name})==0x8001001e&&call(0xF27A9C51,{name})==0x8001001e);
        {
            // flash1 is writable FAT on its console overlay; the extracted original stays untouched.
            std::filesystem::create_directories(root/"F1"/"vsh"/"theme");std::filesystem::create_directories(root/"flash1");
            storage.mount_flash1(root/"F1",root/"flash1");
            path("flash1:/vsh/theme");require(call(0x06A70004,{name,0777})==0x80010011);
            path("flash1:/vsh/new");require(call(0x06A70004,{name,0777})==0);
            require(std::filesystem::is_directory(root/"flash1"/"vsh"/"new")&&!std::filesystem::exists(root/"F1"/"vsh"/"new"));
        }
        path("ms0:/../disc.iso");require(call(0xB29DDF9C,{name})==0x80010002);
        path("ms0:");m.store32(result,data);require(call(0x54F5FB11,{name,0x02425818,result,4,0,0})==0&&m.load32(data+4)<=m.load32(data)&&m.load32(data+12)==512&&m.load32(data+16)==64);
        // Only the PSP Go has internal storage.
        path("ef0:");require(call(0x54F5FB11,{name,0x02425818,result,4,0,0})==0x80020321);
        path("fatms0:");require(call(0x54F5FB11,{name,0x0240d81e,0,0,0,0})==0);m.store32(data,7);
        require(call(0x54F5FB11,{name,0x02425823,0,0,data,4})==0&&m.load32(data)==1&&call(0x54F5FB11,{name,0x02425823,0,0,0,4})==0x80010016);
        m.store32(data,7);
        require(call(0x54F5FB11,{name,0x02425824,0,0,data,4})==0&&m.load32(data)==0&&call(0x54F5FB11,{name,0x02425824,0,0,0,4})==0x80010016);
        {   // 0x02415830 moves a file between directories of the volume and never replaces one.
            const auto stick=root/"ms0"/"MOVE";std::filesystem::create_directories(stick/"A");std::filesystem::create_directories(stick/"B");
            std::ofstream(stick/"A"/"one")<<"1";std::ofstream(stick/"B"/"two")<<"2";
            const auto text=[&](unsigned at,std::string_view value){for(unsigned i=0;i<=value.size();++i)m.store8(at+i,i<value.size()?value[i]:0);};
            const auto move=[&](std::string_view from,std::string_view to){
                text(data+64,from);text(data+192,to);m.store32(data,data+64);m.store32(data+4,data+192);
                path("ms0:");return call(0x54F5FB11,{name,0x02415830,data,8,0,0});
            };
            require(move("/MOVE/A/one","/MOVE/B/two")==0x80010011&&move("/MOVE/A/none","/MOVE/B/x")==0x80010002);
            require(move("/MOVE/A/one","ms0:/MOVE/B/x")==0x80010016&&call(0x54F5FB11,{name,0x02415830,data,4,0,0})==0x80010016);
            require(move("/MOVE/A/one","/MOVE/B/one")==0&&!std::filesystem::exists(stick/"A"/"one")&&std::filesystem::file_size(stick/"B"/"one")==1);
            require(move("/MOVE/B/one","/../../moved")==0&&std::filesystem::exists(root/"ms0"/"moved"));  // stays on the card
        }
        path("msstor0:");
        const auto card=call(0x109F50BC,{name,1,0});require(card<0x80000000);
        for(unsigned at=0;at<100;at+=4)m.store32(data+at,0x55555555);
        require(call(0x63632449,{card,0x0210D024,0,0,0,0})==0);
        require(call(0x63632449,{card,0x02125803,0,0,data,95})==0x80220183&&call(0x63632449,{card,0x02125803,0,0,data,96})==0);
        require(m.load32(data)==0&&m.load32(data+92)==0&&m.load32(data+96)==0x55555555&&call(0x810C4BC3,{card})==0);
        require(call(0x54F5FB11,{name,0x02125802,0,0,data,4})==0&&m.load32(data)==0);
        path("msstor0p1:");const auto bare=call(0x109F50BC,{name,1,0});require(bare<0x80000000&&call(0x810C4BC3,{bare})==0);
        path("msstor0p1:/");
        const auto partition=call(0x109F50BC,{name,1,0});
        require(partition<0x80000000);
        for(unsigned cmd:{0x02125008u,0x02125009u}){
            m.store32(data,123);
            require(call(0x63632449,{partition,cmd,0,0,data,3})==0x80220183&&m.load32(data)==123);
            require(call(0x63632449,{partition,cmd,0,0,data,4})==0&&m.load32(data)==(cmd==0x02125008));
        }
        require(call(0x810C4BC3,{partition})==0);
        m.store32(data,123);
        require(call(0x54F5FB11,{name,0x02125802,0,0,data,3})==0x80220183);
        require(call(0x54F5FB11,{name,0x02125802,0,0,data,4})==0&&m.load32(data)==0);
        path("mscmhc0:");
        require(call(0x54F5FB11,{name,0x02025806,0,0,data,3})==0x80220081);
        require(call(0x54F5FB11,{name,0x02025806,0,0,data,4})==0&&m.load32(data)==1);
        // An event flag registered with the controller learns at once of the inserted card, until it is removed.
        m.store32(result,1);require(call(0x54F5FB11,{name,0x0203d802,result,4,data,4})==0x80220081);
        {
            auto& cpu=runtime.cpu();m.store32(data+32,0x6d73);unsigned at=4;for(const auto a:{data+32,0u,0u,0u})cpu.gpr[at++]=a;
            runtime.invoke_import("ThreadManForUser",0x55C20A00,cpu);const auto event=cpu.gpr[2];require(event<0x80000000);
            m.store32(result,event);require(call(0x54F5FB11,{name,0x0203d802,result,4,data,4})==0&&m.load32(data)==0);
            cpu.gpr[4]=event;cpu.gpr[5]=1;cpu.gpr[6]=0x20;cpu.gpr[7]=data+8;cpu.gpr[8]=0;
            runtime.invoke_import("ThreadManForUser",0x30FD48F0,cpu);require(cpu.gpr[2]==0&&m.load32(data+8)==1);
            m.store32(result,0);require(call(0x54F5FB11,{name,0x0201d803,result,4})==0&&call(0x54F5FB11,{name,0x0201d803,result,4})==0x80220081);
        }
        m.store32(data+4,123);
        require(call(0x54F5FB11,{name,0x02015807,0,0,data,3})==0x80220081);
        require(call(0x54F5FB11,{name,0x02015807,result,4,data,4})==0x80220081);
        require(call(0x54F5FB11,{name,0x02015807,0,0,data,4})==0&&m.load32(data)==1&&m.load32(data+4)==123);
        m.store32(result,7);m.store32(result+4,8);m.store32(result+16,2);
        require(call(0x54F5FB11,{name,0x0201580b,result,20})==0);
        m.store32(data+16,123);
        require(call(0x54F5FB11,{name,0x0202580a,0,0,data,15})==0x80220081);
        require(call(0x54F5FB11,{name,0x0202580a,0,0,data,16})==0);
        require(!m.load32(data)&&m.load32(data+4)==8&&!m.load32(data+8)&&!m.load32(data+12)&&m.load32(data+16)==123);
        std::filesystem::create_directories(root/"F0"/"vsh");
        {std::ofstream out(root/"F0"/"vsh"/"sample.rco",std::ios::binary);out<<"test";}
        storage.mount_flash(root/"F0");
        path("flash0:/../disc.iso");
        require(call(0x109F50BC,{name,1,0})==0x80010002);
        path("flash0:/vsh/sample.rco");
        require(call(0xACE946E8,{name,data})==0&&m.load32(data+8)==4);
        require(call(0x109F50BC,{name,2,0})==0x8001001e);
        const auto resource=call(0x109F50BC,{name,1,0});
        require(resource<0x80000000&&call(0x6A638D83,{resource,data,16})==4);
        require(m.load32(data)==0x74736574&&call(0x810C4BC3,{resource})==0);
        require(std::filesystem::file_size(root/"disc.iso")==iso.size());
        auto utility=[&](unsigned mode,bool mutate=false){
            m.store32(data+48,mode);
            require(savedata(0x50C4CD57)==0&&status()==1&&status()==2);
            if(mutate)m.store32(data+48,1);
            require(savedata(0xD4B95FFB)==0&&status()==3);
            require(savedata(0x9790B33C)==0&&status()==4&&status()==0);
            return m.load32(data+28);
        };
        m.zero(data,1536);m.store32(data,1536);m.store32(data+60,0x54534554);
        require(utility(4)==0x80110307);
        require(utility(5)==0x8011038b&&utility(4)==0x80110307);
        m.store32(data+76,0x3130);m.store32(data+100,0x41544144);
        m.store32(data+116,result);m.store32(data+120,64);m.store32(data+124,4);
        m.store32(data+128,0x74736554);m.store32(result,0x12345678);
        require(utility(0,true)==0x80110308);
        require(utility(1)==0);
        const auto slot=root/"ms0"/"PSP"/"SAVEDATA"/"TEST01";
        require(std::filesystem::file_size(slot/"DATA")==4);
        m.store32(result,0);require(utility(1)==0x80110385);
        require(utility(5)==0x8011038b&&utility(4)==0x8011030b&&m.load32(result)==0);
        m.store32(data+124,0);m.store32(data+128,0);
        require(utility(0)==0&&m.load32(result)==0x12345678&&m.load32(data+124)==4&&m.load32(data+128)==0x74736554);
        {std::ofstream malformed(slot/"PARAM.SFO",std::ios::binary);malformed<<"truncated";}
        m.store32(result,123);require(utility(0)==0x80110306&&m.load32(result)==123);
        m.store32(data+76,0x2f2e2e);require(utility(1)==0x80110388);
        {   // SIZES (mode 8): free space, the saved slot's footprint and a new save's requirement in 32 KiB clusters.
            m.store32(data+76,0x3130);
            const auto info=result+256;m.zero(info,128);
            m.store32(data+1488,info);m.store32(data+1492,info+32);m.store32(data+1496,info+96);
            m.store32(info+32,0x54534554);m.store32(info+48,0x3130);
            require(utility(8)==0&&m.load32(info)==32768&&m.load32(info+8)==m.load32(info+4)*32);
            // Directory, DATA and PARAM.SFO each take one cluster; a new save adds its 64-byte buffer instead.
            require(m.load32(info+68)==3&&m.load32(info+72)==96&&m.read_c_string(info+76,8)=="96 KB"&&m.load32(info+84)==96);
            require(m.load32(info+96)==3&&m.load32(info+100)==96);
            m.store32(info+48,0x3230);require(utility(8)==0x801103c7&&m.load32(info+68)==0);
            m.store32(data+1492,0x88000000);require(utility(8)==0x801103c8);
            m.zero(data+1488,12);
        }
    }
    {
        // Drive-side region pairs reconstructed from PARAM.SFO REGION (synthetic discs, no original data).
        auto region_disc=[&](const std::string& umd_data,std::optional<std::pair<std::uint16_t,unsigned>> region){
            std::vector<std::uint8_t> sfo(0x14);
            auto put32=[](std::vector<std::uint8_t>& v,std::size_t at,unsigned x){for(unsigned i=0;i<4;++i)v[at+i]=std::uint8_t(x>>(8*i));};
            const unsigned entries=region?1:0;sfo.resize(0x14+16*entries);
            put32(sfo,0,0x46535000);put32(sfo,4,0x101);put32(sfo,8,unsigned(sfo.size()));put32(sfo,16,entries);
            if(region){
                const std::string key="REGION";sfo.insert(sfo.end(),key.begin(),key.end());sfo.push_back(0);sfo.resize((sfo.size()+3)&~3u);
                put32(sfo,12,unsigned(sfo.size()));sfo[0x14+2]=std::uint8_t(region->first);sfo[0x14+3]=std::uint8_t(region->first>>8);
                put32(sfo,0x14+4,4);put32(sfo,0x14+8,4);sfo.resize(sfo.size()+4);put32(sfo,sfo.size()-4,region->second);
            }else put32(sfo,12,unsigned(sfo.size()));
            std::vector<std::uint8_t> iso(23*2048);
            auto both=[&](unsigned p,unsigned v){for(unsigned i=0;i<4;++i){iso[p+i]=v>>(8*i);iso[p+4+i]=v>>(24-8*i);}};
            constexpr unsigned pvd=16*2048,root_dir=20*2048,game_dir=19*2048;
            iso[pvd]=1;std::copy_n("CD001",5,iso.begin()+pvd+1);iso[pvd+6]=1;both(pvd+80,23);iso[pvd+129]=8;iso[pvd+130]=8;
            iso[pvd+156]=34;iso[pvd+181]=2;both(pvd+158,20);both(pvd+166,2048);
            auto record=[&](unsigned at,const std::string& name,unsigned extent,unsigned size,bool directory){
                iso[at]=std::uint8_t(33+name.size()+(name.size()%2?0:1));iso[at+32]=std::uint8_t(name.size());iso[at+25]=directory?2:0;
                std::copy(name.begin(),name.end(),iso.begin()+at+33);both(at+2,extent);both(at+10,size);return at+iso[at];
            };
            record(record(root_dir,"UMD_DATA.BIN",21,unsigned(umd_data.size()),false),"PSP_GAME",19,2048,true);
            record(game_dir,"PARAM.SFO",22,unsigned(sfo.size()),false);
            std::copy(umd_data.begin(),umd_data.end(),iso.begin()+21*2048);std::copy(sfo.begin(),sfo.end(),iso.begin()+22*2048);
            const auto path=root/"region.iso";
            {std::ofstream output(path,std::ios::binary);output.write(reinterpret_cast<const char*>(iso.data()),iso.size());require(bool(output));}
            return path;
        };
        const std::string game="UCUS-00000|0000000000000000|0001|G";
        for(const auto* profile:{&pspnative::psp_3000,&pspnative::psp_go}){
            // System Storage: a second volume beside the Memory Stick, only on the PSP Go. Its menu formats the chip,
            // which keeps the previous files beside the new folder and leaves the Memory Stick alone.
            const auto console=root/profile->name;const bool go=profile->internal_storage;
            psprecomp::Runtime runtime(profile->ram_size,profile->edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,*profile);kernel.boot(0x08804000,"test");
            pspnative::StorageServices storage(kernel,nullptr,console/"ms0");
            require(std::filesystem::is_directory(console/"ef0")==go);
            constexpr unsigned name=0x08900000,data=0x08901000;
            auto call=[&](const char* library,unsigned nid,unsigned b=0,unsigned c=0){
                auto& cpu=runtime.cpu();cpu.gpr[4]=name;cpu.gpr[5]=b;cpu.gpr[6]=c;runtime.invoke_import(library,nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
            };
            auto path=[&](std::string_view text){for(unsigned i=0;i<=text.size();++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>(i<text.size()?text[i]:0));};
            path("ef0:/PSP");require(call("IoFileMgrForUser",0x06A70004,0777)==(go?0:0x80020321u));
            path("ef0:/PSP/a.bin");
            const auto file=call("IoFileMgrForUser",0x109F50BC,0x602,0777);require(go?!(file&0x80000000u):file==0x80020321);
            if(!go){
                require(call("IoFileMgrForUser",0xACE946E8,data)==0x80020321);
                continue;
            }
            // The header of the area that keeps a paused game: empty at first, then what was last written.
            path("eflash0a:__hibernation");
            for(const unsigned expected:{0u,1600u}){
                auto& cpu=runtime.cpu();const auto area=call("IoFileMgrForUser",0x109F50BC,3);require(!(area&0x80000000u));
                runtime.memory().store32(data,0x55555555);
                cpu.gpr[4]=area;cpu.gpr[5]=data;cpu.gpr[6]=4;runtime.invoke_import("IoFileMgrForUser",0x6A638D83,cpu);
                require(cpu.gpr[2]==4&&runtime.memory().load32(data)==expected);
                cpu.gpr[4]=area;cpu.gpr[6]=0;cpu.gpr[7]=0;cpu.gpr[8]=0;runtime.invoke_import("IoFileMgrForUser",0x27EB27B8,cpu);
                runtime.memory().store32(data,1600);
                cpu.gpr[4]=area;cpu.gpr[5]=data;cpu.gpr[6]=4;runtime.invoke_import("IoFileMgrForUser",0x42EC03AC,cpu);require(cpu.gpr[2]==4);
                cpu.gpr[4]=area;runtime.invoke_import("IoFileMgrForUser",0x810C4BC3,cpu);require(cpu.gpr[2]==0);
            }
            path("ef0:/PSP/a.bin");
            {std::ofstream(console/"ms0/kept.bin")<<"kept";}
            runtime.cpu().gpr[4]=file;runtime.invoke_import("IoFileMgrForUser",0x810C4BC3,runtime.cpu());require(runtime.cpu().gpr[2]==0);
            require(std::filesystem::is_regular_file(console/"ef0/PSP/a.bin")&&call("IoFileMgrForUser",0xACE946E8,data)==0);
            for(const auto nid:{0x3991C1A9u,0x5DEB8124u,0xC8537E11u})require(call("sceFatfs_driver",nid)==0);
            for(const auto nid:{0x8411F4EDu,0x9065E889u,0x8FB8591Du,0x966AB475u})require(call("sceEFlash_driver",nid)==0);
            require(call("IoFileMgrForUser",0xACE946E8,data)==0x80010002&&std::filesystem::is_empty(console/"ef0"));
            require(std::filesystem::is_regular_file(console/"ef0.before-format-1/PSP/a.bin")&&std::filesystem::is_regular_file(console/"ms0/kept.bin"));
        }
        {
            // The repair of corrupted settings: with its volumes detached, a new file system on the partition of flash1
            // empties it and keeps the previous files beside it. The other partitions hold nothing.
            const auto console=root/"repair";
            std::filesystem::create_directories(console/"F1/registry");std::filesystem::create_directories(console/"flash1");
            {std::ofstream(console/"F1/registry/system.dreg")<<"broken";}
            psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
            runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
            pspnative::StorageServices storage(kernel,nullptr,console/"ms0");storage.mount_flash1(console/"F1",console/"flash1");
            constexpr unsigned name=0x08900000,data=0x08901000;auto& cpu=runtime.cpu();
            auto call=[&](unsigned nid,std::initializer_list<unsigned> args){
                unsigned i=4;for(const auto value:args)cpu.gpr[i++]=value;
                runtime.invoke_import("IoFileMgrForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];
            };
            auto path=[&](std::string_view text){for(unsigned i=0;i<=text.size();++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>(i<text.size()?text[i]:0));};
            path("flash1:");require(call(0x6D08A871,{name})==0);
            path("flash1:/registry/system.dreg");require(!(call(0x109F50BC,{name,3,0})&0x80000000u));
            for(const unsigned partition:{2u,1u}){
                path("lflash0:0,"+std::to_string(partition));
                const auto device=call(0x109F50BC,{name,0x803,0});require(!(device&0x80000000u));
                require(call(0x63632449,{device,0x0003D001,0,0,data,68})==0&&runtime.memory().load32(data+24)==1u<<runtime.memory().load32(data+28));
                require(std::filesystem::exists(console/"flash1/registry/system.dreg"));
                require(call(0x42EC03AC,{device,data,512})==512&&call(0x42EC03AC,{device,data,512})==512&&call(0x810C4BC3,{device})==0);
            }
            require(std::filesystem::is_empty(console/"flash1")&&std::filesystem::exists(console/"flash1.before-format-1/registry/system.dreg"));
            path("flash1:");require(call(0xB2A628C1,{name,0,0,0,0,0})==0);
            path("flash1:/registry");require(call(0x06A70004,{name,0777})==0&&std::filesystem::is_directory(console/"flash1/registry"));
            path("lflash0:0,4");require(call(0x109F50BC,{name,0x803,0})==0x80020321);
        }
        for(const auto* profile:{&pspnative::psp_1000,&pspnative::psp_2000}){
            // The XMB of a console after the PSP-1000 has a flash3 volume, without the file it looks for there.
            psprecomp::Runtime runtime(profile->ram_size,profile->edram_size);
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000,*profile);kernel.boot(0x08804000,"test");
            pspnative::StorageServices storage(kernel,nullptr,root/"ms0");
            constexpr unsigned name=0x08900000;constexpr std::string_view theme="flash3:/custom_theme.dat";
            for(unsigned i=0;i<=theme.size();++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>(i<theme.size()?theme[i]:0));
            for(const auto type:{0x100u,0x200u})for(const auto nid:{0xACE946E8u,0x109F50BCu}){
                kernel.application_type=type;auto& cpu=runtime.cpu();cpu.gpr[4]=name;cpu.gpr[5]=nid==0x109F50BC?1:name+64;cpu.gpr[6]=0;
                runtime.invoke_import("IoFileMgrForUser",nid,cpu);require(!runtime.stopped());
                require(cpu.gpr[2]==(profile->model&&type==0x100?0x80010002u:0x80020321u));
            }
        }
        {
            pspnative::Content disc(region_disc(game,std::pair{std::uint16_t(0x0404),0x8002u}));
            require(pspnative::StorageServices::disc_region_pairs(disc)==pspnative::StorageServices::RegionPairs{{1,0x80000000u},{0xF,0x80000000u}});
            psprecomp::Runtime runtime;
            auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
            pspnative::StorageServices storage(kernel,&disc,root/"ms0");
            constexpr unsigned name=0x08900000,input=0x08910000;
            for(unsigned i=0;i<6;++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>("umd0:"[i]));
            auto validate=[&](unsigned media,unsigned code){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;
                runtime.memory().store32(input,16);runtime.memory().store32(input+4,media);runtime.memory().store32(input+8,code);
                cpu.gpr[4]=name;cpu.gpr[5]=0x01E18030;cpu.gpr[6]=input;cpu.gpr[7]=16;cpu.gpr[8]=0;cpu.gpr[9]=0;
                runtime.invoke_import("IoFileMgrForUser",0x54F5FB11,cpu);require(!runtime.stopped());return cpu.gpr[2];};
            // Game codes the disc lists match; other regions and the video media type do not.
            require(validate(0,0xF)==1&&validate(0,1)==1&&validate(0,0)==0&&validate(0,2)==0&&validate(0x20,1)==0&&validate(0x20,0xF)==0);
            // Imported physical pairs replace the reconstruction; flags without bit 31 never match.
            storage.import_disc_regions({{0x21,0x80000000u},{0x02,0x00000000u}});
            require(validate(0x20,1)==1&&validate(0,0xF)==0&&validate(0,2)==0);
            {   // The format empties the card for the console, closes its files and keeps the folder's contents beside it.
                const auto stick=root/"ms0",kept=root/"ms0.before-format-1";std::ofstream(stick/"KEEP")<<"player data";
                const auto io=[&](unsigned nid,std::string_view text,std::initializer_list<unsigned> rest){
                    auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;
                    for(unsigned i=0;i<=text.size();++i)runtime.memory().store8(name+i,static_cast<std::uint8_t>(i<text.size()?text[i]:0));
                    cpu.gpr[4]=name;unsigned r=5;for(const auto v:rest)cpu.gpr[r++]=v;
                    runtime.invoke_import("IoFileMgrForUser",nid,cpu);require(!runtime.stopped());return cpu.gpr[2];};
                const auto open=io(0x109F50BC,"ms0:/KEEP",{1,0});require(open<0x80000000);
                runtime.memory().store32(input,0);
                require(io(0x54F5FB11,"fatms0:",{0x0241d813,input,4,0,0})==0x80010016&&std::filesystem::exists(stick/"KEEP"));
                runtime.memory().store32(input,input+8);runtime.memory().store32(input+8,0);
                require(io(0x54F5FB11,"fatms0:",{0x0241d813,input,4,0,0})==0);
                require(std::filesystem::is_empty(stick)&&std::filesystem::file_size(kept/"KEEP")==11);
                runtime.cpu().gpr[4]=open;runtime.invoke_import("IoFileMgrForUser",0x810C4BC3,runtime.cpu());require(runtime.cpu().gpr[2]==0x80020323);
                require(io(0x109F50BC,"ms0:/KEEP",{1,0})==0x80010002&&io(0x06A70004,"ms0:/PSP",{0x1ff})==0);
                require(io(0x54F5FB11,"fatms0:",{0x0241d813,input,4,0,0})==0&&std::filesystem::is_directory(root/"ms0.before-format-2"/"PSP")&&std::filesystem::exists(kept/"KEEP"));
            }
            // sceKernelLoadExecVSHDisc (loadexec+0x2384): only a VSH-level caller reaches the reboot.
            auto call=[&](const char* library,unsigned nid,std::initializer_list<unsigned> values){
                auto& cpu=runtime.cpu();cpu.pc=0x08000400;cpu.gpr[31]=0x08000400;unsigned r=4;for(const auto v:values)cpu.gpr[r++]=v;
                runtime.invoke_import(library,nid,cpu);return cpu.gpr[2];};
            constexpr unsigned path=0x08920000,param=0x08921000,vsh_args=0x08922000,thread_name=0x08923000;
            const std::string boot="disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
            for(unsigned i=0;i<=boot.size();++i)runtime.memory().store8(path+i,i<boot.size()?static_cast<std::uint8_t>(boot[i]):0);
            require(call("LoadExecForKernel",0xD8320A28,{path,0})==0x80020149&&!runtime.stopped()&&!kernel.load_exec);
            require(call("LoadExecForKernel",0x08F7166C,{0})==0x80020149&&!runtime.stopped()&&!kernel.load_exec);
            // A kernel caller creates a VSH thread (attributes 0xC0000000); the boot thread exits so it runs.
            runtime.register_function(0x08000400,&entry,"vsh thread");
            for(unsigned i=0;i<4;++i)runtime.memory().store8(thread_name+i,static_cast<std::uint8_t>("vsh"[i]));
            const auto vsh_thread=call("ThreadManForUser",0x446D8DE6,{thread_name,0x08000400,32,0x4000,0xC0000000,0});
            require(vsh_thread<0x80000000&&call("ThreadManForUser",0xF475845D,{vsh_thread,0,0})==0);
            call("ThreadManForUser",0xAA73C935,{0});
            require(!runtime.stopped()&&kernel.user_level()==4);
            require(call("LoadExecForKernel",0xD8320A28,{0,0})==0x800200d3);
            for(const auto& [text,error]:std::vector<std::pair<std::string,unsigned>>{{"disc0:/%s",0x8002014c},{std::string(0x1f,'d')+":/EBOOT.BIN",0x80020001}}){
                for(unsigned i=0;i<=text.size();++i)runtime.memory().store8(path+0x100+i,i<text.size()?static_cast<std::uint8_t>(text[i]):0);
                require(call("LoadExecForKernel",0xD8320A28,{path+0x100,0})==error&&!runtime.stopped()&&!kernel.load_exec);
            }
            runtime.memory().zero(param,0x30);
            runtime.memory().store32(param,0x30);runtime.memory().store32(param+4,unsigned(boot.size()+1));runtime.memory().store32(param+8,path);
            runtime.memory().store32(param+16,4);runtime.memory().store32(param+20,vsh_args);runtime.memory().store32(vsh_args,0x04030201);
            call("LoadExecForKernel",0xD8320A28,{path,param});
            require(runtime.stopped()&&kernel.load_exec&&kernel.load_exec->api==0x120&&kernel.load_exec->path==boot&&kernel.load_exec->key=="game"&&
                    kernel.load_exec->arguments.size()==boot.size()+1&&kernel.load_exec->arguments.back()==0&&
                    kernel.load_exec->vshmain_arguments==std::vector<std::uint8_t>{1,2,3,4});
            // The VSH restarts itself: no path, its own arguments back.
            kernel.load_exec.reset();runtime.memory().store32(param+4,0);
            call("LoadExecForKernel",0x08F7166C,{param});
            require(kernel.load_exec&&kernel.load_exec->api==0x220&&kernel.load_exec->path.empty()&&kernel.load_exec->key=="vsh"&&
                    kernel.load_exec->arguments.empty()&&kernel.load_exec->vshmain_arguments==std::vector<std::uint8_t>{1,2,3,4});
        }
        // Missing, malformed and unknown fields stop instead of answering.
        for(const auto& [umd,region]:std::vector<std::pair<std::string,std::optional<std::pair<std::uint16_t,unsigned>>>>{
                {game,std::nullopt},{game,std::pair{std::uint16_t(0x0204),0x8000u}},{game,std::pair{std::uint16_t(0x0404),0x1000u}},
                {game,std::pair{std::uint16_t(0x0404),0x18000u}},{game,std::pair{std::uint16_t(0x0404),0u}},
                {"UCUS-00000|0000000000000000|0001|V",std::pair{std::uint16_t(0x0404),0x8000u}}}){
            pspnative::Content disc(region_disc(umd,region));bool stopped=false;
            try{pspnative::StorageServices::disc_region_pairs(disc);}catch(const std::exception&){stopped=true;}
            require(stopped);
        }
    }
    require(std::filesystem::equivalent(root.parent_path(),std::filesystem::temp_directory_path())&&root.filename().string().starts_with("psp-native-storage-"));
    std::filesystem::remove_all(root);
    std::cout<<"Read-only disc async completion, physical reads, seek/close, errors and persistent directory/capacity contracts passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
