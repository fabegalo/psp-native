#pragma once
#include "psp_kernel.hpp"
#include <map>

namespace pspnative {
struct PrxFunction {
    std::string library;
    unsigned version,attributes,nid,address;
};
std::vector<PrxFunction> prx_functions(const psprecomp::GuestMemory& memory,
                                       const psprecomp::PspModuleInfo& module,bool variables_only=false);
// module_start_thread_parameter {count, priority, stack size, attributes} among a module's system variables.
Kernel::StartThread module_start_thread(const psprecomp::GuestMemory& memory,const std::vector<PrxFunction>& variables);

class UtilityModules {
public:
    explicit UtilityModules(Kernel& kernel);
    void bind_disc(std::function<std::string(std::string_view)> digest,
                   std::function<void(bool)> firmware_transition={},std::function<void()> firmware_unload={});
    // sceKernelLoadModuleByID: the digest of the disc module an open descriptor holds, or empty for any other file.
    void bind_disc_descriptors(std::function<std::string(unsigned)> digest);
    bool audio_codec() const {return audio_started_||(loaded(0x300)&&!video_only_);}
    void provide(unsigned id,std::string name,std::function<void()> load,std::function<void()> unload);
    bool loaded(unsigned id) const;
    // A provider the boot configuration (pspbtcnf) lists for the active mode: resident from power-on.
    void boot_resident(unsigned id);
private:
    struct Module {std::string name;std::function<void()> load,unload;bool resident{};};
    Kernel& kernel_;
    std::map<unsigned,Module> modules_;
    enum class Part {Audio,Video,Atrac,Sas,MpegBase,Mpeg};
    struct Prx {Part part;unsigned provider;bool started{},stopped{};};
    std::map<unsigned,Prx> prx_;
    bool audio_started_{},video_only_{},mpeg_base_{};
    unsigned transition(bool start);
    void load_disc(const std::string& source,const std::string& hash);
    void load_module(unsigned id,unsigned already_loaded);
    void unload_module(unsigned id,unsigned not_loaded);
};
}
