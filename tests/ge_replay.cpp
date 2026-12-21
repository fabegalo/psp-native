// Replays local GE list captures (PSP_NATIVE_GE_CAPTURE) after restoring their inputs and reports host time, counters
// and a digest of the resulting VRAM and RAM, so GE paths and lane counts can be compared on real lists.
// usage: ge_replay [--lanes N] [--threaded] [--raster-memory direct|checked] [--repeat R] [--allow-vram-difference] [--watch-vram BYTE_OFFSET] files...
// Each run starts from the VRAM captured before the list; session_vram tells whether it ends with the VRAM the session had.
// Only use --allow-vram-difference for an intentional diagnostic comparison. Counters must still match.
// PSP_NATIVE_GE_READS selects checked or direct reads as in a session.
#include "fixture_elf.hpp"
#include "psp_ge.hpp"
#include "psp_cost.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>
#include <cstring>
#include <span>
#include <optional>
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
    std::vector<pspnative::GeServices::ReplayCommand> trace;
};
CaptureFile load(const std::string& path,std::size_t vram_size,std::size_t ram_size){
    std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("cannot open "+path);
    std::uint32_t header[5]{};
    if(!in.read(reinterpret_cast<char*>(header),sizeof header))throw std::runtime_error("truncated header "+path);
    if(header[0]!=0x50414347u||(header[1]!=1u&&header[1]!=2u)||header[2]!=sizeof(pspnative::GeServices::ReplayState))throw std::runtime_error("unsupported capture "+path);
    if(header[3]!=vram_size||header[4]!=ram_size)throw std::runtime_error("capture memory size differs from replay console: "+path);
    CaptureFile c;in.read(reinterpret_cast<char*>(&c.state),sizeof c.state);in.read(reinterpret_cast<char*>(c.counters.data()),sizeof c.counters);
    if(header[1]==2u&&c.counters[0]>pspnative::GeServices::max_replay_commands)
        throw std::runtime_error("GE capture exceeds command limit "+path);
    c.vram_start.resize(header[3]);c.vram_end.resize(header[3]);c.ram.resize(header[4]);
    in.read(reinterpret_cast<char*>(c.vram_start.data()),header[3]);in.read(reinterpret_cast<char*>(c.vram_end.data()),header[3]);in.read(reinterpret_cast<char*>(c.ram.data()),header[4]);
    if(!in)throw std::runtime_error("truncated capture "+path);
    if(header[1]==2u){
        const auto start=in.tellg();
        in.seekg(0,std::ios::end);
        const auto size=in.tellg()-start;
        constexpr std::streamoff stride=sizeof(pspnative::GeServices::ReplayCommand);
        if(!in||size<=0||size%stride||std::uint64_t(size/stride)!=c.counters[0])
            throw std::runtime_error("invalid capture command stream size "+path);
        in.seekg(start);
        c.trace.resize(std::size_t(size/stride));
        if(!in.read(reinterpret_cast<char*>(c.trace.data()),size))throw std::runtime_error("truncated command stream "+path);
    }
    if(in.peek()!=std::char_traits<char>::eof())throw std::runtime_error("unexpected trailing capture data "+path);
    return c;
}
unsigned number(std::string_view text,const char* option,bool allow_zero=false){
    unsigned n=0;
    const auto end=text.data()+text.size();
    auto result=std::from_chars(text.data(),end,n);
    if(result.ec!=std::errc{}||result.ptr!=end||(!allow_zero&&!n))throw std::runtime_error(std::string("invalid ")+option);
    return n;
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
        unsigned lanes=1,repeat=1;bool threaded=false,direct=false,allow_difference=false;std::vector<std::string> files;
        std::optional<unsigned> watch;
        for(int i=1;i<argc;++i){
            const std::string a=argv[i];
            if(a=="--lanes"&&i+1<argc)lanes=number(argv[++i],"--lanes");
            else if(a=="--watch-vram"&&i+1<argc)watch=number(argv[++i],"--watch-vram",true);
            else if(a=="--threaded")threaded=true;
            else if(a=="--allow-vram-difference")allow_difference=true;
            else if(a=="--raster-memory"&&i+1<argc){
                const std::string_view mode=argv[++i];
                if(mode!="direct"&&mode!="checked")throw std::runtime_error("invalid --raster-memory");
                direct=mode=="direct";
            }
            else if(a=="--repeat"&&i+1<argc)repeat=number(argv[++i],"--repeat");
            else if(a.starts_with("--"))throw std::runtime_error("invalid or incomplete option "+a);
            else files.push_back(a);
        }
        if(watch&&(threaded||lanes!=1))throw std::runtime_error("--watch-vram requires synchronous single-lane replay");
        if(lanes>8)throw std::runtime_error("--lanes exceeds the GE limit of 8");
        if(files.empty())throw std::runtime_error("expected at least one GE capture");
        unsigned differences=0;
        double total_wall=0,total_cpu=0;std::uint64_t combined=1469598103934665603ull;
        // One console and GE for every run, as in a session: each run reloads the captured memory (the fixture module's
        // few code bytes excepted) and GE state before its list.
        psprecomp::Runtime runtime;auto& memory=runtime.memory();
        if(watch&&*watch>=memory.vram_bytes().size())throw std::runtime_error("--watch-vram outside physical VRAM");
        auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(memory);runtime.register_function(0x08804000,&entry,"entry");
        memory.enable_data_cache();pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"replay");
        pspnative::GeServices ge(kernel,direct,lanes,threaded);
        // RAM pages the replay console holds as code (fixture module, kernel stubs) keep their bytes; the GE reads none.
        std::vector<bool> code_page;
        for(const auto& file:files){
            const auto capture=load(file,memory.vram_bytes().size(),memory.size());
            for(unsigned r=0;r<repeat;++r){
                const bool first=code_page.empty();if(first)code_page.assign(capture.ram.size()/4096,false);
                for(std::size_t page=0;page<code_page.size();++page){
                    if(code_page[page])continue;
                    try{memory.device_copy_in(0x08000000+unsigned(page*4096),std::span(capture.ram).subspan(page*4096,4096));}
                    catch(const psprecomp::Error&){if(!first)throw;code_page[page]=true;}
                }
                if(first&&r==0)std::cout<<"replay console code pages kept: "<<std::count(code_page.begin(),code_page.end(),true)<<'\n';
                memory.device_copy_in(0x04000000,capture.vram_start);
                ge.restore(capture.state,capture.trace);
                const std::array<std::uint64_t,6> before{ge.commands,ge.draws,ge.triangles,ge.pixels,ge.colored_pixels,ge.fragment_inputs};
                auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;cpu.gpr[4]=capture.state.pc;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;
                const auto costs0=ge.thread_costs();const double cpu0=cpu_seconds();const auto t0=std::chrono::steady_clock::now();
                runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);
                if(watch){
                    // Physical byte offset, independent of address translation or framebuffer format.
                    // Stepping changes batching, so the ordinary counters and VRAM checks still apply.
                    auto previous=memory.vram_bytes()[*watch];
                    std::cout<<"watch_vram="<<*watch<<" initial="<<unsigned(previous)<<" expected="<<unsigned(capture.vram_end[*watch])<<" mode=single-step\n";
                    while(ge.busy()){
                        const auto step=ge.replay_step();
                        const auto current=memory.vram_bytes()[*watch];
                        if(current==previous)continue;
                        std::cout<<"command="<<ge.commands-before[0]<<" pc="<<psprecomp::hex32(step.pc)<<" word="<<psprecomp::hex32(step.word)
                            <<" vertex="<<psprecomp::hex32(step.vertex)<<" texture="<<psprecomp::hex32(step.texture)
                            <<" before="<<unsigned(previous)<<" after="<<unsigned(current)<<'\n';
                        previous=current;
                    }
                    ge.pump();
                }else if(threaded)ge.drain();else{while(ge.busy())ge.pump();ge.pump();}
                const double wall=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count(),used=cpu_seconds()-cpu0;
                // GE is drained. Hash its physical buffers in place before restoring the next list.
                const auto& vram=memory.vram_bytes();
                const auto& ram=memory.bytes();
                const auto h=digest(ram,digest(vram));combined=(combined^h)*1099511628211ull;
                total_wall+=wall;total_cpu+=used;
                const std::array<std::uint64_t,6> counts{ge.commands-before[0],ge.draws-before[1],ge.triangles-before[2],ge.pixels-before[3],ge.colored_pixels-before[4],ge.fragment_inputs-before[5]};
                if(counts!=capture.counters){
                    std::string detail;
                    for(unsigned i=0;i<counts.size();++i)detail+=" "+std::to_string(counts[i])+"/"+std::to_string(capture.counters[i]);
                    throw std::runtime_error("replay counters differ from the captured list in "+file+" (replayed/captured commands, draws, triangles, pixels, colored, inputs:"+detail+")");
                }
                const auto first_diff=std::mismatch(vram.begin(),vram.end(),capture.vram_end.begin()).first;
                const bool matched=first_diff==vram.end();
                std::cout<<file.substr(file.find_last_of("/\\")+1)<<" run="<<r<<" ms="<<std::fixed<<std::setprecision(2)<<wall*1e3<<" mcycles="<<used*1e3
                    <<" digest="<<std::hex<<h<<std::dec<<" session_vram="<<matched<<" draws="<<counts[1]<<" triangles="<<counts[2]<<" pixels="<<counts[3]<<" inputs="<<counts[5];
                if(!capture.trace.empty())std::cout<<" recorded_word_changes="<<ge.replay_word_changes();
                if(!matched){
                    ++differences;
                    const auto offset=std::size_t(first_diff-vram.begin());
                    std::size_t changed=0,last=offset;
                    for(auto i=offset;i<vram.size();++i)if(vram[i]!=capture.vram_end[i]){++changed;last=i;}
                    std::cout<<" first_vram_offset="<<offset<<" last_vram_offset="<<last<<" changed_bytes="<<changed;
                }
                if(threaded){const auto costs=ge.thread_costs();std::cout<<" ge_ms="<<(costs[unsigned(pspnative::Cost::Ge)]-costs0[unsigned(pspnative::Cost::Ge)])/1e6<<" gewait_ms="<<(costs[unsigned(pspnative::Cost::GeWait)]-costs0[unsigned(pspnative::Cost::GeWait)])/1e6;}
                std::cout<<'\n';
            }
        }
        std::cout<<"total ms="<<std::fixed<<std::setprecision(2)<<total_wall*1e3<<" mcycles="<<total_cpu*1e3<<" combined="<<std::hex<<combined<<std::dec<<'\n';
        if(differences&&!allow_difference)
            throw std::runtime_error("session VRAM differs in "+std::to_string(differences)+" replay(s)");
        return 0;
    }catch(const std::exception& e){std::cerr<<"ge_replay: "<<e.what()<<'\n';return 1;}
}
