#include "disc_identity.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace pspnative {
std::string module_digest(std::span<std::uint8_t> bytes) {
    std::array<std::uint8_t,32> hash{};
    if (bytes.size()>ULONG_MAX || BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,bytes.data(),static_cast<ULONG>(bytes.size()),hash.data(),32)<0)
        throw std::runtime_error("Cannot hash the original PSP executable");
    std::string digest;
    for (const auto byte:hash) {digest+="0123456789abcdef"[byte>>4];digest+="0123456789abcdef"[byte&15];}
    return digest;
}
bool disc_contains_module(Content& disc, std::span<const std::uint8_t> elf, std::string_view source_sha256) {
    for (std::size_t i=0;i<disc.entries().size();++i) {
        const auto& entry=disc.entries()[i];
        const auto format=disc.format(entry);
        const bool encrypted=!source_sha256.empty();
        if (encrypted) {
            if (format!="encrypted_or_compressed_psp" || entry.size>64*1024*1024) continue;
        } else if (entry.size!=elf.size() || format!="elf") continue;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(entry.size));
        if (disc.read_entry(i,0,bytes)!=bytes.size()) continue;
        if (!encrypted) {
            if (std::equal(bytes.begin(),bytes.end(),elf.begin(),elf.end())) return true;
        } else if (module_digest(bytes)==source_sha256) return true;
    }
    return false;
}
}
