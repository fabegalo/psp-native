#include "fixture_elf.hpp"
#include "psprecomp/common.hpp"
#include "psp_media.hpp"
#include "psp_mpeg.hpp"
#include "psp_sas.hpp"
#include "psp_devices.hpp"
#include "psp_audio.hpp"
#include "mp3_decoder.hpp"
#include <array>
#include "psp_ge.hpp"
#include <initializer_list>
#include <vector>
#include <iostream>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <set>
#include "h264_fixture.hpp"
#include <algorithm>
#include <source_location>

void require(bool value,std::source_location where=std::source_location::current()){
    if(!value)throw std::runtime_error("PSP media service regression at line "+std::to_string(where.line()));
}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
static void firmware_relocations(psprecomp::GuestMemory& memory) {
    auto bytes=fixture_elf();
    fixture32(bytes,16,0x0008ffa0);fixture32(bytes,24,0);
    fixture32(bytes,32,0);fixture32(bytes,48,0);bytes[44]=2;
    fixture32(bytes,60,0);fixture32(bytes,64,0x80000180);
    fixture32(bytes,84,0x700000a1);fixture32(bytes,88,0x300);
    // Two-bit flag index, one segment bit and one type bit. Set the
    // patch cursor to 0x20, then relocate the pointer at offset 0x24.
    const std::uint8_t stream[]={0,0,2,1,3,0,1,2,2,1,1,0x4a,0};
    std::copy_n(stream,sizeof(stream),bytes.begin()+0x300);
    fixture32(bytes,100,sizeof(stream));fixture32(bytes,0x124,0x40);
    constexpr unsigned base=0x08804000;
    const auto image=psprecomp::Elf32Image::from_bytes(bytes);
    const auto stats=image.load_and_relocate(memory,base);
    require(stats.total==1&&stats.r_mips_32==1&&memory.load32(base+0x24)==base+0x40);
    const auto sites=image.relocation_sites(base);
    require(sites.size()==1&&sites[0].patch_address==base+0x24&&sites[0].type==2);
    auto module=image.find_module_info(memory,base);require(module.has_value());
    module->ent_top=base+0x100;module->ent_end=module->ent_top+20;
    memory.store32(module->ent_top+8,0x10005);
    memory.store32(module->ent_top+12,base+0x140);
    memory.store32(module->ent_top+16,1);
    memory.store32(base+0x140,0x12345678);memory.store32(base+0x148,base+0x20);
    const auto exports=pspnative::prx_functions(memory,*module);
    require(exports.size()==1&&exports.front().nid==0x12345678&&exports.front().address==base+0x20);
    memory.store32(base+0x144,0x87654321);memory.store32(base+0x14c,base+0x50);
    const auto variables=pspnative::prx_functions(memory,*module,true);
    require(variables.size()==1&&variables[0].nid==0x87654321&&variables[0].address==base+0x50);
    module->stub_top=base+0x200;module->stub_end=module->stub_top+24;
    memory.store32(base+0x200,base+0x84);
    memory.store32(base+0x208,0x106);
    memory.store32(base+0x214,base+0x220);
    memory.store32(base+0x220,base+0x230);memory.store32(base+0x224,0x87654321);
    // R_MIPS_26 has already relocated both instruction addresses.
    memory.store32(base+0x230,(5u<<26)|((base+0x40)>>2));
    memory.store32(base+0x234,(6u<<26)|((base+0x44)>>2));
    memory.store32(base+0x238,0);
    memory.store32(base+0x40,0x3c020000);memory.store32(base+0x44,0x24420008);
    const auto refs=image.variable_operands(memory,*module,base);
    require(refs.size()==2&&refs[0].library=="kernel_test"&&refs[0].nid==variables[0].nid);
    require(refs[0].site==base+0x40&&refs[1].site==base+0x44);
    // VSH stores through imported variables using the signed SW offset.
    memory.store32(base+0x44,0xac43fffcu);
    const auto stores=image.variable_operands(memory,*module,base);
    require(stores.size()==2&&stores[1].kind==6&&stores[1].site==base+0x44);
    // Every load and store with a signed offset takes a LO16; other loads (LWL) do not.
    for(const unsigned op:{32u,33u,35u,36u,37u,40u,41u,43u,49u,57u}){
        memory.store32(base+0x44,op<<26|0x00430000u);
        require(image.variable_operands(memory,*module,base).size()==2);
    }
    // Initialized data holds the whole address of an imported variable.
    memory.store32(base+0x234,(2u<<26)|((base+0x48)>>2));
    const auto pointer=image.variable_operands(memory,*module,base);
    require(pointer.size()==2&&pointer[1].kind==2&&pointer[1].site==base+0x48);
    memory.store32(base+0x234,(6u<<26)|((base+0x44)>>2));
    // A library imported only for its variables has no function table.
    memory.store32(base+0x208,0x106);memory.store32(base+0x20c,0);
    require(image.scan_imports(memory,*module).empty());
    memory.store32(base+0x44,0x34430004u); // ORI does not sign-extend.
    bool unsupported=false;
    try{(void)image.variable_operands(memory,*module,base);}catch(const psprecomp::Error&){unsupported=true;}
    require(unsupported);
    memory.store32(base+0x44,0x24420008);
    memory.store32(base+0x234,memory.load32(base+0x230));
    bool duplicate=false;
    try{(void)image.variable_operands(memory,*module,base);}catch(const std::exception&){duplicate=true;}
    require(duplicate);
    memory.store32(module->ent_top+12,0xfffffffc);
    bool bad_table=false;
    try{(void)pspnative::prx_functions(memory,*module);}catch(const std::exception&){bad_table=true;}
    require(bad_table);
    fixture32(bytes,100,sizeof(stream)-1);
    bool rejected=false;
    try{(void)psprecomp::Elf32Image::from_bytes(bytes).relocation_sites(base);}
    catch(const std::exception&){rejected=true;}
    require(rejected);
}
static void savedata_dependencies(const std::filesystem::path& flash) {
    // Link check only. Keep the game fixture and all firmware images resident.
    psprecomp::Runtime runtime;
    auto& memory=runtime.memory();
    const auto game=psprecomp::Elf32Image::from_bytes(fixture_elf());
    game.load_into(memory);
    pspnative::Kernel kernel(runtime,game,psprecomp::kDefaultPspUserLoadBase);
    pspnative::DeviceServices devices(kernel,false);
    bool rejected=false;
    try{devices.load_font_registry(game);}catch(const std::exception&){rejected=true;}
    require(rejected);
    devices.load_font_registry(psprecomp::Elf32Image::from_file(flash/"vsh/module/vshmain.prx"));
    const auto param=kernel.allocate(512),path=param+272,key=path+64,out=key+32;
    require(param!=0);
    auto reg=[&](unsigned nid,std::initializer_list<unsigned> args){
        auto& cpu=runtime.cpu();
        unsigned i=4;for(auto value:args)cpu.gpr[i++]=value;
        runtime.invoke_import("sceReg",nid,cpu);
        return cpu.gpr[2];
    };
    auto put=[&](unsigned address,const std::string& value){
        memory.copy_in(address,std::span(reinterpret_cast<const std::uint8_t*>(value.c_str()),value.size()+1));
    };
    memory.zero(param,512);memory.store32(param,1);
    require(reg(0x92E41280,{param,2,out})==0);
    auto read=[&](const std::string& category,const char* name,unsigned type,unsigned size){
        put(path,category);put(key,name);
        require(reg(0x1D8A762E,{0,path,2,out})==0);
        const auto cat=memory.load32(out);
        require(reg(0xD4475AA8,{cat,key,out,out+4,out+8})==0);
        const auto handle=memory.load32(out);
        require(memory.load32(out+4)==type&&memory.load32(out+8)==size);
        require(reg(0x28A8E98A,{cat,handle,out,size-1})!=0&&memory.load32(out)==handle);
        require(reg(0x28A8E98A,{cat,handle,out,size})==0);
        require(reg(0xC5768D02,{cat,key,out+64,out+68})==0);
        require(memory.load32(out+64)==type&&memory.load32(out+68)==size);
        require(reg(0x30BE0259,{cat,key,out+72,size})==0);
        for(unsigned i=0;i<size;++i)require(memory.load8(out+i)==memory.load8(out+72+i));
        require(reg(0x0CAE832B,{cat})==0);
    };
    read("/DATA/FONT","num_fonts",2,4);
    const auto fonts=memory.load32(out);require(fonts>0);
    for(unsigned i=0;i<fonts;++i){
        read("/DATA/FONT/PROPERTY/INFO"+std::to_string(i),"file_name",3,64);
        const auto file=memory.read_c_string(out,64);
        require(std::filesystem::path(file).filename()==file&&std::filesystem::is_regular_file(flash/"font"/file));
    }
    require(reg(0xFA8A5739,{0})==0);
    kernel.release(param,512);
    std::vector<psprecomp::PspModuleInfo> modules;
    using Symbol=std::pair<std::string,unsigned>;
    std::set<Symbol> functions;
    std::vector<Symbol> references;
    for(const auto* path:{"kd/utility.prx","kd/chnnlsv.prx","vsh/module/pafmini.prx",
                          "vsh/module/common_gui.prx","vsh/module/common_util.prx",
                          "vsh/module/dialogmain.prx","vsh/module/savedata_utility.prx"}){
        const auto image=psprecomp::Elf32Image::from_file(flash/path);
        require(image.is_psp_prx());
        unsigned size=0,alignment=256;
        for(const auto& segment:image.segments())if(segment.type==1&&segment.memory_size){
            require(segment.vaddr<=UINT32_MAX-segment.memory_size);
            size=std::max(size,segment.vaddr+segment.memory_size);
            alignment=std::max(alignment,segment.alignment);
        }
        const auto base=kernel.allocate(size,alignment);
        require(base!=0);
        const auto stats=image.load_and_relocate(memory,base);
        require(!stats.invalid&&!stats.unsupported);
        const auto info=image.find_module_info(memory,base);require(info.has_value());
        modules.push_back(*info);
        for(const auto& imp:image.scan_imports(memory,*info))
            references.emplace_back(imp.library,imp.nid);
    }
    // Resolve after the last relocation to catch overwrites of earlier tables.
    for(const auto& module:modules)
        for(const auto& fn:pspnative::prx_functions(memory,module))
            if(!fn.library.empty())functions.emplace(fn.library,fn.nid);
    for(const char* lib:{"scePaf","sceVshCommonGui","sceVshCommonUtil","sceChnnlsv","sceUtility_private"}){
        unsigned count=0;
        for(const auto& ref:references)if(ref.first==lib){
            if(!functions.contains(ref))throw std::runtime_error("Missing firmware export "+ref.first+" "+std::to_string(ref.second));
            ++count;
        }
        require(count!=0);std::cout<<lib<<" matched imports: "<<count<<'\n';
    }
}
static void kirk_request(unsigned command,unsigned capacity,unsigned input,unsigned size,unsigned offset=0){
    psprecomp::Runtime runtime;
    auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());
    auto& memory=runtime.memory();
    image.load_into(memory);
    memory.enable_data_cache();
    pspnative::Kernel kernel(runtime,image,psprecomp::kDefaultPspUserLoadBase);
    pspnative::DeviceServices devices(kernel,false);
    // Cross a cache line with dirty bytes on both sides of the DMA range.
    constexpr unsigned address=0x08900038;
    auto& regs=runtime.cpu().gpr;
    regs[4]=address+offset;regs[5]=capacity;regs[6]=input;regs[7]=size;regs[8]=command;
    memory.store32(address-4,0x12345678);memory.store32(address+20,0x76543210);
    memory.zero(address,20);
    if(command!=14||capacity!=20||input||size||offset){
        devices.savedata_kirk();
        require(runtime.stopped()&&runtime.stop_reason().starts_with("Unverified KIRK"));
        for(unsigned i=0;i<20;++i)require(memory.load8(address+i)==0&&memory.device_load8(address+i)==0);
    }else{
        std::array<std::uint8_t,20> previous{};
        for(unsigned attempt=0;attempt<16;++attempt){
            regs[2]=UINT32_MAX;
            devices.savedata_kirk();
            require(!runtime.stopped()&&regs[2]==0);
            std::array<std::uint8_t,20> data{};
            memory.copy_out(address,data);
            require(data!=previous&&std::any_of(data.begin(),data.end(),[](auto b){return b!=0;}));
            for(unsigned i=0;i<20;++i)require(memory.device_load8(address+i)==data[i]);
            previous=data;
        }
    }
    require(memory.load32(address-4)==0x12345678&&memory.load32(address+20)==0x76543210);
}
// KIRK 0x0E with a replaced entropy source: a failing provider and a run of invalid samples stop the machine
// explicitly without touching the output, and an out-of-range sample is drawn again.
static unsigned entropy_calls;
static void kirk_entropy(pspnative::DeviceServices::EntropySource source,const char* stop,unsigned calls,unsigned first_byte=0){
    psprecomp::Runtime runtime;
    auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());
    auto& memory=runtime.memory();
    image.load_into(memory);
    memory.enable_data_cache();
    pspnative::Kernel kernel(runtime,image,psprecomp::kDefaultPspUserLoadBase);
    pspnative::DeviceServices devices(kernel,false);
    devices.use_entropy_source(source);entropy_calls=0;
    constexpr unsigned address=0x08900038;
    auto& regs=runtime.cpu().gpr;
    regs[2]=UINT32_MAX;regs[4]=address;regs[5]=20;regs[6]=0;regs[7]=0;regs[8]=14;
    memory.store32(address-4,0x12345678);memory.store32(address+20,0x76543210);
    memory.zero(address,20);
    devices.savedata_kirk();
    require(entropy_calls==calls);
    if(stop){
        require(runtime.stopped()&&runtime.stop_reason().starts_with(stop)&&regs[2]==UINT32_MAX);
        for(unsigned i=0;i<20;++i)require(memory.load8(address+i)==0&&memory.device_load8(address+i)==0);
    }else{
        require(!runtime.stopped()&&regs[2]==0);
        for(unsigned i=0;i<20;++i)require(memory.device_load8(address+i)==(i?i:first_byte));
    }
    require(memory.load32(address-4)==0x12345678&&memory.load32(address+20)==0x76543210);
}
static void mp3_mode_extension() {
    // MPEG-1 Layer III mono, 32 kbps at 44.1 kHz. Each granule codes one
    // positive spectral line (table 1). Mode extension only applies to joint stereo.
    std::array<std::uint8_t,104> frame{
        0xff,0xfb,0x10,0xc0,0x00,0x00,0x00,0x0c,0x03,0x90,0x00,
        0x80,0x00,0x00,0x01,0x80,0x72,0x00,0x10,0x00,0x00,0x48};
    auto decode=[&] {
        pspnative::Mp3Decoder decoder;
        std::array<std::int16_t,2304> pcm{};
        const auto result=decoder.decode(frame,pcm);
        require(result.bytes==frame.size()&&result.samples==1152);
        return pcm;
    };
    const auto mono=decode();
    require(std::any_of(mono.begin(),mono.end(),[](auto sample){return sample!=0;}));
    frame[3]|=0x10;
    require(decode()==mono);
}
int main(int argc,char** argv) {
    try {
        mp3_mode_extension();
        {
            std::array<std::uint8_t,20> a{},b{};
            require(pspnative::DeviceServices::system_entropy(a.data(),a.size())&&pspnative::DeviceServices::system_entropy(b.data(),b.size())&&a!=b);
            kirk_entropy([](std::uint8_t*,std::size_t){++entropy_calls;return false;},"Host entropy source failed",1);
            kirk_entropy([](std::uint8_t* p,std::size_t n){++entropy_calls;std::fill(p,p+n,std::uint8_t{});return true;},
                "No valid host entropy for savedata KIRK after 8 samples",pspnative::DeviceServices::entropy_attempts);
            // At or above the curve order (0xFFFFFFFFFFFFFFFEFFFFB5AE3C523E63944F2127), then a valid scalar 0x7f 01 02 .. 13.
            kirk_entropy([](std::uint8_t* p,std::size_t n){
                for(std::size_t i=0;i<n;++i)p[i]=entropy_calls?std::uint8_t(i?i:0x7f):0xff;++entropy_calls;return true;},nullptr,2,0x7f);
        }
        {
            // scePowerCancelRequest returns and clears the pending power-switch request word; nothing posts one, so
            // repeated cancels and queries keep reporting none and leave the suspend word and clocks alone.
            psprecomp::Runtime machine;
            auto fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());fixture.load_into(machine.memory());
            machine.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel owner(machine,fixture,0x08804000);owner.boot(0x08804000,"test");
            pspnative::DeviceServices power(owner,false);
            auto call=[&](const char* library,unsigned nid,unsigned argument=0){
                auto& cpu=machine.cpu();cpu.gpr[4]=argument;cpu.gpr[2]=0xdeadbeef;machine.invoke_import(library,nid,cpu);
                require(!machine.stopped());return cpu.gpr[2];
            };
            const auto bus=call("scePower",0x478FE6F5);require(bus!=0xdeadbeef);
            for(int i=0;i<3;++i)require(call("scePower",0xDB62C9CF)==0&&call("scePower",0x7FA406DD)==0);
            require(call("scePower_driver",0xBA566CD0,0x1234)==0);
            // A pause request is only answered here; the drivers hear of it later and the session goes on.
            require(call("scePower_driver",0xD79B0122,1)==0&&!owner.exited&&!owner.load_exec);
            require(call("scePower",0xDB62C9CF)==0&&call("scePower",0xDB62C9CF)==0&&call("scePower",0x7FA406DD)==0&&call("scePower",0x478FE6F5)==bus);
        }
        for(const auto* profile:{&pspnative::psp_1000,&pspnative::psp_2000,&pspnative::psp_3000,&pspnative::psp_go,&pspnative::psp_street}){
            // What the firmware sees of each model: its number, its partitions, its eDRAM and its driver variants.
            const bool second=profile->model!=0,go=profile->model==4,street=profile->model==10,third=profile->model>=2&&!street;
            {   // The XMB of a model with 64 MiB has its own partitions: 48 MiB for the user, volatile memory at the end.
                psprecomp::Runtime machine(profile->ram_size,profile->edram_size);
                auto fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());fixture.load_into(machine.memory());
                machine.register_function(0x08804000,&entry,"entry");
                pspnative::Kernel xmb(machine,fixture,0x08804000,*profile,true);xmb.boot(0x08804000,"vsh");
                pspnative::DeviceServices services(xmb,true);
                auto ask=[&](const char* library,unsigned nid,std::initializer_list<unsigned> arguments={}){
                    auto& cpu=machine.cpu();unsigned at=4;for(const auto value:arguments)cpu.gpr[at++]=value;
                    machine.invoke_import(library,nid,cpu);require(!machine.stopped());return cpu.gpr[2];
                };
                const bool large=profile->ram_size>0x02000000;
                require(ask("SysMemUserForUser",0xACBD88CA)==(large?0x03000000u:0x01800000u));
                require(ask("SysMemForKernel",0x53D50AC2,{8})==0x800200d6&&ask("SysMemForKernel",0x53D50AC2,{9})==0x800200d6);
                require(xmb.partition_at(0x0BFFFF00)==(large?5u:0u)&&xmb.partition_at(0x08400000)==(large?1u:5u));
                require(ask("sceSuspendForUser",0xA14F40B2,{0,0x08900000,0x08900004})==0);
                require(machine.memory().load32(0x08900000)==(large?0x0B800000u:0x08400000u)&&
                        machine.memory().load32(0x08900004)==(large?0x00800000u:0x00400000u));
                require(ask("sceSuspendForUser",0xA569E425,{0})==0);
            }
            psprecomp::Runtime machine(profile->ram_size,profile->edram_size);
            auto fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());fixture.load_into(machine.memory());
            machine.register_function(0x08804000,&entry,"entry");
            bool rejected=false;
            try{pspnative::Kernel other(machine,fixture,0x08804000,second?pspnative::psp_1000:pspnative::psp_2000);}
            catch(const psprecomp::Error&){rejected=true;}
            require(rejected);
            pspnative::Kernel owner(machine,fixture,0x08804000,*profile);owner.boot(0x08804000,"test");
            pspnative::DeviceServices devices(owner,false);pspnative::DriverServices drivers(owner);
            pspnative::GeServices ge(owner,false,1,false);
            auto call=[&](const char* library,unsigned nid,std::initializer_list<unsigned> arguments={}){
                auto& cpu=machine.cpu();unsigned at=4;for(const auto value:arguments)cpu.gpr[at++]=value;
                cpu.gpr[2]=0xdeadbeef;machine.invoke_import(library,nid,cpu);require(!machine.stopped());return cpu.gpr[2];
            };
            require(call("SysMemForKernel",0x07C586A1)==profile->model);
            require(call("SysMemUserForUser",0xACBD88CA)==0x01800000);
            require(call("SysMemForKernel",0x53D50AC2,{2})==0x01800000&&call("SysMemForKernel",0x53D50AC2,{7})==0x800200d6);
            require(call("SysMemForKernel",0x53D50AC2,{8})==(profile->model?0x00400000u:0x800200d6u));
            require(call("SysMemUserForUser",0x2A3E5280,{0x08800000,0,0})==0);
            require(call("SysMemUserForUser",0x2A3E5280,{0x0A000000,0,0})==0x800200d3);
            {const auto info=call("SysMemForKernel",0xEF29061C);
                require(call("SysMemForKernel",0x1404C1AA,{1})==0&&machine.memory().load32(info+0x60)==1&&(machine.memory().load32(info+4)&0x200));}
            // No accessory: what the firmware sends one is only remembered, and it has no key, event or cable.
            require(call("sceHprm_driver",0x301063CC,{2,1})==0);
            require(call("sceHprm_driver",0x301063CC,{UINT32_MAX,0})==(second&&!street?6u:0u));
            require(call("sceHprm_driver",0x301063CC,{1,UINT32_MAX})==(second&&!street?2u:0u));
            const auto pending=owner.allocate(8);
            machine.memory().store32(pending,7);machine.memory().store32(pending+4,7);
            require(call("sceHprm_driver",0x8C728BB4,{pending,0})==0&&machine.memory().load32(pending)==0&&machine.memory().load32(pending+4)==7);
            require(call("sceHprm_driver",0x1910B327,{pending+4})==0&&machine.memory().load32(pending+4)==0);
            if(second)require(call("sceHprm_driver",0xB2BEADB8)==0);
            const auto name=owner.allocate(256);machine.memory().store32(name,0x006c7076);
            unsigned caller=0x08804000;  // an import returns to its caller, so each call starts from there again
            auto pool=[&](unsigned part){machine.cpu().pc=caller;return call("ThreadManForUser",0x56C039B5,{name,part,0,0x1000,0});};
            for(const auto part:{1u,3u,4u})require(pool(part)==0x800200d1);
            for(const auto part:{8u,9u,12u})require(pool(part)==(second?0x800200d1u:0x800200d2u));
            require(pool(7)==0x800200d2&&pool(5)==0x800200d2&&!(pool(2)&0x80000000));
            caller=0x08000100;
            for(const auto part:{8u,9u,12u})require(bool(pool(part)&0x80000000)==!second);
            if(second){
                caller=0x0A000100;require(!(pool(1)&0x80000000));  // code in those partitions is the kernel's
                require(owner.partition_at(0x0B800000)==8&&owner.partition_at(0x0A000000)==9&&!owner.partition_at(0x0BC00000));
            }
            require(call("sceGe_driver",0x547EC5F0)==profile->edram_size&&call("sceGe_user",0x1F6752AD)==0x00200000);
            require(call("sceGe_driver",0xD8633888,{0x00300000})==0x80000104);
            require(call("sceGe_driver",0xD8633888,{0x00400000})==(second?0:0x80000104u));
            require(call("sceGe_user",0x1F6752AD)==profile->edram_size);
            require(call("sceGe_driver",0xD8633888,{0x00200000})==0&&call("sceGe_user",0x1F6752AD)==0x00200000);
            require(call("sceHprm_driver",0x9BDE174B)==(go?0x31033:street?0x20033:third?0x11131:second?0x1131:0x31));
            require(call("sceHprm",0x219C58F1)==(third?1:0)&&call("sceHprm",0x7E69EDA4)==0);
            if(go){
                // Bluetooth with its radio off, then on with no device around: a search runs its time and finds none.
                constexpr const char *radio="sceBSMan_driver",*menu="sceBSMan";
                const auto buffer=owner.allocate(8*84),event=owner.create_event("bluetooth",0,0);
                require(call(menu,0x93274AD7)==0&&call(menu,0x0D22C74D)==0x802f0203&&call(menu,0xB26CE1A5,{buffer,8})==0x802f0203);
                require(call("sceUsbHost_driver",0x433B2626)==0&&call("sceUsbHost_driver",0x433B2626)==0x80300001&&call(radio,0xE7E88A6D)==0);
                require(call(menu,0x93274AD7)==1&&call(menu,0xED295515)==1&&call(menu,0x0D22C74D)==0);
                require(call(menu,0xC87D668C,{2,event})==0&&call(menu,0xC87D668C,{2,event})==0x802f0104&&call(menu,0xC87D668C,{0,event})==0x802f0101);
                require(call(menu,0xA1668C86,{2,buffer})==0x802f0101&&call(menu,0xA1668C86,{2,event})==0);
                require(call(menu,0xB49DE610,{buffer,8,0})==0x802f0183&&call(menu,0xB26CE1A5,{buffer,9})==0x802f0101);
                require(call(menu,0xB26CE1A5,{buffer,8})==0&&call(menu,0xB26CE1A5,{buffer,8})==0x802f0182);
                require(call(menu,0x399B322D)==0&&call(menu,0xB49DE610,{buffer,8,0})==0x802f0183);
                machine.memory().store32(buffer,80);machine.memory().store32(buffer+4,0x55555555);
                require(call(menu,0xCBD232D1,{8,buffer})==0&&machine.memory().load32(buffer)==80&&machine.memory().load32(buffer+4)==0);
                for(const auto nid:{0x1722CC21u,0xCBD232D1u,0x1238F36Eu,0xCCED8471u})require(call(menu,nid,{9,buffer,buffer})==0x802f0101);
                require(call(menu,0x340EA58E,{3,2})==0&&call(menu,0x249C7FCB,{3})==2&&call(menu,0x340EA58E,{3,4})==0x802f0101);
                require(call(radio,0xD2BB25DC)==0&&call("sceUsbHost_driver",0xF29704D3)==0);
            }
            {   // Recording works on every model: the input is silent, and takes the time the converter would.
                pspnative::AudioServices audio(owner);
                const auto pcm=owner.allocate(256);machine.memory().store32(pcm,0x55555555);
                require(call("sceAudio",0xA633048E)==0x80000001&&call("sceAudio",0x6D4BEC68,{64,44100,pcm})==0x80000001);
                require(call("sceAudio_driver",0x5182B550,{2})==0&&call("sceAudio",0x7DE61688,{0,0,0})==0x80000102);
                require(call("sceAudio_driver",0x5182B550,{1})==0&&call("sceAudio",0xE926D3FB,{0x88900000})==0x80260004);
                require(call("sceAudio",0xE926D3FB,{pcm+64})==0&&call("sceAudio",0xA633048E)==0);
                require(call("sceAudio",0xA708C6A6)==0x80260001&&call("sceAudio",0x87B2E651)==0x80260001);
                require(call("sceAudio",0x6D4BEC68,{64,44100,0x88900000})==0x80260004);
                require(call("sceAudio",0x086E5895,{64,11025,pcm})==64&&call("sceAudio",0xA633048E)==1);
                require(call("sceAudio",0x6D4BEC68,{64,11025,pcm})==0x80260010);
            }
            require(call("sceCodec_driver",0xE4456BC3,{1})==(second?0:0x80000102u)&&call("sceCodec_driver",0xE4456BC3,{2})==0x80000102);
        }
        kirk_request(14,20,0,0);
        kirk_request(14,19,0,0);
        kirk_request(14,21,0,0);
        kirk_request(14,20,0,0,1);
        kirk_request(14,20,0x08900000,4);
        kirk_request(4,20,0,0);
        {
            // A disc in the drive at VSH startup: present, VSH boot identity, inactive until activated.
            psprecomp::Runtime disc_machine;
            auto disc_fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());disc_fixture.load_into(disc_machine.memory());
            disc_machine.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel disc_owner(disc_machine,disc_fixture,0x08804000);disc_owner.boot(0x08804000,"test");
            pspnative::DeviceServices disc_devices(disc_owner,true);disc_devices.bind_vsh_boot();
            for(const auto [nid,value]:{std::pair{0x7233B5BCu,0x100u},{0x27932388u,0u}}){
                disc_machine.invoke_import("InitForKernel",nid,disc_machine.cpu());require(!disc_machine.stopped()&&disc_machine.cpu().gpr[2]==value);
            }
            for(const auto [nid,value]:{std::pair{0x46EBB729u,1u},{0x6B4A146Cu,0x12u}}){
                disc_machine.invoke_import("sceUmdUser",nid,disc_machine.cpu());require(!disc_machine.stopped()&&disc_machine.cpu().gpr[2]==value);
            }
            // umdman's replace state starts permitted in the VSH; prohibiting needs a ready (activated) drive.
            auto umd_call=[&](const char* library,unsigned nid,unsigned a0=0){
                disc_machine.cpu().gpr[4]=a0;disc_machine.invoke_import(library,nid,disc_machine.cpu());
                require(!disc_machine.stopped());return disc_machine.cpu().gpr[2];
            };
            require(umd_call("sceUmdUser",0xCBE9F02A)==0&&umd_call("sceUmdUser",0x87533940)==0x80210001);
            for(unsigned i=0;i<7;++i)disc_machine.memory().store8(0x08920000+i,std::uint8_t("disc0:"[i]));
            disc_machine.cpu().gpr[5]=0x08920000;require(umd_call("sceUmdUser",0xC6183D47,1)==0);
            require(umd_call("sceUmdUser",0x87533940)==0&&umd_call("sceUmdUser",0x87533940)==0&&umd_call("sceUmdUser",0xCBE9F02A)==0);
            // Unregistering needs the registered callback id.
            require(umd_call("sceUmdUser",0xBD2BDE07,5)==0x80010016&&umd_call("sceUmdUser",0xBD2BDE07,0)==0);
            // A retail console is in UMD mode, not DVD mode.
            require(umd_call("KDebugForKernel",0x27B23800)==1&&umd_call("KDebugForKernel",0xB41E2430)==0);
            // sysmem game information from the VSH: disc id, strings and words at their offsets.
            for(unsigned i=0;i<10;++i)disc_machine.memory().store8(0x08920100+i,std::uint8_t("UCUS98653"[i]));
            {auto& cpu=disc_machine.cpu();cpu.gpr[5]=9;cpu.gpr[6]=0;cpu.gpr[7]=0;cpu.gpr[8]=0x11;cpu.gpr[9]=0x22;cpu.gpr[10]=0;}
            require(umd_call("SysMemForKernel",0x807179E7,0x08920100)==0);
            const auto info=umd_call("SysMemForKernel",0xEF29061C);auto& im=disc_machine.memory();
            require(info==disc_owner.game_info()&&im.load32(info)==0xdc&&im.read_c_string(info+0x44,16)=="UCUS98653"&&im.load32(info+0x54)==9
                &&im.load32(info+0xd4)==0x11&&im.load32(info+0xd8)==0x22&&(im.load32(info+4)&0x100));
            // loadexec+0xAC8 carries the set information into the next boot.
            const auto carried=disc_owner.carried_game_info();
            require(carried.size()==0xdc&&carried[0x44]=='U'&&carried[0x54]==9);
            {auto& cpu=disc_machine.cpu();cpu.gpr[5]=0;cpu.gpr[6]=0;cpu.gpr[7]=0;cpu.gpr[10]=0;}
            require(umd_call("SysMemForKernel",0x807179E7,0)==0&&im.load8(info+0x44)==0&&!(im.load32(info+4)&0x100));
            require(disc_owner.carried_game_info().empty());
            // init+0xA8C header on a carried VSH parameter.
            std::vector<std::uint8_t> vsh_param(0x400,0x77);
            const auto block=pspnative::Kernel::vsh_parameter_block(vsh_param);
            require(block.size()==0x400&&block[0]==0&&block[1]==4&&block[4]==0x20&&block[5]==0&&block[0x14]==0&&block[0x18]==0&&block[8]==0x77&&block[0x1c]==0x77);
            require(pspnative::Kernel::vsh_parameter_block({}).empty());
            // No IdStorage: region readers such as chkreg get idstorage's own key and unformatted errors.
            auto& disc_cpu=disc_machine.cpu();auto& disc_memory=disc_machine.memory();
            auto id_call=[&](unsigned nid,unsigned a0,unsigned a1=0,unsigned a2=0,unsigned a3=0){
                disc_cpu.gpr[4]=a0;disc_cpu.gpr[5]=a1;disc_cpu.gpr[6]=a2;disc_cpu.gpr[7]=a3;
                disc_machine.invoke_import("sceIdStorage_driver",nid,disc_cpu);require(!disc_machine.stopped());return disc_cpu.gpr[2];
            };
            for(const auto [key,value]:{std::pair{0x100u,0x80000108u},{0xfff0u,0x80000100u},{0x1fff0u,0x80000100u}})
                require(id_call(0xEB00C509,key,0x08910000)==value);
            require(id_call(0xFEFA40C2,0)==0&&id_call(0x6FE062D1,0x102,0,0x08910000,8)==0x80000108);
            // An imported IdStorage (synthetic leaves): region table present, certificate leaf absent.
            std::vector<std::uint8_t> region(0x200),serial(0x200,0x5A);
            for(unsigned i=0;i<0x200;++i)region[i]=std::uint8_t(i);
            disc_devices.load_idstorage({{0x102,region},{0x050,serial}});
            require(id_call(0xFEFA40C2,0)==1);
            disc_memory.zero(0x08910000,0x210);
            require(id_call(0xEB00C509,0x102,0x08910000)==0&&disc_memory.load8(0x08910000+0x1FF)==0xFF&&disc_memory.load8(0x08910000+0x200)==0);
            disc_memory.zero(0x08910000,0x210);
            require(id_call(0x6FE062D1,0x102,0x38,0x08910000,8)==0&&disc_memory.load32(0x08910000)==0x3B3A3938&&disc_memory.load8(0x08910008)==0);
            require(id_call(0x6FE062D1,0x100,0x38,0x08910000,0xB8)==0x80000025&&id_call(0xEB00C509,0x122,0x08910000)==0x80000025);
            require(id_call(0x6FE062D1,0x102,0x1F8,0x08910000,9)==0x800001fe&&id_call(0x6FE062D1,0xFFF0,0,0x08910000,8)==0x80000100);
            bool rejected=false;
            try{disc_devices.load_idstorage({{0x102,std::vector<std::uint8_t>(0x1FF)}});}catch(const std::exception&){rejected=true;}
            require(rejected&&id_call(0xFEFA40C2,0)==1);
            // An original IdStorage and a regional configuration never mix.
            rejected=false;
            try{disc_devices.configure_region("us");}catch(const std::exception&){rejected=true;}
            require(rejected&&disc_devices.idstorage_source()==pspnative::DeviceServices::IdStorageSource::original);
        }
        {
            // A logical console created with region "us" and no original IdStorage.
            psprecomp::Runtime region_machine;
            auto region_fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());region_fixture.load_into(region_machine.memory());
            region_machine.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel region_owner(region_machine,region_fixture,0x08804000);region_owner.boot(0x08804000,"test");
            pspnative::DeviceServices region_devices(region_owner,true);region_devices.bind_vsh_boot();
            auto& cpu=region_machine.cpu();auto& memory=region_machine.memory();
            auto id_call=[&](unsigned nid,unsigned a0,unsigned a1=0,unsigned a2=0,unsigned a3=0){
                cpu.gpr[4]=a0;cpu.gpr[5]=a1;cpu.gpr[6]=a2;cpu.gpr[7]=a3;
                region_machine.invoke_import("sceIdStorage_driver",nid,cpu);require(!region_machine.stopped());return cpu.gpr[2];
            };
            auto open_psid=[&](const char* library,unsigned address){
                cpu.gpr[4]=address;
                region_machine.invoke_import(library,0xC69BEBCE,cpu);
                require(!region_machine.stopped());
                return cpu.gpr[2];
            };
            constexpr unsigned output=0x08911000;
            for(unsigned i=0;i<16;++i)memory.store8(output+i,0xA5);
            require(open_psid("sceOpenPSID",output)==0xC0520002);
            require(open_psid("sceOpenPSID",0x7ffffff0)==0x80000023);
            require(open_psid("sceOpenPSID",0x80000000)==0x80000023);
            require(region_devices.idstorage_source()==pspnative::DeviceServices::IdStorageSource::absent);
            bool rejected=false;
            try{region_devices.configure_region("jp");}catch(const std::exception&){rejected=true;}
            require(rejected&&region_devices.idstorage_source()==pspnative::DeviceServices::IdStorageSource::absent);
            region_devices.configure_region("us");
            require(region_devices.idstorage_source()==pspnative::DeviceServices::IdStorageSource::regional&&id_call(0xFEFA40C2,0)==1);
            require(open_psid("sceOpenPSID",output)==0xC0520002);
            require(open_psid("sceOpenPSID_driver",output)==0xC0520002);
            for(unsigned i=0;i<16;++i)require(memory.load8(output+i)==0xA5);
            // chkreg's loader: keys 0x102-0x106 into one buffer (here from the copies too), table at +0xB0.
            std::vector<std::uint8_t> umd,copy;
            for(unsigned i=0;i<5;++i){
                memory.zero(0x08910000,0x200);require(id_call(0xEB00C509,0x102+i,0x08910000)==0);
                for(unsigned b=0;b<0x200;++b)umd.push_back(memory.load8(0x08910000+b));
                memory.zero(0x08910000,0x200);require(id_call(0xEB00C509,0x122+i,0x08910000)==0);
                for(unsigned b=0;b<0x200;++b)copy.push_back(memory.load8(0x08910000+b));
            }
            require(umd==copy&&std::all_of(umd.begin(),umd.begin()+0xB0,[](auto b){return b==0;}));
            auto word=[&](unsigned at){return unsigned(umd[at])|unsigned(umd[at+1])<<8|unsigned(umd[at+2])<<16|unsigned(umd[at+3])<<24;};
            unsigned count=0;
            for(unsigned i=0;i<256&&!count;++i)
                if(word(0xB0+i*8)==1&&(word(0xB4+i*8)==0||word(0xB4+i*8)==0x70000000))count=i+1;
            require(count==4);
            auto check_region=[&](unsigned media,unsigned region){
                for(unsigned i=0;i<count;++i)if(word(0xB0+i*8)==(media|region)&&word(0xB4+i*8)==0x80000000)return 1;
                return 0;
            };
            // Worldwide game discs (code 0xF) and North American games and videos start; other regions'
            // videos and an unlisted worldwide video code keep their restriction.
            require(check_region(0,0xF)==1&&check_region(0,1)==1&&check_region(0x20,1)==1);
            for(const unsigned region:{0u,2u,3u,4u,5u,6u,7u,8u,9u,0xAu,0xFu})require(check_region(0x20,region)==0);
            for(const unsigned region:{0u,2u,0xAu})require(check_region(0,region)==0);
            // Only region keys exist: certificates, serials, MACs and other leaves keep the missing-key error.
            for(const unsigned key:{0x100u,0x101u,0x120u,0x121u,0x107u,0x127u,0x050u,0x044u})require(id_call(0xEB00C509,key,0x08910000)==0x80000025);
            require(id_call(0x6FE062D1,0x100,0x38,0x08910000,0xB8)==0x80000025&&id_call(0x6FE062D1,0x101,0x1D0,0x08910000,0x30)==0x80000025);
            rejected=false;
            try{region_devices.load_idstorage({{0x102,std::vector<std::uint8_t>(0x200)}});}catch(const std::exception&){rejected=true;}
            require(rejected);
            rejected=false;
            try{region_devices.configure_region("us");}catch(const std::exception&){rejected=true;}
            require(rejected&&region_devices.idstorage_source()==pspnative::DeviceServices::IdStorageSource::regional);
        }
        {
            psprecomp::Runtime machine;
            auto fixture=psprecomp::Elf32Image::from_bytes(fixture_elf());
            fixture.load_into(machine.memory());
            machine.register_function(0x08804000,&entry,"entry");
            pspnative::Kernel owner(machine,fixture,0x08804000);
            owner.boot(0x08804000,"test");
            pspnative::DeviceServices flash_devices(owner,false);
            require(!machine.has_hle("InitForKernel",0x7233B5BC));
            flash_devices.bind_vsh_boot();
            machine.invoke_import("InitForKernel",0x7233B5BC,machine.cpu());
            require(!machine.stopped()&&machine.cpu().gpr[2]==0x100);
            machine.invoke_import("InitForKernel",0x27932388,machine.cpu());
            require(!machine.stopped()&&machine.cpu().gpr[2]==0);
            // sceResmgr_9DC14891 (mesg_led index container): argument and header checks, then a stop.
            auto resource=[&](unsigned buffer,unsigned size,unsigned plain){
                auto& cpu=machine.cpu();cpu.gpr[4]=buffer;cpu.gpr[5]=size;cpu.gpr[6]=plain;
                machine.invoke_import("sceResmgr",0x9DC14891,cpu);require(!machine.stopped());return cpu.gpr[2];
            };
            auto& flash_memory=machine.memory();
            flash_memory.store32(0x08910000+0xB0,0x9F);
            require(resource(0,0x1F0,0x08910400)==0xFFFFFF37&&resource(0x08910000,0x1F0,0)==0xFFFFFF37);
            require(resource(0x08910000,0x15F,0x08910400)==0xFFFFFF36&&resource(0x08910020,0x1F0,0x08910400)==0xFFFFFF35);
            require(resource(0x00010000,0x1F0,0x08910400)==0xFFFFFF34&&resource(0x08910000,0x1F0,0x08910400)==0xFFFFFED3);
            flash_memory.store32(0x08910000+0xD0,0x0B2B90F0);flash_memory.store32(0x08910000+0xB0,0xA1);
            require(resource(0x08910000,0x1F0,0x08910400)==0xFFFFFF32&&flash_memory.load32(0x08910400)==0xA1);
            // An imported plaintext replaces exactly its own container, in place; bytes to 0x150 are cleared.
            std::vector<std::uint8_t> container(0x1F0,0x5A),text(0x9F,'v');
            container[0xB0]=0x9F;container[0xB1]=container[0xB2]=container[0xB3]=0;
            container[0xD0]=0xF0;container[0xD1]=0x90;container[0xD2]=0x2B;container[0xD3]=0x0B;
            flash_devices.add_decrypted_resource(container,text);
            for(unsigned i=0;i<container.size();++i)flash_memory.store8(0x08910000+i,container[i]);
            require(resource(0x08910000,0x1F0,0x08910400)==0&&flash_memory.load32(0x08910400)==0x9F);
            require(flash_memory.load8(0x08910000)=='v'&&flash_memory.load8(0x0891009E)=='v'&&flash_memory.load8(0x0891009F)==0);
            require(flash_memory.load8(0x0891014F)==0&&flash_memory.load8(0x08910150)==0x5A);
        }
        if(argc==2)savedata_dependencies(argv[1]);
        psprecomp::Runtime runtime;firmware_relocations(runtime.memory());
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
        runtime.register_function(0x08804000,&entry,"entry");
        pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
        pspnative::DeviceServices devices(kernel,true);
        pspnative::UtilityModules modules(kernel);pspnative::MediaServices media(kernel,modules);pspnative::SasServices sas(kernel,modules);pspnative::MpegServices mpeg(kernel,modules);
        auto& memory=runtime.memory();
        auto call=[&](const char* library,unsigned nid,std::initializer_list<unsigned> args) {
            runtime.cpu().pc=0x08804010;runtime.cpu().gpr[31]=0x08804018;unsigned i=4;for(auto value:args)runtime.cpu().gpr[i++]=value;
            runtime.invoke_import(library,nid,runtime.cpu());require(!runtime.stopped());return runtime.cpu().gpr[2];
        };
        {
            const auto area=kernel.allocate(256,256,false);
            memory.zero(area,256);
            require(call("InitForKernel",0x7233B5BC,{})==0x200);
            require(call("InitForKernel",0x27932388,{})==0x20);
            const auto event=kernel.create_event("poll",0,3);
            require(call("ThreadManForUser",0x30FD48F0,{event,1,0x20,area})==0&&memory.load32(area)==3);
            require(call("ThreadManForUser",0x30FD48F0,{event,1,0,area})==0x800201af&&memory.load32(area)==2);
            require(call("ThreadManForUser",0x30FD48F0,{event,3,1,area})==0);
            require(call("ThreadManForUser",0xEF9E4C70,{event})==0);
            require(call("sceRtc",0x3F7AD767,{area})==0&&memory.load32(area+4)>0);
            require(call("sceRtc",0xE7C27D1B,{area})==0&&memory.load16(area+2)>=1&&memory.load16(area+2)<=12);
            {
                // 2026-12-14 13:45:30.000250 UTC as microseconds since 0001-01-01; then the leap day 2024-02-29.
                auto tick=[&](std::uint64_t value){memory.store32(area+16,unsigned(value));memory.store32(area+20,unsigned(value>>32));};
                auto date=[&](unsigned i){return memory.load16(area+2*i);};
                const std::uint64_t days=739963,stamp=((days*86400+13*3600+45*60+30)*1000000)+250;
                tick(stamp);require(call("sceRtc",0x7ED29E40,{area,area+16})==0);
                require(date(0)==2026&&date(1)==12&&date(2)==14&&date(3)==13&&date(4)==45&&date(5)==30&&memory.load32(area+12)==250);
                tick(738944ull*86400*1000000);require(call("sceRtc",0x7ED29E40,{area,area+16})==0&&date(0)==2024&&date(1)==2&&date(2)==29);
                tick(0);require(call("sceRtc",0x7ED29E40,{area,area+16})==0&&date(0)==1&&date(1)==1&&date(2)==1);
                // sceRtcGetTick turns the fields back into the same ticks, leap day and the first tick included.
                auto back=[&]{require(call("sceRtc",0x6FF40ACC,{area,area+24})==0);return memory.load32(area+24)|std::uint64_t(memory.load32(area+28))<<32;};
                require(back()==0);
                tick(738944ull*86400*1000000+1);require(call("sceRtc",0x7ED29E40,{area,area+16})==0&&back()==738944ull*86400*1000000+1);
                tick(stamp);require(call("sceRtc",0x7ED29E40,{area,area+16})==0&&back()==stamp);
                {   // Seconds since 1970, 100 ns units since 1601 and FAT time, with the firmware's limits.
                    const auto unix_time=unsigned(stamp/1000000-62135596800ull);const auto out=area+24;
                    require(call("sceRtc",0x27C4594C,{area,out})==0&&memory.load32(out)==unix_time);
                    require(call("sceRtc",0xE1C93E47,{area,out})==0&&memory.load32(out)==unix_time&&memory.load32(out+4)==0);
                    require(call("sceRtc",0xE1C93E47,{area,0})==0&&call("sceRtc",0xE1C93E47,{area,0x88000000})==0x80000023);
                    require(call("sceRtc",0xCF561893,{area,out})==0&&(memory.load32(out)|std::uint64_t(memory.load32(out+4))<<32)==stamp*10-504911232000000000ull);
                    require(call("sceRtc",0x36075567,{area,out})==0&&memory.load32(out)==((46u<<25)|(12u<<21)|(14u<<16)|(13u<<11)|(45u<<5)|15u));
                    memory.store32(area+12,0);
                    require(call("sceRtc",0x3A807CC8,{area+32,unix_time})==0&&call("sceRtc",0x1909C99B,{area+48,0,unix_time,0})==0);
                    for(unsigned i=0;i<16;i+=4)require(memory.load32(area+32+i)==memory.load32(area+i)&&memory.load32(area+48+i)==memory.load32(area+i));
                    memory.store16(area,1969);require(call("sceRtc",0x27C4594C,{area,out})==0x800001fe&&memory.load32(out)==0);
                    require(call("sceRtc",0x36075567,{area,out})==UINT32_MAX&&memory.load32(out)==0);
                    memory.store16(area,2108);require(call("sceRtc",0x27C4594C,{area,out})==0x800001fe&&memory.load32(out)==0x7fffffff);
                    require(call("sceRtc",0x36075567,{area,out})==UINT32_MAX&&memory.load32(out)==0xff9fbf7d);
                    memory.store16(area,0);require(call("sceRtc",0x6FF40ACC,{area,out})==0x800001fe);
                    tick(stamp);require(call("sceRtc",0x7ED29E40,{area,area+16})==0);
                    memory.store16(area+2,13);require(call("sceRtc",0x6FF40ACC,{area,out})==0);  // the month is clamped to December
                    require((memory.load32(out)|std::uint64_t(memory.load32(out+4))<<32)==stamp);
                    memory.store16(area+2,12);
                }
                require(call("sceRtc",0x6FF40ACC,{0x88000000,area+24})==0x80000023);
                require(call("sceRtc",0x7ED29E40,{0x88000000,area+16})==0x80000023);
                // The firmware's sceRtcSetConf zone (-180) plus daylight saving (+60) minutes.
                require(call("sceRtc_driver",0xDFF30673,{0,0,unsigned(-180),60})==0);
                tick(stamp);require(call("sceRtc",0x34885E0D,{area+16,area+24})==0);
                require((memory.load32(area+24)|std::uint64_t(memory.load32(area+28))<<32)==stamp-120ull*60000000);
                require(call("sceWlanDrv",0xD7763699,{})==0);  // no wireless device: the switch is off
                {   // Libc time: time_t of the current UTC tick, gettimeofday only the time of day, clock the tick's low word.
                    require(call("sceRtc",0x3F7AD767,{area+32})==0);
                    const auto before=memory.load32(area+32)|std::uint64_t(memory.load32(area+36))<<32;
                    const auto seconds=call("UtilsForUser",0x27CC57F0,{area+40});
                    require(memory.load32(area+40)==seconds&&seconds>=before/1000000-62135596800ull&&seconds<=before/1000000-62135596800ull+2);
                    require(call("UtilsForUser",0x27CC57F0,{0})-seconds<=2&&call("UtilsForUser",0x27CC57F0,{0x88000000})==0);
                    memory.store32(area+56,7);memory.store32(area+60,7);require(call("UtilsForUser",0x71EC4271,{area+44,area+56})==0);
                    require(memory.load32(area+44)<86400&&memory.load32(area+48)<1000000&&memory.load32(area+56)==0&&memory.load32(area+60)==0);
                    require((seconds-memory.load32(area+44))%86400<=2&&call("UtilsForUser",0x71EC4271,{0x88000000,0})==1);
                    require(call("UtilsForUser",0x91E4F6A7,{})-unsigned(before)<10000000);
                }
                // sceRtcCompareTick orders the full 64-bit ticks: equal high words fall back to the low words.
                tick(stamp);memory.store32(area+24,unsigned(stamp)+1);memory.store32(area+28,unsigned(stamp>>32));
                require(call("sceRtc",0x9ED0AE87,{area+16,area+24})==UINT32_MAX&&call("sceRtc",0x9ED0AE87,{area+24,area+16})==1);
                require(call("sceRtc",0x9ED0AE87,{area+16,area+16})==0);
                memory.store32(area+24,0);memory.store32(area+28,unsigned(stamp>>32)+1);
                require(call("sceRtc",0x9ED0AE87,{area+16,area+24})==UINT32_MAX&&call("sceRtc",0x9ED0AE87,{area+24,area+16})==1);
            }
            memory.store32(area,0x12345678);
            require(call("sceDmac",0x617F3FE6,{area+64,area,4})==0&&memory.load32(area+64)==0x12345678);
            require(call("sceSuspendForKernel",0x3E0271D3,{0,area,area+4})==0);
            require(memory.load32(area)==0x08400000&&memory.load32(area+4)==0x400000);
            // Without a registered debug GPIO handler both calls return 0, as sysmem does on retail consoles.
            require(call("UtilsForUser",0x6AD345D7,{0xFF})==0&&call("UtilsForUser",0x37FB5C42,{})==0);
            require(call("sceSuspendForUser",0xA14F40B2,{0,area+48,area+52})==0x802b0200&&call("sceSuspendForUser",0xA14F40B2,{1,0,0})==0x800200d2);
            const auto pool=call("ThreadManForUser",0xC07BB470,{area+32,5,0,64,2,0});
            require(pool<0x80000000);
            require(call("ThreadManForUser",0x623AE665,{pool,area,0})==0);
            const auto address=memory.load32(area);
            require(address>=0x08400000&&address<0x08800000);
            require(call("SysMemUserForUser",0x2A3E5280,{address,area+8,area+12})==0);
            require(memory.load32(area+8)==5);
            require(call("ThreadManForUser",0xED1410E0,{pool})==0);
            require(call("SysMemUserForUser",0x2A3E5280,{address,area+8,area+12})==0x800200cb);
            require(call("sceSuspendForUser",0xA569E425,{0})==0&&!kernel.volatile_locked);
            memory.store32(area+48,0);memory.store32(area+52,0);
            require(call("sceSuspendForUser",0xA14F40B2,{0,area+48,area+52})==0&&kernel.volatile_locked&&
                    memory.load32(area+48)==0x08400000&&memory.load32(area+52)==0x400000);
            require(call("sceSuspendForUser",0xA569E425,{0})==0&&!kernel.volatile_locked);
            require(call("ThreadManForUser",0x19CFF145,{area,area+32,0x200,0,0})==0);
            require(memory.load32(area+16)&&memory.load32(area+8)==0x200);
            require(call("Kernel_Library",0xBEA46419,{area,2,0})==0);
            require(call("Kernel_Library",0xDC692EE3,{area,1})==0&&memory.load32(area)==3);
            require(call("Kernel_Library",0x15B6446B,{area,4})==0x800201ce);
            require(call("Kernel_Library",0x15B6446B,{area,3})==0&&!memory.load32(area+4));
            require(call("ThreadManForUser",0x60107536,{area})==0);
            require(call("Kernel_Library",0x37431849,{area,1})==0x800201ca&&call("Kernel_Library",0xDC692EE3,{area,1})==0x800201c4);
            for(unsigned handler:{area,area+64}){
                memory.store32(handler,64);
                memory.store32(handler+12,0x08804000);
                require(call("sceSysEventForKernel",0xCD9E4BB5,{handler})==0);
            }
            require(memory.load32(area+64+24)==area);
            require(call("sceSysEventForKernel",0xD7D3FDCD,{area})==0);
            require(memory.load32(area+64+24)==0);
            require(call("sceSysEventForKernel",0xD7D3FDCD,{area+64})==0);
            memory.store32(area,0x43420041);
            require(call("SysclibForKernel",0x52DF196C,{area})==1);
            require(call("SysclibForKernel",0x10F3BB61,{area+8,0xff,4})==area+8);
            require(call("SysclibForKernel",0xC0AB8932,{area,area+8})==unsigned(65-255));
            require(call("SysclibForKernel",0x7AB35214,{0,0,0})==0);
            require(call("SysclibForKernel",0x7AB35214,{area,area+8,1})==unsigned(65-255));
            memory.store8(area+8,65);
            require(call("SysclibForKernel",0x7AB35214,{area,area+8,1})==0);
            require(call("SysclibForKernel",0x7AB35214,{area,area+8,2})==unsigned(-255));
            require(call("SysclibForKernel",0xB49A7697,{area+8,area,4})==area+8);
            require(memory.load32(area+8)==65&&call("SysclibForKernel",0xC0AB8932,{area,area+8})==0);
            kernel.release(area,256);
        }
        auto load=[&](unsigned id){return call("sceUtility",0x2A2B3DE0,{id});};
        require(load(0x500)==0&&modules.loaded(0x500)&&load(0x500)==0x80111102);
        require(call("scePspNpDrm_user",0xA1336091,{0})==0x80550902);
        require(call("scePspNpDrm_user",0xA1336091,{kernel.allocate(16)})==0);
        require(call("scePspNpDrm_user",0x9B745542,{})==0);
        require(call("sceUtility",0xE49BFE92,{0x500})==0&&!modules.loaded(0x500));
        modules.bind_disc([](std::string_view path)->std::string {
            return path=="audio.prx"?"97904138ebbb4679b8ee68b88992cec3cc00678eec9416e8d2d50b061eaff27e":"";
        });
        const auto path=kernel.allocate(64);
        unsigned pos=path;for(char c:"disc0:/audio.prx")memory.store8(pos++,c);
        const auto mgr="ModuleMgrForUser";
        auto open_prx=[&]{return call(mgr,0x977DE386,{path,0,0});};
        const auto uid=open_prx();require(uid>0&&uid<0x80000000&&!modules.audio_codec());
        require(open_prx()==0x80020139);
        memory.store32(path+32,42);
        require(call(mgr,0x50F0C1EC,{uid,0,0,path+32,0})==uid&&memory.load32(path+32)==0);
        require(modules.audio_codec()&&!modules.loaded(0x300)&&load(0x300)==0x80111102);
        require(call(mgr,0x2E0911AA,{uid})==0x80020137);
        require(call(mgr,0xD1FF982A,{uid,0,0,0,0})==0&&!modules.audio_codec());
        require(call(mgr,0x2E0911AA,{uid})==uid);
        const auto again=open_prx();require(again!=uid&&again<0x80000000);
        require(call(mgr,0x50F0C1EC,{uid,0,0,0,0})==0x8002012e);
        require(call(mgr,0x2E0911AA,{again})==again);
        {
            // The pre-2.70 AV interface: index 0-7 is module 0x300|index with its own error codes. An older libmpeg
            // container starts on the sceMpegbase of that full codec module, without a disc mpegbase.
            auto av=[&](unsigned nid,unsigned index){return call("sceUtility",nid,{index});};
            require(av(0xC629AF26,8)==0x80110F01&&av(0xF7D8D092,8)==0x80110F01&&av(0xF7D8D092,0)==0x80110F03);
            const auto mpeg_path=kernel.allocate(64);
            unsigned at=mpeg_path;for(char c:"disc0:/MPEG.PRX")memory.store8(at++,c);
            modules.bind_disc([](std::string_view path)->std::string {
                return path=="MPEG.PRX"?"3d26e57d6cf46f1d612755f4a65770a04dbed84b15cae8f841c7851df931fb81":"";
            });
            // A sector-addressed container loaded through its descriptor is the same disc module.
            modules.bind_disc_descriptors([](unsigned fd)->std::string {
                return fd==7?"3d26e57d6cf46f1d612755f4a65770a04dbed84b15cae8f841c7851df931fb81":"";
            });
            const auto by_fd=call(mgr,0xB7F46618,{7,0,0});
            require(by_fd<0x80000000&&call(mgr,0x977DE386,{mpeg_path,0,0})==0x80020139&&call(mgr,0x2E0911AA,{by_fd})==by_fd);
            const auto old_mpeg=call(mgr,0x977DE386,{mpeg_path,0,0});require(old_mpeg<0x80000000);
            require(call(mgr,0x50F0C1EC,{old_mpeg,0,0,0,0})==0x8002012c);
            require(av(0xC629AF26,0)==0&&modules.loaded(0x300)&&av(0xC629AF26,0)==0x80110F02&&load(0x300)==0x80111102);
            const auto start_option=kernel.allocate(32);memory.zero(start_option,20);memory.store32(start_option,20);
            require(call(mgr,0x50F0C1EC,{old_mpeg,0,0,0,start_option})==old_mpeg&&modules.loaded(0x303));
            kernel.release(start_option,32);
            require(call(mgr,0xD1FF982A,{old_mpeg,0,0,0,0})==0&&call(mgr,0x2E0911AA,{old_mpeg})==old_mpeg&&!modules.loaded(0x303));
            require(av(0xF7D8D092,0)==0&&!modules.loaded(0x300));
            kernel.release(mpeg_path,64);
        }
        require(load(0x300)==0);require(load(0x300)==0x80111102);
        require(load(0x301)==0);require(load(0x302)==0);require(load(0x303)==0);
        {
            // sceAtracReinit: ATRAC3plus IDs cost two of six units and come first; IDs in use block it.
            const auto atrac="sceAtrac3plus";
            auto id=[&](unsigned type){return call(atrac,0x780F88D1,{type});};
            require(call(atrac,0x132F1ECA,{0,3})==0);
            require(id(0x1000)==0&&id(0x1000)==1&&id(0x1000)==2&&id(0x1000)==0x80630003&&id(0x1001)==0x80630003);
            require(call(atrac,0x132F1ECA,{4,2})==0x80000021);
            for(unsigned i=0;i<3;++i)require(call(atrac,0x61EB33F5,{i})==0);
            require(call(atrac,0x132F1ECA,{1,3})==0x80000022);
            require(id(0x1001)==0x80630003&&id(0x1000)==0);
            require(call(atrac,0x61EB33F5,{0})==0);
            require(call(atrac,0x132F1ECA,{4,2})==0x80000022&&id(0x1001)==2&&id(0x1001)==3&&id(0x1001)==0x80630003);
            require(call(atrac,0x61EB33F5,{2})==0&&call(atrac,0x61EB33F5,{3})==0);
            require(call(atrac,0x132F1ECA,{2,2})==0);  // the module_start layout
            require(id(0x1000)==0&&id(0x1001)==2&&call(atrac,0xE23E3A35,{2,0x08910000})==0x80630010);
            require(call(atrac,0xE23E3A35,{6,0x08910000})==0x80630005);
            require(id(0x1001)==3&&id(0x1001)==0x80630003);
            for(unsigned i:{0u,2u,3u})require(call(atrac,0x61EB33F5,{i})==0);
        }
        {
            // sceMeBootStart: modes 1-4; 2 and 3 share meimg; an absent image fails like sceIoOpen.
            const auto flash=std::filesystem::temp_directory_path()/("psp-native-me-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            std::filesystem::create_directories(flash/"kd"/"resource");
            std::ofstream(flash/"kd"/"resource"/"meimg.img")<<'x';
            media.bind_media_engine(flash);
            const auto me="sceMeCore_driver";
            require(call(me,0x5DFF5C50,{0})==0x80000102&&call(me,0x5DFF5C50,{5})==0x80000102);
            require(call(me,0x5DFF5C50,{1})==0x80010002&&call(me,0x5DFF5C50,{3})==0);
            std::filesystem::remove(flash/"kd"/"resource"/"meimg.img");
            require(call(me,0x5DFF5C50,{2})==0&&call(me,0x5DFF5C50,{3})==0&&call(me,0x5DFF5C50,{4})==0x80010002);
            {   // me_sdimg's list is in main memory and me_blimg keeps its own; meimg's returns with it.
                constexpr unsigned context=0x089A0000;
                std::ofstream(flash/"kd"/"resource"/"me_blimg.img")<<'x';std::ofstream(flash/"kd"/"resource"/"meimg.img")<<'x';
                std::ofstream(flash/"kd"/"resource"/"me_sdimg.img")<<'x';
                for(const auto [mode,first]:{std::pair{4u,0x127d90u},{1u,0x08387910u},{3u,0x18ea90u}}){
                    memory.zero(context,0x60);memory.store32(context+0x10,context+0x100);
                    require(call(me,0x5DFF5C50,{mode})==0&&call("sceVideocodec",0xC01EC829,{context,0})==0);
                    require(call("sceVideocodec",0x2D31F5B1,{context,0})==0&&memory.load32(context+0x5c)==first);
                    require(call("sceVideocodec",0x4F160BF4,{context,0})==0);
                    // avcodec keeps audio instances in eDRAM only, so it gives a main-memory block back.
                    memory.zero(context,0x6c);memory.store32(context+0x10,0x3f00);
                    require(call("sceAudiocodec",0x3A20A200,{context,0x1000})==(mode==1?0x807f0003u:0u));
                    if(mode!=1)require(call("sceAudiocodec",0x29681260,{context})==0);
                }
            }
            // ME commands 0x186/0x187: clock ratio numerator/denominator, checked by the meimg setters.
            for(unsigned nid:{0x1862B784u,0xE9F69ACFu}){
                const auto power="sceMePower_driver";
                require(call(power,nid,{1,2})==0&&call(power,nid,{0x1ff,0x1ff})==0&&call(power,nid,{1,1})==0);
                require(call(power,nid,{0x200,0x300})==0x800001FE&&call(power,nid,{2,1})==0x800001FE&&call(power,nid,{0,0})==0x800001FE);
            }
            // AVC power: repeated requests change nothing and every request returns 0.
            for(unsigned on:{1u,1u,0u,0u,1u})require(call("sceMePower_driver",0xB37562AA,{on})==0);
            std::filesystem::remove_all(flash);
        }
        {
            // avcodec boundary over the meimg heap: first-fit blocks with 16-byte headers from 0x18EA80.
            kernel.interrupts_enabled=false;  // complete ME jobs without waiting on the timeline
            constexpr unsigned v=0x089A0000,info=0x089A0100,au=0x089A0200,ac=0x089A0400,nodes=0x089A0600,picture=0x089A0800,planes=0x089A1000,rgb=0x089B0000;
            memory.zero(v,0x2000);memory.store32(v+0x10,info);
            const auto video="sceVideocodec",audio="sceAudiocodec",base="sceMpegbase";
            require(call(video,0xC01EC829,{v,3})==0x806201fe);
            require(call(video,0xC01EC829,{v,0})==0&&memory.load32(v)==0x05100601&&memory.load32(v+0x18)==0x3c2c&&memory.load32(v+8)==1);
            require(call(video,0x2D31F5B1,{v,0})==0&&memory.load32(v+0x5c)==0x18ea90&&memory.load32(v+0x14)==0x18eac0);
            require(call(video,0x2D31F5B1,{v,0})==0x806201fe);
            memory.store8(ac+0x28,0x28);memory.store8(ac+0x29,0x5c);memory.store32(ac+0x14,1);memory.store32(ac+0x30,1);
            memory.store32(ac+0x18,au);memory.store32(ac+0x20,rgb);
            require(call(audio,0x9D3F790C,{0x00010000,0x1000})==0x807f0002&&call(audio,0x9D3F790C,{ac,0x1006})==0x80000004);
            require(call(audio,0x9D3F790C,{ac,0x1000})==0&&memory.load32(ac+0x10)==0x7bc0);
            // The video block (0x3C80 bytes plus its header) precedes the audio one.
            require(call(audio,0x3A20A200,{ac,0x1000})==0&&memory.load32(ac+0x68)==0x192720&&memory.load32(ac+0x0c)==0x192740);
            require(call(audio,0x5B37EB1D,{ac,0x1000})==0&&memory.load32(ac+0x3c)==2&&memory.load32(ac+0x34)==44100&&memory.load32(ac+0x40)==0x2e8&&memory.load32(ac+0x48)==2);
            require(call(audio,0x70A703F8,{ac,0x1000})==0x807f00fd&&memory.load32(ac+8)==0x211&&memory.load32(ac+0x1c)==0);
            require(call(audio,0x29681260,{ac})==0&&memory.load32(ac+0x0c)==0&&call(audio,0x29681260,{ac})==0x807f0004);
            {
                // MP3: fixed need, version unknown until GetInfo reads a frame header, stereo output. The frame is
                // MPEG2 mono 22050 Hz at 8 kbit/s with one spectral line coded by Huffman table 1.
                memory.zero(ac,0x80);memory.store32(ac+0x18,au);memory.store32(ac+0x20,rgb);memory.store32(ac+0x28,0x5a1);
                require(call(audio,0x9D3F790C,{ac,0x1002})==0&&memory.load32(ac+0x10)==0x3b68&&call(audio,0x3A20A200,{ac,0x1002})==0);
                require(call(audio,0x3DD7EE1A,{ac,0x1002})==0x807f00ff&&call(audio,0x5B37EB1D,{ac,0x1002})==0&&memory.load32(ac+0x38)==9999);
                memory.zero(au,0x100);memory.dcache_range(au,0x100,true,false);
                require(call(audio,0x8ACA11D5,{ac,0x1002})==0x807f00fd&&memory.load32(ac+0x38)==0xffffffffu&&memory.load32(ac+0x2c)==0xffffffffu);
                std::vector<bool> bits;auto put=[&](unsigned value,unsigned count){while(count--)bits.push_back((value>>count)&1);};
                put(0xfff310c0,32);put(0,9);put(3,12);put(1,9);put(200,8);put(0,9);put(0,1);put(1,5);put(0,10);put(0,9);
                put(2,3);  // x=1 y=0, positive
                bits.resize(26*8);
                for(unsigned i=0;i<26;++i){unsigned byte=0;for(unsigned bit=0;bit<8;++bit)byte=byte*2+bits[i*8+bit];memory.store8(au+i,byte);}
                memory.dcache_range(au,0x100,true,false);memory.store32(ac+0x38,9999);
                require(call(audio,0x59176A0F,{ac,0x1002,nodes})==0&&memory.load32(nodes)==0x900);
                require(memory.load32(ac+0x38)==0&&memory.load32(ac+0x3c)==3&&memory.load32(ac+0x44)==1&&memory.load32(ac+0x48)==0&&memory.load32(ac+0x54)==3);
                int peak=0;bool same=true;
                for(unsigned frame=0;frame<3;++frame){
                    require(call(audio,0x70A703F8,{ac,0x1002})==0&&memory.load32(ac+0x1c)==26&&memory.load32(ac+0x24)==0x900);
                    require(memory.load32(ac+0x30)==1&&memory.load32(ac+0x34)==1);
                    memory.dcache_range(rgb,0x900,false,true);
                    for(unsigned i=0;i<576;++i){
                        const int left=static_cast<std::int16_t>(memory.load16(rgb+4*i));
                        same=same&&left==static_cast<std::int16_t>(memory.load16(rgb+4*i+2));peak=std::max(peak,std::abs(left));
                    }
                }
                require(same&&peak>100&&peak<32767);
                memory.store8(au,0);memory.dcache_range(au,64,true,false);
                require(call(audio,0x70A703F8,{ac,0x1002})==0x807f00fd&&memory.load32(ac+0x24)==0&&call(audio,0x29681260,{ac})==0);
                // AAC-LC: one channel with one spectral line; two frames without samples, then 1024 stereo pairs.
                constexpr unsigned frames=0x089A4000;  // the original may read 0x600 bytes
                memory.zero(ac,0x80);memory.store32(ac+0x18,frames);memory.store32(ac+0x20,rgb);memory.store32(ac+0x28,12000);
                require(call(audio,0x9D3F790C,{ac,0x1003})==0&&memory.load32(ac+0x10)==0x658c&&call(audio,0x3A20A200,{ac,0x1003})==0);
                require(call(audio,0x5B37EB1D,{ac,0x1003})==0x807f00ff);
                memory.store32(ac+0x28,44100);require(call(audio,0x5B37EB1D,{ac,0x1003})==0&&call(audio,0x59176A0F,{ac,0x1003,nodes})==0&&memory.load32(nodes)==0x1000);
                bits.clear();put(0,7);put(180,8);put(0,4);put(1,6);put(0,1);put(1,4);put(1,5);put(0,1);put(0,3);put(16,5);put(7,3);
                bits.resize(6*8);memory.zero(frames,0x700);
                for(unsigned i=0;i<6;++i){unsigned byte=0;for(unsigned bit=0;bit<8;++bit)byte=byte*2+bits[i*8+bit];memory.store8(frames+i,byte);}
                memory.dcache_range(frames,0x700,true,false);peak=0;same=true;
                for(unsigned frame=0;frame<4;++frame){
                    require(call(audio,0x70A703F8,{ac,0x1003})==0&&memory.load32(ac+0x1c)==6&&memory.load32(ac+0x24)==(frame<2?0u:0x1000u));
                    memory.dcache_range(rgb,0x1000,false,true);
                    if(frame>1)for(unsigned i=0;i<1024;++i){
                        const int left=static_cast<std::int16_t>(memory.load16(rgb+4*i));
                        same=same&&left==static_cast<std::int16_t>(memory.load16(rgb+4*i+2));peak=std::max(peak,std::abs(left));
                    }
                }
                require(same&&peak>50&&peak<32767);
                // The mode the players ask of a later model leaves room for twice the output; this stream needs half.
                memory.store8(ac+0x2d,1);require(call(audio,0x5B37EB1D,{ac,0x1003})==0&&call(audio,0x59176A0F,{ac,0x1003,nodes})==0&&memory.load32(nodes)==0x2000);
                for(unsigned frame=0;frame<3;++frame)require(call(audio,0x70A703F8,{ac,0x1003})==0&&memory.load32(ac+0x24)==(frame<2?0u:0x1000u));
                for(unsigned i=0;i<0x600;++i)memory.store8(frames+i,0x55);  // a coupling element, outside AAC-LC
                memory.dcache_range(frames,0x600,true,false);
                require(call(audio,0x70A703F8,{ac,0x1003})==0x807f00fd&&memory.load32(ac+0x24)==0&&call(audio,0x29681260,{ac})==0);
                // ATRAC3: the parameter selects the layout; frames that do not decode report 0x182.
                memory.zero(ac,0x80);memory.store32(ac+0x18,au);memory.store32(ac+0x20,rgb);memory.store32(ac+0x28,16);
                require(call(audio,0x9D3F790C,{ac,0x1001})==0&&memory.load32(ac+0x10)==0x3de0&&call(audio,0x3A20A200,{ac,0x1001})==0);
                require(call(audio,0x5B37EB1D,{ac,0x1001})==0x807f00fd&&memory.load32(ac+8)==0x186);
                memory.store32(ac+0x28,4);require(call(audio,0x3DD7EE1A,{ac,0x1001})==0x807f00ff);
                require(call(audio,0x5B37EB1D,{ac,0x1001})==0&&memory.load32(ac+0x2c)==44100&&memory.load32(ac+0x30)==192);
                memory.zero(au,384);memory.dcache_range(au,384,true,false);
                require(call(audio,0x70A703F8,{ac,0x1001})==0x807f00fd&&memory.load32(ac+8)==0x182&&memory.load32(ac+0x24)==0);
                memory.store32(ac+0x28,15);require(call(audio,0x5B37EB1D,{ac,0x1001})==0&&memory.load32(ac+0x34)==2&&call(audio,0x29681260,{ac})==0);
            }
            require(call(video,0x17099F0A,{v,0})==0&&memory.load32(v+0x0c)==0x18eac8&&call(video,0x17099F0A,{v,0})==0x80628002);
            require(call(video,0x26927D19,{v,0})==0&&memory.load32(v+4)==0x78);
            require(call(video,0x307E6E1C,{v,0})==0&&call(video,0x307E6E1C,{v,0})==0x80628002);
            require(call(video,0x4F160BF4,{v})==0&&call(video,0x4F160BF4,{v})==0x806201fe);
            require(call(video,0x2D31F5B1,{v,0})==0&&memory.load32(v+0x5c)==0x18ea90&&call(video,0x4F160BF4,{v})==0);
            // 32x16 picture: the left half of even luma rows white, the rest black, neutral chroma.
            for(unsigned i=0;i<8;++i){
                const unsigned size=i<4?128:64,from=planes+i*0x100;
                for(unsigned b=0;b<size;++b)memory.store8(from+b,i>=4?128:i==0?235:16);
                memory.store32(nodes+i*16,from);memory.store32(nodes+i*16+4,0x1000+i*0x100);memory.store32(nodes+i*16+8,i<7?nodes+i*16+16:0);memory.store32(nodes+i*16+12,size);
                memory.store32(picture+0x10+4*i,0x1000+i*0x100);
            }
            memory.dcache_range(planes,0x800,true,false);memory.dcache_range(nodes,0x80,true,false);
            require(call(base,0xBEA18F91,{nodes})==0);
            memory.store32(picture,1);memory.store32(picture+4,2);memory.store32(picture+8,0);memory.store32(picture+12,0);
            require(call(base,0x492B5E4B,{32})==0&&call(base,0x91929A21,{rgb,0,0,picture})==0);
            memory.dcache_range(rgb,32*16*4,false,true);
            require(memory.load32(rgb)==0x00ffffff&&memory.load32(rgb+15*4)==0x00ffffff&&memory.load32(rgb+16*4)==0&&memory.load32(rgb+32*4)==0&&memory.load32(rgb+(2*32+3)*4)==0x00ffffff);
            {   // Caller matrices in avcodec+0x3AF0's format: the driver's own gives the same picture, the full-range one white over 235.
                constexpr unsigned matrix=0x089A1F00;
                const auto white_with=[&](std::array<std::uint16_t,11> words){
                    for(unsigned i=0;i<11;++i)memory.store16(matrix+2*i,words[i]);
                    require(call(base,0xAC9E717E,{32,matrix})==0&&call(base,0x91929A21,{rgb,0,0,picture})==0);
                    memory.dcache_range(rgb,32*16*4,false,true);return memory.load32(rgb);
                };
                require(white_with({0x95,0,0xcc,0x95,0x3ce,0x398,0x95,0x102,0,16,1})==0x00ffffff);
                require(white_with({0x80,0,0xb3,0x80,0x3d4,0x3a5,0x80,0xe3,0,0,1})==0x00ebebeb);
                require(call(base,0x492B5E4B,{32})==0);
            }
            require(call(base,0x0530BE4E,{1})==0&&call(base,0x91929A21,{rgb,0,32,picture})==0);
            memory.dcache_range(rgb,32*16*2,false,true);
            require(memory.load16(rgb)==0xffff&&memory.load16(rgb+32)==0);
            // A picture smaller than the SetMemory geometry keeps its own plane layout: mpeg_vsh builds the CSC's
            // picture struct from the published size and the descriptor's plane pointers (an XMB icon is 144x80
            // under a 480x272 configuration).
            {
                constexpr unsigned descriptors=0x089A1800,records=0x089A1900;
                const auto stream=pcm_picture({},PcmPicture::idr,0,0,235,16);
                for(std::size_t i=0;i<stream.size();++i)memory.store8(au+static_cast<unsigned>(i),stream[i]);
                require(call(video,0x17099F0A,{v,0})==0);
                memory.store32(v+0x40,96);memory.store32(v+0x44,96);memory.store32(v+0x48,2);memory.store32(v+0x4c,0);
                // mpeg_vsh's picture modes: 480x272 with 2 or 3, and the 720-wide ones with 3 and the wide flag.
                for(const auto [width,height,third,wide]:{std::array{720u,480u,3u,1u},{720u,576u,3u,1u},{480u,272u,3u,0u},{480u,272u,2u,0u}}){
                    memory.store32(v+0x40,width);memory.store32(v+0x44,height);memory.store32(v+0x48,third);memory.store32(v+0x4c,wide);
                    require(call(video,0x745A7B7A,{v,0})==0);
                }
                memory.store32(v+0x24,au);memory.store32(v+0x28,static_cast<unsigned>(stream.size()));
                memory.store32(v+0x2c,descriptors);memory.store32(v+0x30,records);memory.store32(v+0x34,0);memory.store32(v+0x38,0);memory.store32(v+0x3c,1);
                require(call(video,0xDBA273FA,{v,0})==0);
                unsigned published=memory.load32(info+0x20);
                if(!published){require(call(video,0xA2F0564E,{v,0})==0);published=memory.load32(info+0x20);}
                require(published==1&&memory.load32(info+0x08)==48&&memory.load32(info+0x0c)==48);
                memory.store32(picture,memory.load32(info+0x0c)>>4);memory.store32(picture+4,memory.load32(info+0x08)>>4);
                memory.store32(picture+8,0);memory.store32(picture+12,0);
                for(unsigned i=0;i<8;++i)memory.store32(picture+0x10+4*i,memory.load32(descriptors+4*i));
                require(call(base,0x0530BE4E,{0})==0&&call(base,0x91929A21,{rgb,0,48,picture})==0);
                memory.dcache_range(rgb,48*48*4,false,true);
                for(unsigned y:{0u,1u,17u,46u,47u})for(unsigned x:{0u,15u,16u,31u,32u,47u})require(memory.load32(rgb+(y*48+x)*4)==(x<16?0x00ffffffu:0u));
                require(call(video,0x307E6E1C,{v,0})==0);
            }
            kernel.interrupts_enabled=true;
        }
        {
            // hpremote latch: no remote attached, so no key edges and no samples; Read clears what Peek leaves.
            pspnative::DriverServices drivers(kernel);
            constexpr unsigned latch=0x089A3000;
            for(unsigned i=0;i<4;++i)memory.store32(latch+4*i,0xffffffffu);
            require(call("sceHprm",0x2BCEC83E,{latch})==0&&memory.load32(latch)==0&&memory.load32(latch+12)==0);
            require(call("sceHprm_driver",0xE9B776BE,{latch})==0&&call("sceHprm",0x40D2F9F0,{latch})==0);
        }
        require(call("sceMpeg",0x682A619B,{})==0);
        require(call("sceMpeg",0xD7A29F46,{4})==4*2152);
        require(call("sceMpeg",0x37295ED8,{0x08910000,4,0x08920000,4*2152,0x08804000,123})==0);
        require(memory.load32(0x08910000+20)==0x08920000&&memory.load32(0x08910000+28)==123);
        require(call("sceMpeg",0xB5F6DC87,{0x08910000})==4);
        require(call("sceMpeg",0xD8C5F121,{0x08910100,0x08930000,65536,0x08910000,512,0,0})==0);
        require(memory.load32(0x08910100)==0x08930000);
        require(call("sceMpeg",0x4571CC64,{0x08910104})==0x80610103);
        require(call("sceMpeg",0x4571CC64,{0x08910100})==0);
        require(call("sceMpeg",0xB5F6DC87,{0x08910000})==4);
        require(call("sceMpeg",0x606A4649,{0x08910100})==0);
        require(call("sceMpeg",0x13407F13,{0x08910000})==0);
        require(call("sceMpeg",0x37295ED8,{0x08910000,4,0x08920000,4*2152,0x08804000,123})==0);
        require(call("sceMpeg",0xD8C5F121,{0x08910100,0x08930000,65536,0x08910000,512,0,0})==0);
        require(call("sceMpeg",0x13407F13,{0x08910000})==0);
        require(call("sceMpeg",0xB5F6DC87,{0x08910000})==0x80610103);
        require(call("sceMpeg",0x606A4649,{0x08910100})==0);
        constexpr unsigned core=0x08900000,source=0x08901000,output=0x08902000;
        auto sas_call=[&](unsigned nid,std::initializer_list<unsigned> args){return call("sceSasCore",nid,args);};
        require(sas_call(0x42778A9F,{core,64,32,0,44100})==0);
        require(sas_call(0x42778A9F,{core,64,32,0,44100})==0x80420101);
        require(sas_call(0x68A46B95,{core})==UINT32_MAX);
        require(sas_call(0xA0CF2FA4,{core,0})==0x80420016);
        for(unsigned i=0;i<64;++i)memory.store16(source+2*i,static_cast<std::uint16_t>(int(i)*256-8192));
        require(sas_call(0xE1CD9561,{core,0,source,64,UINT32_MAX})==0);
        require(sas_call(0x019B25EB,{core,0,1,0x40000000,0,0,0})==0);
        require(sas_call(0x9EC3676A,{core,0,1,5,0,0,0})==0x80420013);
        require(sas_call(0x9EC3676A,{core,0,1,0,0,0,0})==0);
        require(sas_call(0x76F01ACA,{core,0})==0);
        require(sas_call(0x76F01ACA,{core,0})==0x80420016);
        require(sas_call(0x787D04D5,{core,1,1})==0);require(sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0xA0CF2FA4,{core,0})==0x80420016);
        require(sas_call(0x68A46B95,{core})==UINT32_MAX-1);
        for(unsigned i=0;i<64;++i)require(memory.load32(output+4*i)==0);
        require(sas_call(0x787D04D5,{core,1,0})==0);require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i){const auto expected=static_cast<std::uint16_t>(i<=32?0:int(i-32)*256-8192);require(memory.load16(output+4*i)==expected&&memory.load16(output+4*i+2)==expected);}
        require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i)require(memory.load16(output+4*i)==static_cast<std::uint16_t>(i<32?int(i+32)*256-8192:0));
        memory.store8(source,12);memory.store8(source+1,1);for(unsigned i=2;i<16;++i)memory.store8(source+i,0x11);
        require(sas_call(0x99944089,{core,0,source,16,0})==0);require(sas_call(0x76F01ACA,{core,0})==0);
        require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i)require(memory.load16(output+4*i)==(i>=33&&i<61?1:0));
        require(sas_call(0x68A46B95,{core})==UINT32_MAX);
        // Both VAG header nibbles span 0..15. The low nibble of the payload comes first.
        for(unsigned control=0;control<256;++control) {
            memory.store8(source,control);memory.store8(source+2,0x08);
            require(sas_call(0x99944089,{core,0,source,16,0})==0);
            require(sas_call(0x76F01ACA,{core,0})==0&&sas_call(0xA3589D81,{core,output})==0);
            require(static_cast<std::int16_t>(memory.load16(output+4*33))==(-32768>>(control&15)));
            if(control==0xE4) {
                require(static_cast<std::int16_t>(memory.load16(output+4*34))==-4000);
                require(static_cast<std::int16_t>(memory.load16(output+4*35))==-7365);
            }
            require(sas_call(0x68A46B95,{core})==UINT32_MAX);
        }
        // PSP sascore/vag measurements, filter 1 at shift 0. The fourth
        // positive sample reaches the rail and feeds the next prediction.
        memory.store8(source,0x10);memory.store8(source+1,0);
        memory.store8(source+2,0x23);memory.store8(source+3,0x33);
        memory.store8(source+4,0x08);
        require(sas_call(0x99944089,{core,0,source,16,0})==0);
        require(sas_call(0x76F01ACA,{core,0})==0&&sas_call(0xA3589D81,{core,output})==0);
        constexpr int measured[]{0,0x3000,0x4d00,0x7830,0x7fff,-2049};
        for(unsigned i=0;i<6;++i)for(unsigned side=0;side<2;++side)
            require(static_cast<std::int16_t>(memory.load16(output+4*(32+i)+2*side))==measured[i]);
        // A terminator has no samples even when looping is enabled.
        memory.store8(source+1,7);
        require(sas_call(0x99944089,{core,0,source,16,1})==0);
        require(sas_call(0x76F01ACA,{core,0})==0&&sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i)require(memory.load32(output+4*i)==0);
        require(sas_call(0x68A46B95,{core})==UINT32_MAX);
        // A loop returns to the marked block, excluding the intro. Without
        // looping, playback continues through the tail past the loop boundary.
        constexpr unsigned markers[]={0,6,3,0};
        for(unsigned block=0;block<4;++block) {
            const auto addr=source+16*block;
            memory.store8(addr,12);memory.store8(addr+1,markers[block]);
            for(unsigned i=2;i<16;++i)memory.store8(addr+i,0x11*(block+1));
        }
        for(unsigned loop=0;loop<2;++loop) {
            require(sas_call(0x99944089,{core,0,source,64,loop})==0);
            require(sas_call(0x76F01ACA,{core,0})==0);
            for(unsigned grain=0;grain<3;++grain) {
                require(sas_call(0xA3589D81,{core,output})==0);
                for(unsigned i=0;i<64;++i) {
                    const int t=int(64*grain+i)-33;
                    int expected=0;
                    if(t>=0&&t<84)expected=1+t/28;
                    if(t>=84&&loop)expected=2+(t/28-3)%2;
                    if(t>=84&&t<112&&!loop)expected=4;
                    require(memory.load16(output+4*i)==expected);
                }
            }
            require(sas_call(0x68A46B95,{core})==UINT32_MAX-loop);
        }
        // Replacing a playing VAG resets its decoder, keeping the two samples
        // already buffered by the resampler. Reassigning it preserves position.
        require(sas_call(0x99944089,{core,0,source+16,48,0})==0);
        require(sas_call(0xA3589D81,{core,output})==0);
        require(memory.load16(output+4*2)==2&&memory.load16(output+4*30)==3);
        require(sas_call(0x99944089,{core,0,source+16,48,0})==0);
        require(sas_call(0xA3589D81,{core,output})==0);
        require(memory.load16(output+4*2)==4&&sas_call(0x68A46B95,{core})==UINT32_MAX);
        // Fractional phase survives grains, pause and pitch changes; loop interpolation wraps.
        for(unsigned i=0;i<128;++i)memory.store16(source+2*i,static_cast<std::uint16_t>(int(i)*257-16000));
        require(sas_call(0xE1CD9561,{core,0,source,128,0})==0);
        require(sas_call(0xAD84D37F,{core,0,6145})==0);
        require(sas_call(0x76F01ACA,{core,0})==0);
        unsigned long long position=0;
        for(unsigned grain=0;grain<5;++grain) {
            const unsigned pitch=grain<2?6145:2049;
            require(sas_call(0xAD84D37F,{core,0,pitch})==0);
            if(grain==2) {
                require(sas_call(0x787D04D5,{core,1,1})==0);require(sas_call(0xA3589D81,{core,output})==0);
                for(unsigned i=0;i<64;++i)require(memory.load32(output+4*i)==0);
                require(sas_call(0x787D04D5,{core,1,0})==0);
            }
            require(sas_call(0xA3589D81,{core,output})==0);
            for(unsigned i=0;i<64;++i) {
                int expected=0;
                if(grain||i>=32) {
                    const unsigned index=(position/4096)%128,frac=position%4096;
                    const int a=int(index)*257-16000,b=int((index+1)%128)*257-16000;
                    expected=a+static_cast<int>((std::int64_t(b-a)*frac+4095)>>12);if(!grain&&i==32)expected=0;
                    position+=pitch;
                }
                require(static_cast<std::int16_t>(memory.load16(output+4*i))==expected);
            }
        }
        require(sas_call(0x68A46B95,{core})==UINT32_MAX-1);
        require(sas_call(0xA0CF2FA4,{core,0})==0);
        require(sas_call(0xA0CF2FA4,{core,0})==0x80420016);
        // Maximum-rate VAG startup spans grains, and a repeating block remains live.
        memory.store8(source,12);memory.store8(source+1,3);for(unsigned i=2;i<16;++i)memory.store8(source+i,0x11);
        require(sas_call(0x99944089,{core,0,source,16,1})==0);
        require(sas_call(0xAD84D37F,{core,0,16384})==0);require(sas_call(0x76F01ACA,{core,0})==0);
        for(unsigned grain=0;grain<3;++grain) {
            require(sas_call(0xA3589D81,{core,output})==0);
            for(unsigned i=0;i<64;++i)require(memory.load16(output+4*i)==(grain*64+i<129?0:1));
        }
        require(sas_call(0xAD84D37F,{core,0,0})==0);
        require(sas_call(0xAD84D37F,{core,0,16385})==0x80420012);
        require(sas_call(0xAD84D37F,{core,32,4096})==0x80420010);
        require(sas_call(0xA0CF2FA4,{core,0})==0);require(sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x68A46B95,{core})==UINT32_MAX);
        // Mixing from an overlapping mono buffer must read all of the
        // source before publishing interleaved stereo over it.
        for(unsigned i=0;i<32;++i)memory.store16(output+2*i,static_cast<std::uint16_t>(i*2+1));
        require(sas_call(0xAD84D37F,{core,0,4096})==0);
        require(sas_call(0xE1CD9561,{core,0,output,32,UINT32_MAX})==0);
        require(sas_call(0x019B25EB,{core,0,1,0x20000000})==0);
        require(sas_call(0x76F01ACA,{core,0})==0);
        const auto began=kernel.now();
        require(sas_call(0xA3589D81,{core,output})==0);
        require(kernel.now()-began>=171);
        for(unsigned i=0;i<32;++i){
            const unsigned expected=i==0?0:i==1?2:i*2+1;
            require(memory.load16(output+4*(32+i))==expected);
            require(memory.load16(output+4*(32+i)+2)==expected);
        }
        require(sas_call(0xE1CD9561,{core,1,source,64,0})==0);
        require(sas_call(0x019B25EB,{core,1,9,0x01000000,0,0,0x10000000})==0);
        require(sas_call(0x9EC3676A,{core,1,9,2,0,0,3})==0);
        require(sas_call(0x76F01ACA,{core,1})==0&&sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,1})==0x20000000);
        require(sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,1})==0x3cc00000);
        require(sas_call(0xA0CF2FA4,{core,1})==0&&sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,1})==0xfa0123);
        require(sas_call(0x019B25EB,{core,1,1,0})==0&&sas_call(0x9EC3676A,{core,1,1,4})==0);
        require(sas_call(0x76F01ACA,{core,1})==0&&sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,1})==32*0x4000);
        require(sas_call(0xE1CD9561,{core,2,source,65537,0})==0x8042001a);
        require(sas_call(0xE1CD9561,{core,2,source,64,0})==0);
        require(sas_call(0xCBCD4F79,{core,2,0,0x2000})==0x80420013);
        // Attack code 24 encodes 7 * 2^20. Only 32 steps in the first grain.
        require(sas_call(0xCBCD4F79,{core,2,0x1800,0x401e})==0);
        require(sas_call(0x76F01ACA,{core,2})==0&&sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,2})==0x0e000000);
        require(sas_call(0xA0CF2FA4,{core,2})==0&&sas_call(0xA3589D81,{core,output})==0);
        require((sas_call(0x68A46B95,{core})&4)!=0);
        // Decay crosses sustain, then sustain naturally exhausts a looping source.
        require(sas_call(0x9EC3676A,{core,2,15,0,1,1,1})==0);
        require(sas_call(0x019B25EB,{core,2,15,0x40000000,0x10000000,0x10000000,1})==0);
        require(sas_call(0x5F9529F6,{core,2,0x38000000})==0);
        require(sas_call(0x76F01ACA,{core,2})==0&&sas_call(0xA3589D81,{core,output})==0);
        require((sas_call(0x68A46B95,{core})&4)!=0);
        // SAS hardware envelope readings after the 32-sample key-on phase.
        require(sas_call(0x9EC3676A,{core,2,1,4})==0);
        require(sas_call(0x019B25EB,{core,2,1,0x100000})==0);
        require(sas_call(0x76F01ACA,{core,2})==0&&sas_call(0xA3589D81,{core,output})==0);
        require(sas_call(0x74AE582A,{core,2})==0x00877c84);
        require(sas_call(0xD5A229C9,{core,0xffffffff,0})==0x80420023);
        require(sas_call(0xD5A229C9,{core,0,4097})==0x80420023);
        require(sas_call(0xD5A229C9,{core,4096,4096})==0);
        // PSP reverb/upsample: the return exists only on even frames.
        pspnative::SasReverb dsp;
        std::array<int,128> send{},wet{};
        send.fill(8000);
        dsp.process(-1,0,0,{4096,2048},send.data(),wet.data(),64);
        require(wet[0]==8000&&wet[127]==4000);
        for(int type=0;type<=8;++type){
            bool heard=false;
            for(unsigned n=0;n<320;++n){
                wet.fill(0);dsp.process(type,8,64,{4096,4096},send.data(),wet.data(),64);
                for(unsigned i=0;i<128;i+=4){
                    heard|=wet[i]!=0||wet[i+1]!=0;
                    require(!wet[i+2]&&!wet[i+3]);
                }
            }
            require(heard);
        }
        std::cout<<"HLE module lifecycle, MPEG buffers, SAS PCM/VAG pitch/loops/pause and validation passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
