// Replays local GE list captures (PSP_NATIVE_GE_CAPTURE) on a fresh console per run and reports host time, counters
// and a digest of the resulting VRAM and RAM, so GE paths and lane counts can be compared on real lists.
// usage: ge_replay [--lanes N] [--threaded] [--raster-memory direct|checked] [--repeat R] files...
// Each run starts from the VRAM captured before the list; session_vram tells whether it ends with the VRAM the session had.
// PSP_NATIVE_GE_READS selects checked or direct reads as in a session.
#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include "psp_cost.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <span>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&){}
namespace {
struct CaptureFile {
    pspnative::GeServices::ReplayState state;std::array<std::uint64_t,6> counters{};
    std::vector<std::uint8_t> vram_start,vram_end,ram;
};
CaptureFile load(const std::string& path){
    std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("cannot open "+path);
    std::uint32_t header[5];in.read(reinterpret_cast<char*>(header),sizeof header);
    if(header[0]!=0x50414347u||header[1]!=1u||header[2]!=sizeof(pspnative::GeServices::ReplayState))throw std::runtime_error("unsupported capture "+path);
    CaptureFile c;in.read(reinterpret_cast<char*>(&c.state),sizeof c.state);in.read(reinterpret_cast<char*>(c.counters.data()),sizeof c.counters);
    c.vram_start.resize(header[3]);c.vram_end.resize(header[3]);c.ram.resize(header[4]);
    in.read(reinterpret_cast<char*>(c.vram_start.data()),header[3]);in.read(reinterpret_cast<char*>(c.vram_end.data()),header[3]);in.read(reinterpret_cast<char*>(c.ram.data()),header[4]);
    if(!in)throw std::runtime_error("truncated capture "+path);
    return c;
}
std::uint64_t digest(const std::vector<std::uint8_t>& bytes,std::uint64_t h=1469598103934665603ull){for(auto b:bytes)h=(h^b)*1099511628211ull;return h;}
double cpu_seconds(){
#ifdef _WIN32
    // Cycles of every thread of the process (exact, unlike the 15.6 ms ticks of process times), in units of 1e9.
    ULONG64 cycles{};QueryProcessCycleTime(GetCurrentProcess(),&cycles);return double(cycles)/1e9;
#else
    return 0;
#endif
}
}
int main(int argc,char** argv){
    try{
        unsigned lanes=1,repeat=1;bool threaded=false,direct=false;std::vector<std::string> files;
        for(int i=1;i<argc;++i){
            const std::string a=argv[i];
            if(a=="--lanes"&&i+1<argc)lanes=std::stoul(argv[++i]);
            else if(a=="--threaded")threaded=true;
            else if(a=="--raster-memory"&&i+1<argc)direct=std::string(argv[++i])=="direct";
            else if(a=="--repeat"&&i+1<argc)repeat=std::stoul(argv[++i]);
            else files.push_back(a);
        }
        double total_wall=0,total_cpu=0;std::uint64_t combined=1469598103934665603ull;
        // One console and GE for every run, as in a session: each run reloads the captured memory (the fixture module's
        // few code bytes excepted) and GE state before its list.
        psprecomp::Runtime runtime;auto& memory=runtime.memory();
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(memory);runtime.register_function(0x08804000,&entry,"entry");
        memory.enable_data_cache();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"replay");
        pspnative::GeServices ge(kernel,direct,lanes,threaded);
        // RAM pages the replay console holds as code (fixture module, kernel stubs) keep their bytes; the GE reads none.
        std::vector<bool> code_page;
        for(const auto& file:files){
            const auto capture=load(file);
            if(memory.size()!=capture.ram.size())throw std::runtime_error("capture RAM size differs from the replay console");
            for(unsigned r=0;r<repeat;++r){
                const bool first=code_page.empty();if(first)code_page.assign(capture.ram.size()/4096,false);
                for(std::size_t page=0;page<code_page.size();++page){
                    if(code_page[page])continue;
                    try{memory.device_copy_in(0x08000000+unsigned(page*4096),std::span(capture.ram).subspan(page*4096,4096));}
                    catch(const psprecomp::Error&){if(!first)throw;code_page[page]=true;}
                }
                if(first&&r==0)std::cout<<"replay console code pages kept: "<<std::count(code_page.begin(),code_page.end(),true)<<'\n';
                memory.device_copy_in(0x04000000,capture.vram_start);
                ge.restore(capture.state);
                const std::array<std::uint64_t,6> before{ge.commands,ge.draws,ge.triangles,ge.pixels,ge.colored_pixels,ge.fragment_inputs};
                auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=capture.state.pc;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
                const auto costs0=ge.thread_costs();const double cpu0=cpu_seconds();const auto t0=std::chrono::steady_clock::now();
                runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);if(threaded)ge.drain();else{while(ge.busy())ge.pump();ge.pump();}
                const double wall=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count(),used=cpu_seconds()-cpu0;
                std::vector<std::uint8_t> vram(memory.vram_bytes()),ram(memory.size());memory.device_copy_out(0x08000000,ram);
                const auto h=digest(ram,digest(vram));combined=(combined^h)*1099511628211ull;
                total_wall+=wall;total_cpu+=used;
                const std::array<std::uint64_t,6> counts{ge.commands-before[0],ge.draws-before[1],ge.triangles-before[2],ge.pixels-before[3],ge.colored_pixels-before[4],ge.fragment_inputs-before[5]};
                if(counts!=capture.counters)throw std::runtime_error("replay counters differ from the captured list in "+file);
                std::cout<<file.substr(file.find_last_of("/\\")+1)<<" run="<<r<<" ms="<<std::fixed<<std::setprecision(2)<<wall*1e3<<" mcycles="<<used*1e3
                    <<" digest="<<std::hex<<h<<std::dec<<" session_vram="<<(vram==capture.vram_end)<<" draws="<<counts[1]<<" triangles="<<counts[2]<<" pixels="<<counts[3]<<" inputs="<<counts[5];
                if(threaded){const auto costs=ge.thread_costs();std::cout<<" ge_ms="<<(costs[unsigned(pspnative::Cost::Ge)]-costs0[unsigned(pspnative::Cost::Ge)])/1e6<<" gewait_ms="<<(costs[unsigned(pspnative::Cost::GeWait)]-costs0[unsigned(pspnative::Cost::GeWait)])/1e6;}
                std::cout<<'\n';
            }
        }
        std::cout<<"total ms="<<std::fixed<<std::setprecision(2)<<total_wall*1e3<<" mcycles="<<total_cpu*1e3<<" combined="<<std::hex<<combined<<std::dec<<'\n';
        return 0;
    }catch(const std::exception& e){std::cerr<<"ge_replay: "<<e.what()<<'\n';return 1;}
}
