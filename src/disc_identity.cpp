#include "disc_identity.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
#include <bit>
#include <cstring>
#endif

namespace pspnative {
namespace {
std::array<std::uint8_t,32> sha256(std::span<const std::uint8_t> bytes) {
    std::array<std::uint8_t,32> hash{};
#ifdef _WIN32
    if (bytes.size()>ULONG_MAX || BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(bytes.data()),static_cast<ULONG>(bytes.size()),hash.data(),32)<0)
        throw std::runtime_error("Cannot hash the original PSP executable");
#else
    // FIPS 180-4, over whole buffers.
    static constexpr std::uint32_t k[64]{
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,
        0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,
        0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,
        0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,
        0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,
        0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    std::uint32_t h[8]{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    auto block=[&](const std::uint8_t* data) {
        std::uint32_t w[64],v[8];
        for (unsigned i=0;i<16;++i) w[i]=std::uint32_t(data[4*i])<<24|std::uint32_t(data[4*i+1])<<16|std::uint32_t(data[4*i+2])<<8|data[4*i+3];
        for (unsigned i=16;i<64;++i)
            w[i]=w[i-16]+w[i-7]+(std::rotr(w[i-15],7)^std::rotr(w[i-15],18)^(w[i-15]>>3))+(std::rotr(w[i-2],17)^std::rotr(w[i-2],19)^(w[i-2]>>10));
        std::memcpy(v,h,sizeof v);
        for (unsigned i=0;i<64;++i) {
            const auto a=v[7]+(std::rotr(v[4],6)^std::rotr(v[4],11)^std::rotr(v[4],25))+((v[4]&v[5])^(~v[4]&v[6]))+k[i]+w[i];
            const auto b=(std::rotr(v[0],2)^std::rotr(v[0],13)^std::rotr(v[0],22))+((v[0]&v[1])^(v[0]&v[2])^(v[1]&v[2]));
            v[7]=v[6];v[6]=v[5];v[5]=v[4];v[4]=v[3]+a;v[3]=v[2];v[2]=v[1];v[1]=v[0];v[0]=a+b;
        }
        for (unsigned i=0;i<8;++i) h[i]+=v[i];
    };
    std::size_t at=0;
    for (;bytes.size()-at>=64;at+=64) block(bytes.data()+at);
    std::uint8_t tail[128]{};
    const auto rest=bytes.size()-at,length=rest<56?std::size_t{64}:std::size_t{128};
    std::copy(bytes.begin()+static_cast<std::ptrdiff_t>(at),bytes.end(),tail);
    tail[rest]=0x80;
    for (unsigned i=0;i<8;++i) tail[length-1-i]=static_cast<std::uint8_t>(std::uint64_t(bytes.size())*8>>(8*i));
    for (std::size_t i=0;i<length;i+=64) block(tail+i);
    for (unsigned i=0;i<32;++i) hash[i]=static_cast<std::uint8_t>(h[i/4]>>(24-8*(i%4)));
#endif
    return hash;
}
}
std::string module_digest(std::span<const std::uint8_t> bytes) {
    const auto hash=sha256(bytes);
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
