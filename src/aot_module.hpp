#pragma once
#include "psp_modules.hpp"
#include <filesystem>

namespace pspnative {
class DeviceServices;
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
    unsigned load(const AotArtifact& artifact);
    void unload(unsigned handle);
    unsigned resolve(std::string_view library,unsigned nid) const;
    unsigned link();
    void bind_firmware(UtilityModules& services,DeviceServices& devices,std::map<std::string,AotArtifact> files,
                       std::function<std::string(std::string_view)> disc_digest={},
                       std::function<void()> savedata_probe={});
    bool service_request();
    std::set<std::pair<std::string,unsigned>> unresolved() const;
    unsigned entry(unsigned handle) const;
    unsigned global_pointer(unsigned handle) const{return images.at(handle).gp;}
    // The caller supplies the guest thread options and waits through the
    // shared kernel. A pending start/stop keeps its library resident.
    void begin(unsigned handle,bool start,unsigned priority,unsigned stack,unsigned attributes,
               unsigned argument_size=0,unsigned argument=0);
    std::optional<int> finish(unsigned handle);
private:
    struct Image {
        void* native{};
        std::string name;
        unsigned base{},size{},entry{},gp{},thread{},block{};
        bool started{},savedata_crypto{};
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
