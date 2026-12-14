#pragma once
#include "psp_kernel.hpp"
#include <array>
#include <map>

namespace pspnative {
class DeviceServices {
public:
    DeviceServices(Kernel& kernel,bool disc_present);
    void savedata_kirk();
    void bind_vsh_boot();
    void load_font_registry(const psprecomp::Elf32Image& vsh);
private:
    Kernel& kernel_;
    std::array<unsigned,16> power_callbacks_{};
    unsigned power_locks_{},power_flags_{0x1000|0x80|100},umd_callback_{},umd_error_{};
    bool disc_present_{},disc_active_{};
    std::array<int,10> system_parameters_{0,0,0,1,2,0,0,0,1,1};
    unsigned impose_language_{1},impose_buttons_{1};
    unsigned registry_users_{},next_category_{1};
    std::map<unsigned,std::string> categories_;
    struct FontKey {std::string category,name;unsigned type,size,value;std::string text;};
    std::vector<FontKey> font_keys_;
    void register_registry();
    unsigned umd_state() const;
};
}
