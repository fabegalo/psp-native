#include "aot_module.hpp"
#include "psp_devices.hpp"
#include "aot_abi.h"
#include "psprecomp/common.hpp"
#include "psprecomp/program_analysis.hpp"
#include "psprecomp/sha256.hpp"
#include <algorithm>
#include <cstring>
#include <iostream>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace pspnative {
using psprecomp::Error;
namespace {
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
}

unsigned AotModules::load(const AotArtifact& a){
    if(!a.library.is_absolute()||a.library_hash.size()!=64||a.source_hash.size()!=64||
       psprecomp::sha256_file(a.library)!=a.library_hash||psprecomp::sha256_file(a.image)!=a.source_hash)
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
    const bool user=a.base>=0x08800000;
    if(!size||a.base<0x08000000||!kernel.memory.contains(a.base,size))throw Error("Unavailable PRX range");
    if(user){
        auto free=kernel.free_.upper_bound(a.base);
        if(free==kernel.free_.begin())throw Error("Unavailable PRX range");
        --free;
        if(std::uint64_t(a.base)+size>std::uint64_t(free->first)+free->second)
            throw Error("PRX overlaps a resident allocation");
    }else{
        if(a.base+size>(a.base<0x08400000?0x08400000u:0x08800000u))throw Error("PRX crosses partition");
        for(auto [uid,range]:kernel.prx_blocks_)if(a.base<range.first+range.second&&range.first<a.base+size)
            throw Error("PRX "+psprecomp::hex32(a.base)+" overlaps firmware allocation "+
                        psprecomp::hex32(range.first)+" size="+psprecomp::hex32(range.second));
    }
    const auto id=kernel.new_uid();
    if(!id||id>=0x80000000||images.contains(id))throw Error("PRX generation exhausted");
    auto& image=images[id];
    image.base=a.base;image.size=size;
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
        image.entry=elf.runtime_entry(a.base);
        image.name=info->name;
        image.gp=info->gp;
        image.exports=prx_functions(memory,*info);
        image.imports=elf.scan_imports(memory,*info);
        image.variables=prx_functions(memory,*info,true);
        for(const auto& v:image.variables)if(v.address-a.base>=size)throw Error("External PRX variable");
        const auto operands=elf.variable_operands(memory,*info,a.base);
        using Symbol=std::pair<std::string,unsigned>;
        std::map<Symbol,std::vector<const psprecomp::PspVariableOperand*>> variables;
        for(const auto& ref:operands)variables[{ref.library,ref.nid}].push_back(&ref);
        for(const auto& [symbol,refs]:variables){
            const auto& [library,nid]=symbol;
            unsigned target=0;
            for(const auto& [provider,other]:images)for(const auto& v:other.variables){
                if(v.library.empty()||v.library!=library||v.nid!=nid)continue;
                if(target)throw Error("Ambiguous PRX variable "+library);
                image.providers.insert(provider);
                target=v.address;
            }
            if(!target)throw Error("Unresolved PRX variable "+library+" "+psprecomp::hex32(nid));
            // Signed LO16 offsets can carry into the matching LUI. Reject
            // ambiguous split addends instead of guessing a pairing.
            std::optional<unsigned> high;
            for(const auto* ref:refs)if(ref->kind==6){
                const auto offset=static_cast<std::int16_t>(memory.load16(ref->site));
                const auto part=(target+offset+0x8000u)>>16;
                if(high&&*high!=part)throw Error("Ambiguous PRX variable carry");
                high=part;
            }
            if(!high)throw Error("Unpaired PRX HI16 variable");
            for(const auto* ref:refs){
                const auto value=memory.load16(ref->site)+(ref->kind==5?*high:target);
                memory.store16(ref->site,static_cast<std::uint16_t>(value));
            }
        }
        for(const auto& f:image.exports)if(f.address-a.base>=size)throw Error("External PRX export");
        for(const auto& i:image.imports)if(i.stub_address-a.base>=size)throw Error("External PRX stub");
        memory.dcache_range(a.base,size,true,true);
        const auto program=psprecomp::analyze_program(elf,memory,a.base);
        image.guards.reserve(program.executable_ranges.size());
        for(const auto& r:program.executable_ranges){
            if(r.start<a.base||r.end<=r.start||r.end-a.base>size)throw Error("Invalid PRX executable range");
            memory.protect_executable(r.start,r.end-r.start);
            image.guards.emplace_back(r.start,r.end-r.start);
        }
        kernel.machine.attach_module(a.base,size,api->install);
        attached=true;
        if(!kernel.machine.has_function(image.entry))throw Error("Missing AOT entry");
        return id;
    }catch(...){
        if(attached)kernel.machine.detach_module(a.base,size);
        for(auto [address,length]:image.guards)kernel.memory.unprotect_executable(address,length);
        if(reserved){kernel.prx_blocks_.erase(image.block);kernel.memory.dcache_range(a.base,size,false,true);if(user)kernel.release(a.base,size);}
        if(image.native)close_native(image.native);
        images.erase(id);
        throw;
    }
}
unsigned AotModules::entry(unsigned id) const{return images.at(id).entry;}
namespace {
constexpr auto boundary="Pending firmware module request";
unsigned partition(unsigned address){
    return address<0x08400000?1:address<0x08800000?5:2;
}
}
void AotModules::bind_firmware(UtilityModules& services,DeviceServices& devices,std::map<std::string,AotArtifact> files,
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
        kernel.machine.stop("KIRK caller outside savedata firmware");
    });
    kernel.bind("ModuleMgrForKernel",0xD86DD11B,"sceKernelSearchModuleByName",[this]{
        const auto name=kernel.memory.read_c_string(kernel.arg(0),32);
        for(const auto& [uid,image]:images)if(image.name==name){kernel.result(uid);return;}
        kernel.result(0x8002012e); // Search returns a UID or UNKNOWN_MODULE.
    });
    kernel.bind("ModuleMgrForKernel",0x939E4270,"sceKernelLoadModule",[this]{
        const auto path=kernel.memory.read_c_string(kernel.arg(0),1024);
        const auto option=kernel.arg(2);
        auto it=firmware.find(path);
        if(it==firmware.end())throw Error("No verified offline PRX for "+path);
        const auto& artifact=it->second;
        const auto part=partition(artifact.base);
        if(kernel.arg(1)||!kernel.memory.contains(option,20)||kernel.memory.load32(option)!=20||
           kernel.memory.load32(option+4)!=part||kernel.memory.load32(option+8)!=part||
           kernel.memory.load8(option+16)!=0||kernel.memory.load8(option+17)!=1)
            throw Error("Unsupported firmware load options for "+path);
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
        if((status&&((status&3)||!kernel.memory.contains(status,4)))||
           !kernel.memory.contains(opts,20)||kernel.memory.load32(opts)!=20||
           kernel.memory.load32(opts+4)!=partition(images.at(id).base))
            throw Error("Unsupported firmware start/stop options");
        if(!kernel.interrupts_enabled||!kernel.dispatch_enabled()){kernel.result(0x800201a7);return;}
        begin(id,starting,kernel.memory.load32(opts+12),kernel.memory.load32(opts+8),
              kernel.memory.load32(opts+16),kernel.arg(1),kernel.arg(2));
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
    auto user_allowed=[this]{
        auto it=images.find(kernel.arg(0));
        if(it==images.end()){kernel.result(0x8002012e);return false;}
        if(partition(it->second.base)==1){kernel.result(0x800200d1);return false;}
        return true;
    };
    services.bind_disc(std::move(disc_digest),
        [user_allowed,transition](bool start){if(user_allowed())transition(start);},
        [user_allowed,unload_module]{if(user_allowed())unload_module();});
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
    const auto uid=kernel.new_thread(start?"module_start":"module_stop",fn->address,priority,stack,attributes,
                                     partition(image.base));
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
        const auto address=resolve(imp.library,imp.nid);
        if(!address)continue; // The generated stub invokes shared HLE or stops on the missing NID.
        if(!kernel.machine.has_function(address))throw Error("Untranslated PRX export "+imp.library+" "+psprecomp::hex32(imp.nid));
        targets.emplace(imp.stub_address,address);
    }
    for(auto [stub,pc]:targets)kernel.machine.register_function(stub,&Kernel::prx_jump,"PRX import");
    kernel.prx_targets_=std::move(targets);
    return static_cast<unsigned>(kernel.prx_targets_.size());
}
void AotModules::unload(unsigned id){
    const auto& image=images.at(id);
    for(const auto& [consumer,other]:images)if(consumer!=id&&other.providers.contains(id))
        throw Error("PRX variable still imported");
    if(image.thread||image.started)throw Error("PRX must stop before unload");
    const auto inside=[&](unsigned pc){return kernel.memory.canonical(pc)-image.base<image.size;};
    for(auto [stub,pc]:kernel.prx_targets_)if(!inside(stub)&&inside(pc))throw Error("PRX still imported");
    auto busy=[&](const auto& cpu){return inside(cpu.pc)||inside(cpu.gpr[31]);};
    if(busy(kernel.machine.cpu()))throw Error("PRX still executing");
    for(const auto& [uid,t]:kernel.threads_)if(t.state!=Kernel::State::Dead){
        if(inside(t.entry)||busy(t.cpu))throw Error("PRX has live threads");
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
    kernel.machine.detach_module(image.base,image.size);
    for(const auto& imp:image.imports)kernel.prx_targets_.erase(imp.stub_address);
    for(auto [address,length]:image.guards)kernel.memory.unprotect_executable(address,length);
    kernel.memory.dcache_range(image.base,image.size,false,true);
    if(image.base>=0x08800000)kernel.release(image.base,image.size);
    kernel.prx_blocks_.erase(image.block);
    close_native(image.native);
    images.erase(id);
}
AotModules::~AotModules(){
    while(!images.empty())retire(images.rbegin()->first);
}
}
