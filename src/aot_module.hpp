#pragma once
#include "psp_modules.hpp"
#include "psprecomp/common.hpp"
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
// model_suffix selects the profile's variants, e.g. "_01g" for PSP-1000 and "_02g" for PSP-2000.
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
    // Functions of those libraries that still run the original.
    std::set<unsigned> main_firmware_nids;
    void bind_firmware(UtilityModules& services,DeviceServices& devices,std::multimap<std::string,AotArtifact> files,
                       std::function<std::string(std::string_view)> disc_digest={},
                       std::function<void()> savedata_probe={});
    bool service_request();
    std::set<std::pair<std::string,unsigned>> unresolved() const;
    unsigned entry(unsigned handle) const;
    // A translated code address of the image: its entry, or its first exported function.
    unsigned code_address(unsigned handle) const;
    unsigned global_pointer(unsigned handle) const{return images.at(handle).gp;}
    // Libraries whose variables the module imports and no resident module exports yet.
    std::set<std::string> waiting(unsigned handle) const;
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
    struct Variable {
        struct Site {unsigned address,kind,original;};
        std::string library;
        unsigned nid;
        std::vector<Site> sites;
        unsigned provider;
    };
    struct Image {
        void* native{};
        std::string name;
        unsigned base{},size{},entry{},gp{},thread{},block{};
        unsigned short attributes{},version{};
        std::vector<std::pair<unsigned,unsigned>> segments;
        bool started{},savedata_crypto{},main{};
        std::vector<std::pair<unsigned,unsigned>> guards;
        std::vector<PrxFunction> exports,variables;
        std::vector<Variable> imported;
        // loadcore+0x3178 keeps an import library with attribute 8 waiting until a module registers it.
        std::set<std::string> weak;
        std::vector<psprecomp::PspImport> imports;
    };
    Kernel& kernel;
    std::map<unsigned,Image> images;
    void retire(unsigned handle);
    void bind_variables(Image& image);
    void release_variables(unsigned provider);
    void write_variable(const Image& image,const Variable& variable,std::optional<unsigned> target);
    // A flash path may be prepared at several bases: the firmware places it by the memory a plugin has free.
    std::multimap<std::string,AotArtifact> firmware;
    // The path's first artifact in the requested partition (0: any) whose range is free, or its first there.
    const AotArtifact* prepared(const std::string& path,unsigned partition) const;
    // True when no free user block could hold the path's module, so the original load fails too.
    bool out_of_memory(const std::string& path,unsigned partition) const;
    std::function<unsigned()> pending;
};
}
