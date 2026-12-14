#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <stdexcept>
#include <filesystem>
#include <fstream>

namespace pspnative {
// Opt-in bounded stereo S16LE taps. Each tap has a single writer. Use a new
// directory for each run. Mono sources are duplicated, never summed.
class PcmTrace {
    using Clock=std::chrono::steady_clock;
    std::ofstream file;
    std::array<std::int16_t,4096> chunk{};
    std::string label;
    unsigned used{},frames{};
    static const auto* directory(){
#ifdef _WIN32
        return _wgetenv(L"PSP_NATIVE_PCM_TRACE_DIR");
#else
        return std::getenv("PSP_NATIVE_PCM_TRACE_DIR");
#endif
    }
    std::uint64_t clipped{};
    static constexpr unsigned limit=44100*20;
    void flush() {
        file.write(reinterpret_cast<const char*>(chunk.data()),used*sizeof(chunk[0]));
        file.flush();
        used=0;
    }
public:
    static bool enabled() {
        static const auto dir=directory();
        if(!dir||!*dir)return false;
        static const auto delay=std::getenv("PSP_NATIVE_PCM_TRACE_START");
        static const auto start=Clock::now()+std::chrono::seconds(delay?std::atoi(delay):0);
        return Clock::now()>=start;
    }
    bool begin(const char* name,unsigned index=0) {
        if(frames>=limit||!enabled())return false;
        if(!file.is_open()){
            label=name+std::to_string(index);
            const auto path=std::filesystem::path(directory())/(label+".pcm");
            if(std::filesystem::exists(path))throw std::runtime_error("PCM trace needs a fresh directory");
            file.open(path,std::ios::binary);
            if(!file)throw std::runtime_error("Cannot open PCM trace");
        }
        return true;
    }
    void put(int l,int r) {
        if(frames>=limit)return;
        for(int value:{l,r}){
            clipped+=value>32767||value< -32768;
            chunk[used++]=static_cast<std::int16_t>(std::clamp(value,-32768,32767));
        }
        ++frames;
        if(used==chunk.size()||frames==limit)flush();
    }
    ~PcmTrace(){
        if(!file.is_open())return;
        if(used)flush();
        std::fprintf(stderr,"PCM tap %s frames=%u overflow=%llu complete=%d\n",
                     label.c_str(),frames,static_cast<unsigned long long>(clipped),file.good()&&frames==limit);
    }
};
}
