#include "psp_modules.hpp"
#include "psprecomp/common.hpp"
#include <iostream>

namespace pspnative {
UtilityModules::UtilityModules(Kernel& kernel):kernel_(kernel) {
    // No savedata request has started. InitStart stays unsupported until its operation is implemented.
    kernel.bind("sceUtility",0x8874DBE0,"sceUtilitySavedataGetStatus",[this]{kernel_.result(0);});
    kernel.bind("sceUtility",0x50C4CD57,"sceUtilitySavedataInitStart",[this]{
        const auto request=kernel_.arg(0),size=kernel_.memory.load32(request);
        if(size<52||!kernel_.memory.contains(request,size)){kernel_.result(0x80110002);return;}
        throw psprecomp::Error("Savedata operation requires implementation: mode="+std::to_string(kernel_.memory.load32(request+48))+" size="+std::to_string(size));
    });
    kernel.bind("sceUtility",0x2A2B3DE0,"sceUtilityLoadModule",[this]{
        const auto id=kernel_.arg(0);auto it=modules_.find(id);
        if(it==modules_.end()){kernel_.machine.stop("Unimplemented utility module contract "+psprecomp::hex32(id));return;}
        auto& module=it->second;
        if(module.resident){kernel_.result(0x80111102);return;}
        module.load();module.resident=true;kernel_.result(0);
        std::cout<<"Resident HLE module "<<module.name<<" id="<<psprecomp::hex32(id)<<'\n';
    });
    kernel.bind("sceUtility",0xE49BFE92,"sceUtilityUnloadModule",[this]{
        const auto id=kernel_.arg(0);auto it=modules_.find(id);
        if(it==modules_.end()||!it->second.resident){kernel_.result(0x80111103);return;}
        it->second.unload();it->second.resident=false;kernel_.result(0);
    });
}
void UtilityModules::provide(unsigned id,std::string name,std::function<void()> load,std::function<void()> unload) {
    if(!modules_.emplace(id,Module{std::move(name),std::move(load),std::move(unload),false}).second)
        throw psprecomp::Error("Duplicate utility module provider");
}
bool UtilityModules::loaded(unsigned id) const {auto it=modules_.find(id);return it!=modules_.end()&&it->second.resident;}
}
