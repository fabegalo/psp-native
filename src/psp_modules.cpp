#include "psp_modules.hpp"
#include "psprecomp/common.hpp"
#include <iostream>
#include <memory>
#include <algorithm>

namespace pspnative {
std::vector<PrxFunction> prx_functions(const psprecomp::GuestMemory& memory,
                                       const psprecomp::PspModuleInfo& module,bool variables_only) {
    std::vector<PrxFunction> functions;
    const auto end=module.ent_end;
    if(module.ent_top==end)return functions;
    if((module.ent_top&3)||module.ent_top>end||!memory.contains(module.ent_top,end-module.ent_top))
        throw psprecomp::Error("Invalid PRX export range");
    for(auto entry=module.ent_top;entry<end;){
        if(end-entry<16)throw psprecomp::Error("Truncated PRX export descriptor");
        const auto words=memory.load8(entry+8);
        if((words!=4&&words!=5)||words*4u>end-entry)throw psprecomp::Error("Invalid PRX export descriptor size");
        const auto name=memory.load32(entry);
        const auto library=name?memory.read_c_string(name,128):std::string{};
        const auto count=memory.load16(entry+10);
        unsigned variables=memory.load8(entry+9);
        if(words==5)variables=std::max<unsigned>(variables,memory.load16(entry+16));
        // The function addresses follow both sets of NIDs, including variable NIDs.
        const auto table=memory.load32(entry+12),total=count+variables;
        if(total&&((table&3)||!memory.contains(table,total*8)))
            throw psprecomp::Error("Invalid PRX export table");
        for(unsigned i=variables_only?count:0;i<(variables_only?total:count);++i){
            const auto address=memory.load32(table+4*(total+i));
            if(variables_only?!memory.contains(address,1):((address&3)||!memory.contains(address,4)))
                throw psprecomp::Error("Invalid PRX export address");
            functions.push_back({library,memory.load16(entry+4),memory.load16(entry+6),
                                 memory.load32(table+4*i),address});
        }
        entry+=words*4;
    }
    return functions;
}
Kernel::StartThread module_start_thread(const psprecomp::GuestMemory& memory,const std::vector<PrxFunction>& variables){
    Kernel::StartThread thread;
    const auto it=std::find_if(variables.begin(),variables.end(),[](const auto& v){return v.library.empty()&&v.nid==0x0F7C276Cu;});
    if(it==variables.end())return thread;
    if((it->address&3)||!memory.contains(it->address,16))throw psprecomp::Error("Invalid module start thread parameter");
    const auto count=memory.load32(it->address);
    if(count>=1&&memory.load32(it->address+4))thread.priority=memory.load32(it->address+4);
    if(count>=2&&memory.load32(it->address+8))thread.stack_size=memory.load32(it->address+8);
    if(count>=3)thread.attributes=memory.load32(it->address+12);
    return thread;
}

UtilityModules::UtilityModules(Kernel& kernel):kernel_(kernel) {
    struct License {
        std::array<std::uint8_t,16> bytes{};
        void clear(){for(volatile auto& b:bytes)b=0;}
        ~License(){clear();}
    };
    auto license=std::make_shared<License>();
    auto reset=[license]{license->clear();};
    provide(0x500,"NP_DRM",reset,reset);
    kernel.bind("scePspNpDrm_user",0xA1336091,"sceNpDrmSetLicenseeKey",[this,license]{
        if(!loaded(0x500))throw psprecomp::Error("NP_DRM is not resident");
        const auto address=kernel_.arg(0);
        if(!kernel_.memory.contains(address,license->bytes.size())){kernel_.result(0x80550902);return;}
        kernel_.memory.copy_out(address,license->bytes);kernel_.result(0);
    });
    kernel.bind("scePspNpDrm_user",0x9B745542,"sceNpDrmClearLicenseeKey",[this,reset]{
        if(!loaded(0x500))throw psprecomp::Error("NP_DRM is not resident");
        reset();kernel_.result(0);
    });
    // The pre-2.70 AV interface addresses the same modules as 0x300|index and reports its own errors.
    kernel.bind("sceUtility",0x2A2B3DE0,"sceUtilityLoadModule",[this]{load_module(kernel_.arg(0),0x80111102);});
    kernel.bind("sceUtility",0xE49BFE92,"sceUtilityUnloadModule",[this]{unload_module(kernel_.arg(0),0x80111103);});
    kernel.bind("sceUtility",0xC629AF26,"sceUtilityLoadAvModule",[this]{
        const auto index=kernel_.arg(0);
        if(index>7){kernel_.result(0x80110F01);return;}
        load_module(0x300|index,0x80110F02);
    });
    kernel.bind("sceUtility",0xF7D8D092,"sceUtilityUnloadAvModule",[this]{
        const auto index=kernel_.arg(0);
        if(index>7){kernel_.result(0x80110F01);return;}
        unload_module(0x300|index,0x80110F03);
    });
}
void UtilityModules::load_module(unsigned id,unsigned already_loaded) {
    auto it=modules_.find(id);
    for(const auto& [uid,p]:prx_)if(p.provider==id){kernel_.result(already_loaded);return;}
    if(it==modules_.end()){kernel_.machine.stop("Unimplemented utility module contract "+psprecomp::hex32(id));return;}
    auto& module=it->second;
    if(module.resident){kernel_.result(already_loaded);return;}
    module.load();module.resident=true;kernel_.result(0);
    std::cout<<"Resident HLE module "<<module.name<<" id="<<psprecomp::hex32(id)<<'\n';
}
void UtilityModules::unload_module(unsigned id,unsigned not_loaded) {
    auto it=modules_.find(id);
    if(it==modules_.end()||!it->second.resident){kernel_.result(not_loaded);return;}
    for(const auto& [uid,p]:prx_)if(p.provider==id){kernel_.result(not_loaded);return;}
    it->second.unload();it->second.resident=false;kernel_.result(0);
}
void UtilityModules::bind_disc(std::function<std::string(std::string_view)> digest,
                              std::function<void(bool)> firmware_transition,std::function<void()> firmware_unload) {
    if(digest)kernel_.bind("ModuleMgrForUser",0x977DE386,"sceKernelLoadModule",[this,digest=std::move(digest)]{
        const auto path=kernel_.memory.read_c_string(kernel_.arg(0),1024);
        if(!path.starts_with("disc0:/"))throw psprecomp::Error("Unsupported module device: "+path);
        const auto hash=digest(std::string_view(path).substr(7));
        if(hash.empty()){kernel_.result(0x80010002);return;}
        load_disc(path,hash);
    });
    auto dispatch=[this,firmware_transition](bool start){
        if(firmware_transition&&!prx_.contains(kernel_.arg(0))){firmware_transition(start);return;}
        kernel_.result(transition(start));
    };
    kernel_.bind("ModuleMgrForUser",0x50F0C1EC,"sceKernelStartModule",[dispatch]{dispatch(true);});
    kernel_.bind("ModuleMgrForUser",0xD1FF982A,"sceKernelStopModule",[dispatch]{dispatch(false);});
    kernel_.bind("ModuleMgrForUser",0x2E0911AA,"sceKernelUnloadModule",[this,firmware_unload]{
        const auto it=prx_.find(kernel_.arg(0));
        if(it==prx_.end()&&firmware_unload){firmware_unload();return;}
        if(it==prx_.end()){kernel_.result(0x8002012e);return;}
        if(it->second.started){kernel_.result(0x80020137);return;}
        const auto uid=it->first;prx_.erase(it);kernel_.result(uid);
    });
}
void UtilityModules::bind_disc_descriptors(std::function<std::string(unsigned)> digest) {
    // Games that address their PRXs by disc sector (disc0:/sce_lbn...) open the file and load it from the descriptor.
    kernel_.bind("ModuleMgrForUser",0xB7F46618,"sceKernelLoadModuleByID",[this,digest=std::move(digest)]{
        const auto fd=kernel_.arg(0);
        const auto hash=digest(fd);
        if(hash.empty())throw psprecomp::Error("Unsupported module descriptor "+psprecomp::hex32(fd));
        load_disc("descriptor "+psprecomp::hex32(fd),hash);
    });
}
void UtilityModules::load_disc(const std::string& source,const std::string& hash) {
    const auto opt=kernel_.arg(2);
    if(kernel_.arg(1)||(opt&&(!kernel_.memory.contains(opt,20)||kernel_.memory.load32(opt)!=20||
       kernel_.memory.load8(opt+16)||kernel_.memory.load8(opt+17)!=1)))
        throw psprecomp::Error("Unsupported PRX load options");
    // Exact original containers. The standalone audio driver does not enable video.
    Part part;unsigned provider;
    if(hash=="97904138ebbb4679b8ee68b88992cec3cc00678eec9416e8d2d50b061eaff27e"){part=Part::Audio;provider=0x300;}
    else if(hash=="e3f05887507d61c36b150154621c625066bb73c20ac80e1f448a86300a1f0284"){part=Part::Atrac;provider=0x302;}
    else if(hash=="e8bb9918c2fc7cf8a68166dd48bc517236cf9b6839d1b2a8f158e6ab904042b3"){part=Part::Sas;provider=0x301;}
    else if(hash=="e5907c626cc32700d0bba42856c59aa6b2aaf8e69df73a747d9e71f513ac21c0"){part=Part::Video;provider=0x300;}
    else if(hash=="e8708b87b583f68f9bfc6c212d7ba489679a0acefda43713581780f03f6c4ec1"){part=Part::MpegBase;provider=0x303;}
    else if(hash=="babe9aa19ed767ba75f945a23e4a91b64255e46da7b315b791ee5c17e0535a01"){part=Part::Mpeg;provider=0x303;}
    // Older SDK libraries (sceATRAC3plus_Library 1.4, sceMpeg_library 1.5) in ~SCE wrappers; they import
    // sceAudiocodec, sceVideocodec and sceMpegbase from the AV codec module the game loads first.
    else if(hash=="74a5a725763bdf1a29bc0785b5176b0c6c6f31a3e07d39376bfd4ae3464a2302"){part=Part::Atrac;provider=0x302;}
    else if(hash=="3d26e57d6cf46f1d612755f4a65770a04dbed84b15cae8f841c7851df931fb81"){part=Part::Mpeg;provider=0x303;}
    else throw psprecomp::Error("Unsupported disc PRX: "+source+" sha256="+hash);
    if(!modules_.contains(provider))throw psprecomp::Error("Missing PRX provider");
    if(loaded(provider)&&!(part==Part::Audio&&video_only_)){kernel_.result(0x80020139);return;}
    for(const auto& [uid,p]:prx_)if(p.part==part){kernel_.result(0x80020139);return;}
    const auto uid=kernel_.new_uid();
    prx_.emplace(uid,Prx{part,provider});
    kernel_.result(uid);
}
unsigned UtilityModules::transition(bool start) {
    const auto uid=kernel_.arg(0),status=kernel_.arg(3);
    const auto it=prx_.find(uid);
    if(it==prx_.end())return 0x8002012e;
    auto& p=it->second;
    if(p.started==start)return start?0x80020133:p.stopped?0x80020135:0x80020134;
    // A SceKernelSMOption only sizes and prioritizes the module_start thread; this contract has none to configure.
    const auto option=kernel_.arg(4);
    const bool option_valid=!option||(!(option&3)&&kernel_.memory.contains(option,20)&&kernel_.memory.load32(option)==20);
    if(kernel_.arg(1)||!option_valid||(status&&(!kernel_.memory.contains(status,4)||(status&3))))
        throw psprecomp::Error("Unsupported PRX start/stop arguments");
    if(p.part==Part::Audio) {
        if(!start&&loaded(0x302))return 0x80020136;
        audio_started_=start;
    } else if(p.part==Part::MpegBase) {
        if(start&&!loaded(0x300))return 0x8002012c;
        if(!start&&loaded(0x303))return 0x80020136;
        mpeg_base_=start;
    } else {
        if(p.part==Part::Video&&!start&&mpeg_base_)return 0x80020136;
        // sceMpegbase comes from a started disc mpegbase or from the full AV codec module (not the video-only one).
        if(p.part==Part::Mpeg&&start&&!mpeg_base_&&!(loaded(0x300)&&!video_only_))return 0x8002012c;
        if(p.part==Part::Atrac&&start&&!audio_codec())return 0x8002012c;
        auto& module=modules_.at(p.provider);
        if(start)module.load();else module.unload();
        module.resident=start;
        if(p.part==Part::Video)video_only_=start;
    }
    p.started=start;p.stopped=!start;
    if(status)kernel_.memory.store32(status,0);
    return start?uid:0;
}
void UtilityModules::provide(unsigned id,std::string name,std::function<void()> load,std::function<void()> unload) {
    if(!modules_.emplace(id,Module{std::move(name),std::move(load),std::move(unload),false}).second)
        throw psprecomp::Error("Duplicate utility module provider");
}
void UtilityModules::boot_resident(unsigned id) {
    auto& module=modules_.at(id);
    if(module.resident)throw psprecomp::Error("Boot module provider is already resident");
    module.load();module.resident=true;
    if(id==0x300)audio_started_=true;
}
bool UtilityModules::loaded(unsigned id) const {auto it=modules_.find(id);return it!=modules_.end()&&it->second.resident;}
}
