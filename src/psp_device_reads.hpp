#pragma once
#include "psprecomp/guest_memory.hpp"
#include <bit>
#include <cstring>

namespace pspnative {
// Live reads of the same physical storage used by DMA, with checked boundary fallback.
class DeviceReads {
public:
    DeviceReads(const psprecomp::GuestMemory& memory, bool direct):memory_(memory),direct_(direct) {}
    bool direct() const noexcept {return direct_;}
    std::uint8_t load8(unsigned address) const {return load<std::uint8_t>(address);}
    std::uint16_t load16(unsigned address) const {return load<std::uint16_t>(address);}
    std::uint32_t load32(unsigned address) const {return load<std::uint32_t>(address);}
    // Contiguous live bytes for a direct-mode run, or null when the checked path must be used.
    const std::uint8_t* pointer(unsigned address,unsigned size) const {return direct_?memory_.raw_pointer((address&0x1fffffffu)|0x40000000u,size):nullptr;}
private:
    const psprecomp::GuestMemory& memory_;
    bool direct_;
    template<class T> T load(unsigned address) const {
        if(direct_) {
            const auto* bytes=memory_.raw_pointer((address&0x1fffffffu)|0x40000000u,sizeof(T));
            if(bytes) {
                T value{};
                if constexpr(std::endian::native==std::endian::little)std::memcpy(&value,bytes,sizeof(T));
                else for(unsigned i=0;i<sizeof(T);++i)value|=T(bytes[i])<<(8*i);
                return value;
            }
        }
        if constexpr(sizeof(T)==1)return memory_.device_load8(address);
        if constexpr(sizeof(T)==2)return memory_.device_load16(address);
        if constexpr(sizeof(T)==4)return memory_.device_load32(address);
    }
};
}
