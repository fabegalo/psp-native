#include "aot_module.hpp"
#include "psp_devices.hpp"
#include "aot_abi.h"
#include "psprecomp/common.hpp"
#include "psprecomp/program_analysis.hpp"
#include "psprecomp/sha256.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <iostream>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
#else
#include <dlfcn.h>
#endif

namespace pspnative {
using psprecomp::Error;
namespace {
// Stream every byte on every mapping, including reloads after ExitGame. A large
// DLL must not require a same-sized temporary allocation in the console process.
std::string artifact_digest(const std::filesystem::path& path){
#ifdef _WIN32
    std::ifstream input(path,std::ios::binary);
    if(!input)throw Error("Cannot open AOT artifact");
    struct Hash {
        BCRYPT_HASH_HANDLE handle=nullptr;
        ~Hash(){if(handle)BCryptDestroyHash(handle);}
    } hash;
    if(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&hash.handle,nullptr,0,nullptr,0,0)<0)
        throw Error("Cannot initialize AOT artifact SHA-256");
    std::vector<unsigned char> block(256*1024);
    do{
        input.read(reinterpret_cast<char*>(block.data()),block.size());
        if(input.bad()||(input.fail()&&!input.eof()))throw Error("Cannot read AOT artifact");
        const auto count=static_cast<ULONG>(input.gcount());
        if(count&&BCryptHashData(hash.handle,block.data(),count,0)<0)
            throw Error("Cannot hash AOT artifact");
    }while(!input.eof());
    std::array<unsigned char,32> bytes{};
    if(BCryptFinishHash(hash.handle,bytes.data(),static_cast<ULONG>(bytes.size()),0)<0)
        throw Error("Cannot finish AOT artifact SHA-256");
    std::string result;
    result.reserve(64);
    for(const auto byte:bytes){result+="0123456789abcdef"[byte>>4];result+="0123456789abcdef"[byte&15];}
    return result;
#else
    return psprecomp::sha256_file(path);
#endif
}
void close_native(void* handle){
#ifdef _WIN32
    FreeLibrary(static_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}
PspAotQuery open_native(const std::filesystem::path& path,void*& handle){
#ifdef _WIN32
    auto dll=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    handle=dll;
    return dll?reinterpret_cast<PspAotQuery>(GetProcAddress(dll,"psp_aot_query")):nullptr;
#else
    handle=dlopen(path.c_str(),RTLD_NOW|RTLD_LOCAL);
    return handle?reinterpret_cast<PspAotQuery>(dlsym(handle,"psp_aot_query")):nullptr;
#endif
}
std::set<std::string> weak_libraries(const psprecomp::GuestMemory& memory,const psprecomp::PspModuleInfo& info){
    std::set<std::string> weak;
    for(auto entry=info.stub_top;entry<info.stub_end;entry+=std::max(memory.load8(entry+8)*4u,20u))
        if(memory.load16(entry+6)&8)weak.insert(memory.read_c_string(memory.load32(entry),256));
    return weak;
}
}

unsigned AotModules::load(const AotArtifact& a,bool main){
    if(!a.library.is_absolute()||a.library_hash.size()!=64||a.source_hash.size()!=64||
       artifact_digest(a.library)!=a.library_hash||artifact_digest(a.image)!=a.source_hash)
        throw Error("AOT artifact verification failed");
    const auto elf=psprecomp::Elf32Image::from_file(a.image);
    if(!elf.is_psp_prx()||(a.base&255))throw Error("Invalid PRX mapping");
    unsigned size=0;
    for(const auto& s:elf.segments())if(s.type==1&&s.memory_size){
        if(s.vaddr>kernel.memory.size()||s.memory_size>kernel.memory.size()-s.vaddr||
           (s.alignment>1&&a.base%s.alignment))throw Error("Invalid PRX segment");
        size=std::max(size,s.vaddr+s.memory_size);
    }
    size=(size+255)&~255u;
    const auto part=kernel.partition(kernel.partition_at(a.base));
    const bool user=part.id==2&&!main;
    if(!size||!part.size)throw Error("Unavailable PRX range");
    if(main){
        if(part.id!=2||!images.empty())throw Error("A main module is the first user image");
        for(const auto& s:elf.segments())if(s.type==1&&s.memory_size)
            for(const auto& [start,bytes]:kernel.free_)if(a.base+s.vaddr<start+bytes&&start<a.base+s.vaddr+s.memory_size)
                throw Error("Main module segment is not reserved by the kernel");
        // The module block is allocated in 256-byte units; the kernel reserved the exact segments.
        kernel.reserve(a.base,size);
    }else if(user){
        auto free=kernel.free_.upper_bound(a.base);
        if(free==kernel.free_.begin()||std::uint64_t(a.base)+size>std::uint64_t(std::prev(free)->first)+std::prev(free)->second){
            // Name the free user blocks so an offline base can be chosen from the guest's real layout.
            std::string blocks;
            for(const auto& [start,bytes]:kernel.free_)if(bytes>=size)blocks+=" "+psprecomp::hex32(start)+"+"+psprecomp::hex32(bytes);
            throw Error("PRX "+a.image.filename().string()+" "+psprecomp::hex32(a.base)+"+"+psprecomp::hex32(size)+" overlaps a resident allocation; free:"+blocks);
        }
    }else{
        if(a.base+size>part.base+part.size)throw Error("PRX crosses partition");
        for(auto [uid,range]:kernel.prx_blocks_)if(a.base<range.first+range.second&&range.first<a.base+size){
            // As above, name the free blocks of this partition.
            std::map<unsigned,unsigned> used;for(const auto& [other,block]:kernel.prx_blocks_)used.insert(block);
            std::string blocks;unsigned at=part.base;const unsigned top=at+part.size;
            used.emplace(top,0);
            for(const auto& [start,bytes]:used){
                if(start<at||start>top)continue;
                if(start-at>=size)blocks+=" "+psprecomp::hex32(at)+"+"+psprecomp::hex32(start-at);
                at=start+bytes;
            }
            throw Error("PRX "+psprecomp::hex32(a.base)+"+"+psprecomp::hex32(size)+" overlaps firmware allocation "+
                        psprecomp::hex32(range.first)+"+"+psprecomp::hex32(range.second)+"; free:"+blocks);
        }
    }
    const auto id=kernel.new_uid();
    if(!id||id>=0x80000000||images.contains(id))throw Error("PRX generation exhausted");
    auto& image=images[id];
    image.base=a.base;image.size=size;image.main=main;
    bool attached=false,reserved=false;
    try{
        const auto query=open_native(a.library,image.native);
        const auto* api=query?query(PSP_NATIVE_AOT_ABI):nullptr;
        if(!api||api->size!=sizeof(*api)||api->abi!=PSP_NATIVE_AOT_ABI||api->load_base!=a.base||
           std::memcmp(api->source_sha256,a.source_hash.c_str(),65)||
           std::memcmp(api->core_id,PSP_NATIVE_CORE_ID,65))throw Error("Incompatible AOT module");
        if(user)kernel.reserve(a.base,size);
        reserved=true;
        image.block=kernel.new_uid();
        kernel.prx_blocks_[image.block]={a.base,size};
        auto& memory=kernel.memory;
        memory.dcache_range(a.base,size,false,true);
        memory.zero(a.base,size);
        const auto relocation=elf.load_and_relocate(memory,a.base);
        if(relocation.invalid||relocation.unsupported)throw Error("Unsupported PRX relocation");
        const auto info=elf.find_module_info(memory,a.base);
        if(!info)throw Error("Missing PRX module information");
        // An entry of 0xffffffff marks a library without module_start (for example mpeg_vsh.prx).
        image.entry=elf.entry()==0xffffffffu?0:elf.runtime_entry(a.base);
        image.name=info->name;
        image.gp=info->gp;
        // A LoadExec game's kernel exists before its main module is mapped: the boot thread takes this gp,
        // as the loader sets it from the relocated module information.
        if(main)kernel.gp_=info->gp;
        image.attributes=info->attributes;
        image.version=static_cast<unsigned short>(info->minor_version|info->major_version<<8);
        for(const auto& s:elf.segments())if(s.type==1&&s.memory_size&&image.segments.size()<4)
            image.segments.emplace_back(a.base+s.vaddr,s.memory_size);
        image.exports=prx_functions(memory,*info);
        image.imports=elf.scan_imports(memory,*info);
        image.variables=prx_functions(memory,*info,true);
        for(const auto& v:image.variables)if(v.address-a.base>=size)throw Error("External PRX variable");
        const auto operands=elf.variable_operands(memory,*info,a.base);
        image.weak=weak_libraries(memory,*info);
        for(const auto& ref:operands){
            auto symbol=std::find_if(image.imported.begin(),image.imported.end(),[&](const auto& v){return v.library==ref.library&&v.nid==ref.nid;});
            if(symbol==image.imported.end())symbol=image.imported.insert(symbol,{ref.library,ref.nid,{},0});
            symbol->sites.push_back({ref.site,ref.kind,ref.kind==2?memory.load32(ref.site):memory.load16(ref.site)});
        }
        bind_variables(image);
        for(const auto& v:image.imported)if(!v.provider&&!image.weak.contains(v.library))
            throw Error("Unresolved PRX variable "+v.library+" "+psprecomp::hex32(v.nid));
        for(const auto& f:image.exports)if(f.address-a.base>=size)throw Error("External PRX export");
        for(const auto& i:image.imports)if(i.stub_address-a.base>=size)throw Error("External PRX stub");
        memory.dcache_range(a.base,size,true,true);
        const auto program=psprecomp::analyze_program(elf,memory,a.base);
        image.guards.reserve(program.executable_ranges.size());
        // A firmware text segment ends in constant data that starts with the module information. The hardware does not
        // protect it and the browser fills tables there, so the guard ends at the last code before it.
        const bool code_first=!main&&std::ranges::all_of(image.imports,[&](const auto& i){return i.stub_address<info->address;})&&
            std::ranges::all_of(image.exports,[&](const auto& f){return f.address<info->address;});
        for(auto r:program.executable_ranges){
            if(r.start<a.base||r.end<=r.start||r.end-a.base>size)throw Error("Invalid PRX executable range");
            if(code_first&&info->address>r.start&&info->address<r.end)r.end=info->address;
            memory.protect_executable(r.start,r.end-r.start);
            image.guards.emplace_back(r.start,r.end-r.start);
        }
        kernel.machine.attach_module(a.base,size,api->install);
        attached=true;
        if(image.entry&&!kernel.machine.has_function(image.entry))throw Error("Missing AOT entry");
        for(auto& [other,waiting]:images)if(other!=id)bind_variables(waiting);
        return id;
    }catch(...){
        release_variables(id);
        if(attached)kernel.machine.detach_module(a.base,size);
        for(auto [address,length]:image.guards)kernel.memory.unprotect_executable(address,length);
        if(reserved){kernel.prx_blocks_.erase(image.block);kernel.memory.dcache_range(a.base,size,false,true);if(user)kernel.release(a.base,size);}
        if(image.native)close_native(image.native);
        images.erase(id);
        throw;
    }
}
void AotModules::bind_variables(Image& image){
    for(auto& v:image.imported){
        if(v.provider)continue;
        unsigned target=0;
        for(const auto& [provider,other]:images)for(const auto& e:other.variables){
            if(e.library.empty()||e.library!=v.library||e.nid!=v.nid)continue;
            if(target)throw Error("Ambiguous PRX variable "+v.library);
            v.provider=provider;target=e.address;
        }
        if(target)write_variable(image,v,target);
    }
}
void AotModules::release_variables(unsigned provider){
    for(auto& [id,image]:images)for(auto& v:image.imported)if(id!=provider&&v.provider==provider){
        v.provider=0;write_variable(image,v,{});
    }
}
// Adds the variable's address to the original operands, or restores them without one.
void AotModules::write_variable(const Image& image,const Variable& v,std::optional<unsigned> target){
    auto& memory=kernel.memory;
    // Signed LO16 offsets can carry into the matching LUI. Reject
    // ambiguous split addends instead of guessing a pairing.
    std::optional<unsigned> high;
    for(const auto& s:v.sites)if(target&&s.kind==6){
        const auto part=(*target+static_cast<std::int16_t>(s.original)+0x8000u)>>16;
        if(high&&*high!=part)throw Error("Ambiguous PRX variable carry");
        high=part;
    }
    if(target&&!high&&std::any_of(v.sites.begin(),v.sites.end(),[](const auto& s){return s.kind!=2;}))throw Error("Unpaired PRX HI16 variable");
    for(auto [address,length]:image.guards)memory.unprotect_executable(address,length);
    for(const auto& s:v.sites){
        const auto value=s.original+(target?s.kind==5?*high:*target:0);
        if(s.kind==2)memory.store32(s.address,value);
        else memory.store16(s.address,static_cast<std::uint16_t>(value));
        memory.dcache_range(s.address&~63u,64,true,true);
    }
    for(auto [address,length]:image.guards)memory.protect_executable(address,length);
}
unsigned AotModules::entry(unsigned id) const{return images.at(id).entry;}
unsigned AotModules::code_address(unsigned id) const{
    const auto& image=images.at(id);
    if(image.entry)return image.entry;
    const auto fn=std::find_if(image.exports.begin(),image.exports.end(),[](const auto& f){return !f.library.empty();});
    if(fn==image.exports.end())throw Error("PRX has no translated code address");
    return fn->address;
}
std::vector<FirmwareExport> firmware_exports(const psprecomp::Elf32Image& elf){
    const auto& bytes=elf.bytes();
    const auto& segments=elf.segments();
    if(!elf.is_psp_prx()||segments.empty()||segments[0].type!=1)throw Error("Expected an original PRX");
    // Map module-relative offsets of every loadable segment's file bytes.
    auto locate=[&](unsigned offset,unsigned length)->const std::uint8_t*{
        for(const auto& s:segments){
            if(s.type!=1||offset<s.vaddr||offset-s.vaddr>s.file_size||length>s.file_size-(offset-s.vaddr))continue;
            const auto at=std::uint64_t(s.offset)+(offset-s.vaddr);
            if(at+length>bytes.size())break;
            return bytes.data()+at;
        }
        throw Error("PRX export table outside file data");
    };
    auto word=[&](unsigned offset){
        const auto* p=locate(offset,4);
        return unsigned(p[0])|(unsigned(p[1])<<8)|(unsigned(p[2])<<16)|(unsigned(p[3])<<24);
    };
    auto text=[&](unsigned offset)->std::string{
        if(!offset)return {};
        std::string value;
        for(unsigned i=0;i<64;++i){const auto c=*locate(offset+i,1);if(!c)return value;value.push_back(char(c));}
        throw Error("Unterminated PRX library name");
    };
    // Interprets at most lui, ori/addiu, then jr ra plus its delay slot, on $v0/$v1.
    auto constant_return=[&](unsigned offset)->std::optional<unsigned>{
        std::optional<unsigned> regs[2];
        bool returning=false;
        for(unsigned i=0;i<4;++i){
            unsigned w;
            try{w=word(offset+4*i);}catch(const Error&){return {};}
            const unsigned op=w>>26,rs=(w>>21)&31,rt=(w>>16)&31,rd=(w>>11)&31,imm=w&0xffff;
            auto value=[&](unsigned r)->std::optional<unsigned>{return r==0?std::optional<unsigned>(0):r==2||r==3?regs[r-2]:std::nullopt;};
            if(w==0x03e00008&&!returning){returning=true;continue;}
            if(w==0){}
            else if(op==0x0f&&(rt==2||rt==3))regs[rt-2]=imm<<16;
            else if((op==0x0d||op==0x09)&&(rt==2||rt==3)){
                const auto base=value(rs);if(!base)return {};
                regs[rt-2]=op==0x0d?(*base|imm):*base+unsigned(std::int32_t(std::int16_t(imm)));
            }
            else if(op==0&&(w&0x3f)==0x21&&(rd==2||rd==3)){
                const auto a=value(rs),b=value(rt);if(!a||!b)return {};
                regs[rd-2]=*a+*b;
            }
            else return {};
            if(returning)return regs[0];
        }
        return {};
    };
    const auto& first=segments[0];
    const auto info=(first.paddr&0x7fffffffu)-first.offset+first.vaddr;
    const auto begin=word(info+36),end=word(info+40);
    if(end<begin||end-begin>0x10000)throw Error("Invalid PRX export range");
    std::vector<FirmwareExport> out;
    for(unsigned entry=begin;entry<end;){
        const auto library=text(word(entry));
        const auto size=*locate(entry+8,1)*4u;
        const auto variables=*locate(entry+9,1);
        const auto functions=unsigned(word(entry+8)>>16);
        const auto table=word(entry+12);
        if(size<16)throw Error("Invalid PRX export entry");
        const auto count=functions+variables;
        for(unsigned i=0;i<count;++i){
            const auto offset=word(table+4*(count+i));
            out.push_back({library,word(table+4*i),offset,i>=functions,{}});
            if(i<functions)out.back().constant=constant_return(offset);
        }
        entry+=size;
    }
    return out;
}
FirmwareBindings bind_firmware_aliases(Kernel& kernel,const std::filesystem::path& flash,std::string_view model_suffix){
    FirmwareBindings bound;
    std::error_code error;
    for(const auto& entry:std::filesystem::directory_iterator(flash/"kd",error)){
        const auto name=entry.path().filename().string();
        if(entry.path().extension()!=".prx")continue;
        // Model variants end in _NNg; only the selected profile's variant applies.
        const auto stem=entry.path().stem().string();
        if(stem.size()>4&&stem[stem.size()-4]=='_'&&stem.back()=='g'&&
           std::isdigit(static_cast<unsigned char>(stem[stem.size()-3]))&&
           stem.compare(stem.size()-4,4,model_suffix)!=0)continue;
        std::optional<psprecomp::Elf32Image> image;
        try{image.emplace(psprecomp::Elf32Image::from_file(entry.path()));}catch(const Error&){continue;}
        if(!image->is_psp_prx())continue;
        std::vector<FirmwareExport> exports;
        try{exports=firmware_exports(*image);}catch(const Error&){continue;}
        std::map<unsigned,std::vector<const FirmwareExport*>> by_offset;
        for(const auto& e:exports)if(!e.variable&&!e.library.empty())by_offset[e.offset].push_back(&e);
        for(const auto& [offset,names]:by_offset)for(const auto* source:names){
            if(!kernel.machine.has_hle(source->library,source->nid))continue;
            for(const auto* target:names)
                if(target!=source&&kernel.alias(target->library,target->nid,source->library,source->nid))++bound.aliases;
        }
        for(const auto& e:exports){
            if(e.variable||e.library.empty()||!e.constant||kernel.machine.has_hle(e.library,e.nid))continue;
            const auto value=*e.constant;
            kernel.bind(e.library,e.nid,e.library+"_"+psprecomp::hex32(e.nid).substr(2)+"_constant",[&kernel,value]{kernel.result(value);});
            ++bound.constants;
        }
    }
    if(error)throw Error("Cannot list firmware kernel modules");
    return bound;
}
namespace {
constexpr auto boundary="Pending firmware module request";
}
namespace {
unsigned image_size(const std::filesystem::path& path){
    unsigned size=0;
    const auto elf=psprecomp::Elf32Image::from_file(path);
    for(const auto& s:elf.segments())if(s.type==1)size=std::max(size,s.vaddr+s.memory_size);
    return size;
}
}
bool AotModules::out_of_memory(const std::string& path,unsigned requested) const{
    const auto it=firmware.find(path);
    if(it==firmware.end()||requested!=2)return false;
    const auto size=(image_size(it->second.image)+255)&~255u;
    return std::none_of(kernel.free_.begin(),kernel.free_.end(),[&](const auto& block){return block.second>=size;});
}
const AotArtifact* AotModules::prepared(const std::string& path,unsigned requested) const{
    const AotArtifact* first=nullptr;
    const auto [begin,end]=firmware.equal_range(path);
    for(auto it=begin;it!=end;++it){
        const auto& a=it->second;
        if(requested&&kernel.partition_at(a.base)!=kernel.partition(requested).id)continue;
        if(!first)first=&a;
        const auto size=image_size(a.image);
        bool available;
        if(kernel.partition_at(a.base)==2){
            const auto block=kernel.free_.upper_bound(a.base);
            available=block!=kernel.free_.begin()&&std::uint64_t(a.base)+size<=std::uint64_t(std::prev(block)->first)+std::prev(block)->second;
        }else available=std::none_of(kernel.prx_blocks_.begin(),kernel.prx_blocks_.end(),[&](const auto& block){
            return a.base<block.second.first+block.second.second&&block.second.first<a.base+size;
        });
        if(available)return &a;
    }
    return first;
}
void AotModules::bind_firmware(UtilityModules& services,DeviceServices& devices,std::multimap<std::string,AotArtifact> files,
                               std::function<std::string(std::string_view)> disc_digest,
                               std::function<void()> savedata_probe){
    firmware=std::move(files);
    kernel.bind("semaphore",0x4C537C72,"sceUtilsBufferCopyWithRange",[this,&devices,savedata_probe]{
        // Resolve against the live generation, never a cached guest address.
        const auto pc=kernel.memory.canonical(kernel.machine.cpu().pc);
        for(const auto& [id,image]:images){
            if(!image.savedata_crypto||pc-image.base>=image.size)continue;
            for(const auto& imp:image.imports)
                if(imp.stub_address==pc&&imp.library=="semaphore"&&imp.nid==0x4C537C72){
                    const auto cmd=kernel.arg(4);
                    if(savedata_probe&&(cmd==4||cmd==5||cmd==7||cmd==8))savedata_probe();
                    else devices.savedata_kirk();
                    return;
                }
        }
        // chkreg+0x20C verifies the IdStorage certificate (key 0x100, 0xB8 bytes from +0x38) with KIRK 0x12,
        // whose verification key is built into the KIRK; psp-native carries none, so the call stops.
        if(kernel.arg(4)==0x12)kernel.machine.stop("KIRK 0x12 certificate verification needs the KIRK's built-in key material");
        // memab+0x2B34 asks for the same random scalar as the savedata library.
        else if(kernel.arg(4)==0x0e)devices.savedata_kirk();
        else kernel.machine.stop("KIRK caller outside savedata firmware, command "+psprecomp::hex32(kernel.arg(4)));
    });
    kernel.bind("ModuleMgrForKernel",0xD86DD11B,"sceKernelSearchModuleByName",[this]{
        const auto name=kernel.memory.read_c_string(kernel.arg(0),32);
        for(const auto& [uid,image]:images)if(image.name==name){kernel.result(uid);return;}
        kernel.result(0x8002012e); // Search returns a UID or UNKNOWN_MODULE.
    });
    // modulemgr+0x4628: the gp of the module that holds an address.
    kernel.bind("ModuleMgrForUser",0xD2FBC957,"sceKernelGetModuleGPByAddress",[this]{
        const auto address=kernel.arg(0),out=kernel.arg(1);
        if(!out||!kernel.memory.contains(out,4)){kernel.result(0x800200d3);return;}
        for(const auto& [uid,image]:images)if(address-image.base<image.size){
            kernel.memory.store32(out,image.gp);kernel.result(0);return;
        }
        kernel.result(0x8002012e);
    });
    // modulemgr+0x4270. The text, data and bss sizes come from the encrypted container's header, which a
    // decrypted module no longer has, so they read as 0.
    kernel.bind("ModuleMgrForKernel",0x22BDBEFF,"sceKernelQueryModuleInfo",[this]{
        if(kernel.in_interrupt()){kernel.result(0x80020064);return;}
        auto& memory=kernel.memory;const auto out=kernel.arg(1);
        if(!out||!memory.contains(out,96)){kernel.result(0x800200d3);return;}
        const auto size=memory.load32(out);
        if(size!=96&&size!=64){kernel.result(0x800201bc);return;}
        const auto it=images.find(kernel.arg(0));
        if(it==images.end()){kernel.result(0x8002012e);return;}
        const auto& image=it->second;
        memory.store8(out+4,static_cast<std::uint8_t>(image.segments.size()));
        for(unsigned i=0;i<4;++i){
            const auto segment=i<image.segments.size()?image.segments[i]:std::pair<unsigned,unsigned>{};
            memory.store32(out+8+4*i,segment.first);memory.store32(out+24+4*i,segment.second);
        }
        memory.store32(out+40,image.entry);memory.store32(out+44,image.gp);memory.store32(out+48,image.base);
        for(const auto field:{52u,56u,60u})memory.store32(out+field,0);
        if(size==96){
            memory.store16(out+64,image.attributes&0x1fff);memory.store16(out+66,image.version);
            for(unsigned i=0;i<28;++i)memory.store8(out+68+i,i<image.name.size()&&i<27?static_cast<std::uint8_t>(image.name[i]):0);
        }
        kernel.result(0);
    });
    kernel.bind("ModuleMgrForKernel",0x939E4270,"sceKernelLoadModule",[this]{
        const auto path=kernel.memory.read_c_string(kernel.arg(0),1024);
        const auto option=kernel.arg(2);
        const auto* found=prepared(path,option&&kernel.memory.contains(option,20)?kernel.memory.load32(option+4):0);
        if(kernel.memory.contains(option,20)&&out_of_memory(path,kernel.memory.load32(option+4))){kernel.result(0x80020190);return;}
        if(!found){
            // Name the requested partition and placement so an offline base can be chosen.
            std::string request=" (";
            if(kernel.memory.contains(option,20))
                request+="partition "+std::to_string(kernel.memory.load32(option+4))+", "+(kernel.memory.load8(option+16)?"high":"low")+" placement; ";
            request+="free user blocks:";
            for(const auto& [start,bytes]:kernel.free_)request+=" "+psprecomp::hex32(start)+"+"+psprecomp::hex32(bytes);
            request+=")";
            throw Error("No verified offline PRX for "+path+request);
        }
        const auto& artifact=*found;
        const auto part=kernel.partition_at(artifact.base);
        // Partition 0 is the default: 1 for a kernel driver, 2 for a user module.
        auto mpid=[&](unsigned at){const auto id=kernel.memory.load32(option+at);return id==0||kernel.partition(id).id==part;};
        if(kernel.arg(1)||!kernel.memory.contains(option,20)||kernel.memory.load32(option)!=20||
           !mpid(4)||!mpid(8)||
           kernel.memory.load8(option+16)!=0||kernel.memory.load8(option+17)!=1)
            throw Error("Unsupported firmware load options for "+path+(option&&kernel.memory.contains(option,20)?
                " option="+psprecomp::hex32(kernel.memory.load32(option))+","+psprecomp::hex32(kernel.memory.load32(option+4))+","+
                psprecomp::hex32(kernel.memory.load32(option+8))+","+psprecomp::hex32(kernel.memory.load32(option+12))+","+
                psprecomp::hex32(kernel.memory.load32(option+16)):" option=none"));
        if(part==5&&!kernel.volatile_locked)throw Error("Volatile PRX without memory lock");
        pending=[this,artifact,path]{
            const auto id=load(artifact);
            try{link();}catch(...){retire(id);throw;}
            auto& image=images.at(id);
            image.savedata_crypto=path=="flash0:/kd/chnnlsv.prx"&&image.name=="sceChnnlsv";
            std::cout<<"Loaded PRX "<<images.at(id).name<<" base="<<psprecomp::hex32(artifact.base)<<'\n';
            return id;
        };
        kernel.machine.stop(boundary);
    });
    // modulemgr+0x2FC8: only VSH-level threads (level 4) may load VSH plugins.
    kernel.bind("ModuleMgrForKernel",0xD5DDAB1F,"sceKernelLoadModuleVSH",[this]{
        if(kernel.in_interrupt()){kernel.result(0x80020064);return;}
        if(kernel.user_level()!=4){kernel.result(0x80020149);return;}
        const auto path=kernel.memory.read_c_string(kernel.arg(0),1024);
        if(path=="flash0:/vsh/module/skype_plugin.prx") {
            // Skype's engine, skype_skyhost.prx, decrypts its own code as it runs, so it has no offline preparation.
            // The plugins wait forever without it and HOME does not close them; refused here, the XMB stays in its menu.
            std::cout<<"Refused PRX "<<path<<": Skype's engine rewrites its own code\n";
            kernel.result(0x80020148);return;  // unsupported PRX type
        }
        const auto option=kernel.arg(2);
        const bool options=option&&kernel.memory.contains(option,20);
        const auto* found=prepared(path,options?kernel.memory.load32(option+4):0);
        if(kernel.memory.contains(option,20)&&out_of_memory(path,kernel.memory.load32(option+4))){kernel.result(0x80020190);return;}
        if(!found){
            // Name the requested placement and the free user blocks so an offline base can be chosen.
            std::string blocks;
            for(const auto& [start,bytes]:kernel.free_)blocks+=" "+psprecomp::hex32(start)+"+"+psprecomp::hex32(bytes);
            throw Error("No verified offline PRX for "+path+" ("+(options&&kernel.memory.load8(option+16)?"high":"low")+" placement in partition "+
                        std::to_string(options?kernel.memory.load32(option+4):0)+"; free:"+blocks+")");
        }
        const auto& artifact=*found;
        const auto part=kernel.partition_at(artifact.base);
        // Partition ids may be 0 (the default: partition 2 for a user module, 1 for a kernel driver). The low/high
        // position is the allocator's placement; an AOT image always occupies its prepared base. The word at +12 has no
        // meaning: vshmain+0xC010 leaves its stack's contents there when it loads the flash formatter.
        auto mpid=[&](unsigned at){const auto id=kernel.memory.load32(option+at);return id==0||kernel.partition(id).id==part;};
        if(kernel.arg(1)||(option&&(!kernel.memory.contains(option,20)||kernel.memory.load32(option)!=20||
           !mpid(4)||!mpid(8)||
           kernel.memory.load8(option+16)>1||kernel.memory.load8(option+17)!=1)))
            throw Error("Unsupported VSH load options for "+path+(option&&kernel.memory.contains(option,20)?
                " option="+psprecomp::hex32(kernel.memory.load32(option))+","+psprecomp::hex32(kernel.memory.load32(option+4))+","+
                psprecomp::hex32(kernel.memory.load32(option+8))+","+psprecomp::hex32(kernel.memory.load32(option+12))+","+
                psprecomp::hex32(kernel.memory.load32(option+16)):std::string()));
        if(part==5&&!kernel.volatile_locked)throw Error("Volatile PRX without memory lock");
        pending=[this,artifact]{
            const auto id=load(artifact);
            try{link();}catch(...){retire(id);throw;}
            std::cout<<"Loaded PRX "<<images.at(id).name<<" base="<<psprecomp::hex32(artifact.base)<<'\n';
            return id;
        };
        kernel.machine.stop(boundary);
    });
    auto unload_module=[this]{
        const auto id=kernel.arg(0);
        if(!images.contains(id)){kernel.result(0x8002012e);return;}
        pending=[this,id]{unload(id);return id;};
        kernel.machine.stop(boundary);
    };
    kernel.bind("ModuleMgrForKernel",0x387E3CA9,"sceKernelUnloadModule",unload_module);
    auto transition=[this](bool starting){
        const auto id=kernel.arg(0),status=kernel.arg(3),opts=kernel.arg(4);
        if(!images.contains(id)){kernel.result(0x8002012e);return;}
        // Without options the module's own start thread parameters apply.
        if((status&&((status&3)||!kernel.memory.contains(status,4)))||
           (opts&&(!kernel.memory.contains(opts,20)||kernel.memory.load32(opts)!=20||
           (kernel.memory.load32(opts+4)&&kernel.partition(kernel.memory.load32(opts+4)).id!=kernel.partition_at(images.at(id).base)))))
            throw Error("Unsupported firmware start/stop options");
        if(!kernel.interrupts_enabled||!kernel.dispatch_enabled()){kernel.result(0x800201a7);return;}
        if(auto& image=images.at(id);!has_lifecycle(id,starting)){
            if(image.thread||image.started==starting)throw Error("Invalid PRX lifecycle transition");
            image.started=starting;
            if(status)kernel.memory.store32(status,0);
            std::cout<<(starting?"Started PRX ":"Stopped PRX ")<<image.name<<" (no lifecycle export)\n";
            kernel.result(starting?id:0u);return;
        }
        const auto own=start_thread(id);
        begin(id,starting,opts?kernel.memory.load32(opts+12):own.priority,opts?kernel.memory.load32(opts+8):own.stack_size,
              opts?kernel.memory.load32(opts+16):own.attributes,kernel.arg(1),kernel.arg(2));
        kernel.wait_device([this,id,status,starting]()->std::optional<unsigned>{
            auto result=finish(id);
            if(!result)return {};
            if(status)kernel.memory.store32(status,*result);
            if(*result)throw Error("Firmware lifecycle returned "+psprecomp::hex32(*result));
            std::cout<<(starting?"Started PRX ":"Stopped PRX ")<<images.at(id).name<<'\n';
            return starting?id:0u;
        });
    };
    kernel.bind("ModuleMgrForKernel",0x3FF74DF1,"sceKernelStartModule",[transition]{transition(true);});
    kernel.bind("ModuleMgrForKernel",0xE5D6087B,"sceKernelStopModule",[transition]{transition(false);});
    // modulemgr exports these to user modules at the same code addresses, for kernel drivers too.
    services.bind_disc(std::move(disc_digest),
        transition,unload_module);
}
bool AotModules::service_request(){
    if(!pending||kernel.machine.stop_reason()!=boundary)return false;
    // Runtime::run has unwound every native frame. Only here may an image
    // change the dispatch tables or release a shared library.
    auto operation=std::move(pending);
    pending={};
    const auto result=operation();
    kernel.result(result);
    auto& cpu=kernel.machine.cpu();
    cpu.pc=cpu.gpr[31];
    return true;
}
bool AotModules::has_lifecycle(unsigned id,bool start) const{
    const auto& image=images.at(id);const unsigned nid=start?0xd632acdbu:0xcee8593cu;
    return std::any_of(image.exports.begin(),image.exports.end(),[&](const auto& f){return f.library.empty()&&f.nid==nid;});
}
void AotModules::begin(unsigned id,bool start,unsigned priority,unsigned stack,unsigned attributes,
                       unsigned argument_size,unsigned argument){
    auto& image=images.at(id);
    if(image.thread||image.started==start)throw Error("Invalid PRX lifecycle transition");
    const unsigned nid=start?0xd632acdbu:0xcee8593cu;
    auto fn=std::find_if(image.exports.begin(),image.exports.end(),[&](const auto& f){
        return f.library.empty()&&f.nid==nid;
    });
    if(fn==image.exports.end()||!kernel.machine.has_function(fn->address))
        throw Error("Missing PRX lifecycle export "+psprecomp::hex32(nid));
    if(stack<512||(argument_size&&!kernel.memory.contains(argument,argument_size)))
        throw Error("Invalid PRX start/stop arguments");
    // modulemgr+0x7264: kernel modules run their lifecycle on kernel threads; the others
    // get the privilege level of their module attribute (VSH, APP, USB/WLAN, MS, user).
    attributes&=0x0fffffffu;
    if(!(image.attributes&0x1000)){
        const unsigned level=image.attributes&0x1e00;
        attributes|=level==0x800?0xc0000000u:level==0x600?0xb0000000u:level==0x400?0xa0000000u:level==0x200?0x90000000u:0x80000000u;
    }
    const auto uid=kernel.new_thread(start?"module_start":"module_stop",fn->address,priority,stack,attributes,
                                     kernel.partition_at(image.base));
    if(uid>=0x80000000)throw Error("Cannot allocate PRX thread "+psprecomp::hex32(uid));
    auto& thread=kernel.threads_.at(uid);
    thread.gp=image.gp;
    try{kernel.start(uid,argument_size,argument);}
    catch(...){
        kernel.release(thread.stack,thread.stack_size);
        kernel.threads_.erase(uid);
        throw;
    }
    image.thread=uid;
}
std::optional<int> AotModules::finish(unsigned id){
    auto& image=images.at(id);
    if(!image.thread)throw Error("No pending PRX transition");
    auto& t=kernel.threads_.at(image.thread);
    if(t.state!=Kernel::State::Dead)return {};
    const int result=t.exit_status;
    if(result==0)image.started=!image.started;
    kernel.release(t.stack,t.stack_size);
    if(kernel.current_==image.thread)kernel.current_=0;
    kernel.threads_.erase(image.thread);
    image.thread=0;
    return result;
}
bool AotModules::transition_done(unsigned id) const{
    const auto& image=images.at(id);
    if(!image.thread)return false;
    const auto t=kernel.threads_.find(image.thread);
    return t!=kernel.threads_.end()&&t->second.state==Kernel::State::Dead;
}
std::set<std::string> AotModules::waiting(unsigned id) const{
    std::set<std::string> libraries;
    for(const auto& v:images.at(id).imported)if(!v.provider)libraries.insert(v.library);
    return libraries;
}
std::set<std::pair<std::string,unsigned>> AotModules::unresolved() const{
    std::set<std::pair<std::string,unsigned>> missing;
    for(const auto& [id,image]:images)for(const auto& imp:image.imports)
        if(!kernel.prx_targets_.contains(imp.stub_address)&&!kernel.machine.has_hle(imp.library,imp.nid))
            missing.emplace(imp.library,imp.nid);
    return missing;
}
unsigned AotModules::resolve(std::string_view library,unsigned nid) const{
    unsigned target=0;
    for(const auto& [id,image]:images)for(const auto& fn:image.exports){
        if(fn.library!=library||fn.nid!=nid)continue;
        if(target&&target!=fn.address)throw Error("Ambiguous PRX export");
        target=fn.address;
    }
    return target;
}
unsigned AotModules::link(){
    std::map<unsigned,unsigned> targets;
    for(const auto& [id,image]:images)for(const auto& imp:image.imports){
        if(image.main&&main_hle_libraries.contains(imp.library)&&!main_firmware_nids.contains(imp.nid))continue;
        const auto address=resolve(imp.library,imp.nid);
        if(!address){
            // The generated stub invokes shared HLE or stops on the missing NID; one whose
            // provider was unloaded waits for the next, as a library that is not yet linked.
            if(kernel.prx_targets_.contains(imp.stub_address))targets.emplace(imp.stub_address,0);
            continue;
        }
        if(!kernel.machine.has_function(address))throw Error("Untranslated PRX export "+imp.library+" "+psprecomp::hex32(imp.nid));
        targets.emplace(imp.stub_address,address);
    }
    for(auto [stub,pc]:targets)kernel.machine.register_function(stub,&Kernel::prx_jump,"PRX import");
    kernel.prx_targets_=std::move(targets);
    return static_cast<unsigned>(kernel.prx_targets_.size());
}
void AotModules::unload(unsigned id){
    const auto& image=images.at(id);
    // loadcore+0x1000: only clients without attribute 8 keep a library resident; the others wait again.
    for(const auto& [consumer,other]:images)for(const auto& v:other.imported)
        if(consumer!=id&&v.provider==id&&!other.weak.contains(v.library))throw Error("PRX variable still imported");
    if(image.thread||image.started)throw Error("PRX must stop before unload");
    const auto inside=[&](unsigned pc){return kernel.memory.canonical(pc)-image.base<image.size;};
    for(const auto& [consumer,other]:images)if(consumer!=id)for(const auto& imp:other.imports){
        const auto linked=kernel.prx_targets_.find(imp.stub_address);
        if(linked!=kernel.prx_targets_.end()&&inside(linked->second)&&!other.weak.contains(imp.library))throw Error("PRX still imported");
    }
    auto busy=[&](const auto& cpu){return inside(cpu.pc)||inside(cpu.gpr[31]);};
    if(busy(kernel.machine.cpu()))throw Error("PRX still executing");
    // A thread that was created but never started holds no code: starting it later stops at its missing entry.
    for(const auto& [uid,t]:kernel.threads_)if(t.state!=Kernel::State::Dead&&t.state!=Kernel::State::Dormant){
        // The running thread's saved context is from its last switch; its live registers were checked above.
        if(inside(t.entry)||(uid!=kernel.current_&&busy(t.cpu)))throw Error("PRX "+image.name+" has a live thread: "+t.name+" "+psprecomp::hex32(uid)+
            " pc="+psprecomp::hex32(t.cpu.pc)+" ra="+psprecomp::hex32(t.cpu.gpr[31])+" wait="+std::to_string(int(t.wait)));
        for(const auto& frame:t.returns)if(busy(frame.cpu))throw Error("PRX has pending returns");
    }
    for(const auto& [uid,cb]:kernel.callbacks_)if(inside(cb.entry))throw Error("PRX has callbacks");
    for(auto area:kernel.system_events_)if(inside(area)||inside(kernel.memory.load32(area+12)))
        throw Error("PRX has registered system event handlers");
    for(auto [uid,area]:kernel.lwmutexes_)if(inside(area))throw Error("PRX has live lightweight mutexes");
    retire(id);
}
void AotModules::retire(unsigned id){
    const auto& image=images.at(id);
    release_variables(id);
    for(auto& [stub,pc]:kernel.prx_targets_)if(kernel.memory.canonical(pc)-image.base<image.size)pc=0;
    kernel.machine.detach_module(image.base,image.size);
    for(const auto& imp:image.imports)kernel.prx_targets_.erase(imp.stub_address);
    for(auto [address,length]:image.guards)kernel.memory.unprotect_executable(address,length);
    kernel.memory.dcache_range(image.base,image.size,false,true);
    if(kernel.partition_at(image.base)==2&&!image.main)kernel.release(image.base,image.size);
    kernel.prx_blocks_.erase(image.block);
    close_native(image.native);
    images.erase(id);
}
AotModules::~AotModules(){
    while(!images.empty())retire(images.rbegin()->first);
}
}
