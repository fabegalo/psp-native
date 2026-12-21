#pragma once
#include "psp_modules.hpp"
#include <filesystem>

namespace pspnative {
class DeviceServices;
// Static export table of an original PRX file, read without mapping it.
// constant is set for a function whose original code only loads a fixed $v0
// and returns (lui/ori/addiu/move, then jr ra with its delay slot).
struct FirmwareExport {std::string library;unsigned nid,offset;bool variable;std::optional<unsigned> constant;};
std::vector<FirmwareExport> firmware_exports(const psprecomp::Elf32Image& image);
// For kernel driver modules served by HLE: binds a driver NID to the existing
// shared service when the original module exports the same code offset under
// both NIDs, and binds still-unbound functions whose original code returns a
// constant to that value. Exports of AOT-loaded modules take precedence at link.
// model_suffix selects the profile's variants, e.g. "_01g" for PSP-1000.
struct FirmwareBindings {unsigned aliases{},constants{};};
FirmwareBindings bind_firmware_aliases(Kernel& kernel,const std::filesystem::path& flash,std::string_view model_suffix);
struct AotArtifact {
    std::filesystem::path image,library;
    std::string source_hash,library_hash;
    unsigned base;
};

// Session-owned native images. Mutations are only allowed at a quiescent
// dispatch boundary. A handle is never reused after its PRX has been retired.
class AotModules {
public:
    explicit AotModules(Kernel& owner):kernel(owner){}
    ~AotModules();
    AotModules(const AotModules&)=delete;
    AotModules& operator=(const AotModules&)=delete;
    // main: the session's main module, whose range the Kernel already reserved from the same image
    // (a game booted by LoadExec); it keeps that reservation when retired.
    unsigned load(const AotArtifact& artifact,bool main=false);
    void unload(unsigned handle);
    unsigned resolve(std::string_view library,unsigned nid) const;
    unsigned link();
    // Libraries whose imports by the main module stay on shared HLE even when a loaded PRX exports them:
    // a game keeps the HLE sceUtility while the original utility.prx serves only what HLE forwards to it.
    std::set<std::string> main_hle_libraries;
    void bind_firmware(UtilityModules& services,DeviceServices& devices,std::map<std::string,AotArtifact> files,
                       std::function<std::string(std::string_view)> disc_digest={},
                       std::function<void()> savedata_probe={});
    bool service_request();
    std::set<std::pair<std::string,unsigned>> unresolved() const;
    unsigned entry(unsigned handle) const;
    // A translated code address of the image: its entry, or its first exported function.
    unsigned code_address(unsigned handle) const;
    unsigned global_pointer(unsigned handle) const{return images.at(handle).gp;}
    // The caller supplies the guest thread options and waits through the
    // shared kernel. A pending start/stop keeps its library resident.
    // Whether the module exports module_start (start) or module_stop; a library without one
    // changes state with status 0 and no thread.
    bool has_lifecycle(unsigned handle,bool start) const;
    void begin(unsigned handle,bool start,unsigned priority,unsigned stack,unsigned attributes,
               unsigned argument_size=0,unsigned argument=0);
    std::optional<int> finish(unsigned handle);
    // True once the pending start/stop thread has exited; does not retire it.
    bool transition_done(unsigned handle) const;
    Kernel::StartThread start_thread(unsigned id) const{return module_start_thread(kernel.memory,images.at(id).variables);}
private:
    struct Image {
        void* native{};
        std::string name;
        unsigned base{},size{},entry{},gp{},thread{},block{};
        unsigned short attributes{};
        bool started{},savedata_crypto{},main{};
        std::vector<std::pair<unsigned,unsigned>> guards;
        std::vector<PrxFunction> exports,variables;
        std::set<unsigned> providers;
        std::vector<psprecomp::PspImport> imports;
    };
    Kernel& kernel;
    std::map<unsigned,Image> images;
    void retire(unsigned handle);
    std::map<std::string,AotArtifact> firmware;
    std::function<unsigned()> pending;
};
}
