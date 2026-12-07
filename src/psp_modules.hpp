#pragma once
#include "psp_kernel.hpp"
#include <map>

namespace pspnative {
class UtilityModules {
public:
    explicit UtilityModules(Kernel& kernel);
    void provide(unsigned id,std::string name,std::function<void()> load,std::function<void()> unload);
    bool loaded(unsigned id) const;
private:
    struct Module {std::string name;std::function<void()> load,unload;bool resident{};};
    Kernel& kernel_;
    std::map<unsigned,Module> modules_;
};
}
