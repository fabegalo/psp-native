#include "aot_module.hpp"
#include <algorithm>
#include "fixture_elf.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/sha256.hpp"
#include "psp_devices.hpp"
#include "psp_ge.hpp"
#include "psp_storage.hpp"
#include "psp_media.hpp"
#include "psp_mpeg.hpp"
#include "psp_sas.hpp"
#ifdef _WIN32
#ifdef _MSC_VER
// Unoptimized AOT units have large native frames. Reserve the same order
// of stack space as on Linux for the default 48 chained guest calls.
#pragma comment(linker, "/STACK:8388608")
#endif
#include "psp_achievements.hpp"
#include "verified_exchange.hpp"
#define NOMINMAX
#include <windows.h>
#endif
#include "disc_identity.hpp"
#include "host_env.hpp"
#include "host_window.hpp"
#include "psp_audio.hpp"
#include "psp_controls.hpp"
#include "psp_display.hpp"
#include <array>
#include <charconv>
#include <cstdio>
#include <utility>
#include <chrono>
#include <fstream>
#include <future>
#include <memory>
#include <iostream>
#include <span>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace {
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
constexpr bool session_finished(std::string_view reason){
    return reason=="Host requested close"||reason=="VSH probe duration reached";
}
static_assert(session_finished("Host requested close")&&session_finished("VSH probe duration reached"));
static_assert(!session_finished("PRX probe timeout")&&!session_finished("AOT_MISS"));
// GE execution, raster lanes and memory as psp.py passes them; without them, threaded with one checked lane.
struct GeOptions{bool direct=false,threaded=true;unsigned lanes=1;};
GeOptions ge_options(){
    GeOptions options;
    if(const auto* text=std::getenv("PSP_NATIVE_RASTER_MEMORY"))options.direct=std::string_view(text)=="direct";
    if(const auto* text=std::getenv("PSP_NATIVE_RASTER_THREADS"))options.lanes=std::clamp(static_cast<unsigned>(std::stoul(text)),1u,8u);
    if(const auto* text=std::getenv("PSP_NATIVE_GE_EXECUTION"))options.threaded=std::string_view(text)!="sync";
    return options;
}
#ifdef _WIN32
// chnnlsv's savedata KIRK commands, passed to the registered local reference (A16): the disposable roundtrip
// and, since 2026-12-21, game sessions. Only the key slots chnnlsv 6.61 itself passes are accepted: its
// header and PARAM.SFO MAC encryption (4: 0x3-0x5, 0xC-0xE, 0x10-0x12), their decryption (7: 0x4, 0xE, 0x12),
// the save data keystreams (7: 0x53, 0x57, 0x64) and the console-fuse key (5/8: 0x100).
void reference_request(pspnative::Kernel& kernel){
    const auto out=kernel.arg(0),capacity=kernel.arg(1),in=kernel.arg(2);
    const auto length=kernel.arg(3),cmd=kernel.arg(4);
    auto& mem=kernel.memory;
    require(in==out&&!(in&3)&&mem.canonical(in)>=0x08000000&&
            length>=36&&length<=4116&&mem.contains(in,length),"Unexpected KIRK reference range");
    const auto size=mem.load32(in+16),slot=mem.load32(in+12);
    std::cout<<"Reference KIRK "<<cmd<<" slot="<<slot<<" bytes="<<size
             <<" input="<<length<<" output="<<capacity<<std::endl;
    const bool encrypt=cmd==4||cmd==5;
    const bool allowed=(cmd==4&&(slot==0x3||slot==0x4||slot==0x5||slot==0xC||slot==0xD||slot==0xE||
                                 slot==0x10||slot==0x11||slot==0x12))||
        (cmd==7&&(slot==0x4||slot==0xE||slot==0x12||slot==0x53||slot==0x57||slot==0x64))||
        ((cmd==5||cmd==8)&&slot==0x100);
    require(allowed&&size==length-20&&size%16==0&&mem.load32(in)==(encrypt?4:5)&&
            (capacity==length||(!encrypt&&capacity==size)),"Unexpected KIRK reference header");
    const auto written=encrypt?length:size;
    const auto* tool=_wgetenv(L"PSP_NATIVE_SAVEDATA_TOOL");const auto* pin=std::getenv("PSP_NATIVE_SAVEDATA_SHA256");
    // The helper runs as its own process (tens of milliseconds each, about 150 requests per save), so the
    // calling thread waits for it as for the KIRK device while audio and the dialog's other threads run on.
    auto exchange=std::make_shared<std::future<std::vector<std::uint8_t>>>(std::async(std::launch::async,
        [tool=std::wstring(tool?tool:L""),pin=std::string(pin?pin:""),input=[&]{
            std::vector<std::uint8_t> bytes(length);mem.copy_out(in,bytes);return bytes;}(),
         length,written,parameters=std::to_wstring(cmd)+L" "+std::to_wstring(size)]() mutable{
            std::vector<std::uint8_t> output(written);
            pspnative::host::verified_exchange(tool.empty()?nullptr:tool.c_str(),pin.empty()?nullptr:pin.c_str(),
                length,parameters,[&](auto* data){std::copy(input.begin(),input.end(),data);},
                [&](auto* data){std::copy(data,data+written,output.begin());});
            SecureZeroMemory(input.data(),input.size());
            return output;
        }));
    auto complete=[&kernel,exchange,out,written]()->std::optional<unsigned>{
        if(exchange->wait_for(std::chrono::seconds(0))!=std::future_status::ready)return {};
        auto data=exchange->get();
        kernel.memory.dcache_range(out,written,true,true);
        kernel.memory.device_copy_in(out,{data.data(),written});
        SecureZeroMemory(data.data(),data.size());
        return 0u;
    };
    if(kernel.interrupts_enabled&&kernel.dispatch_enabled()){kernel.wait_device(std::move(complete));return;}
    exchange->wait();kernel.result(*complete());
}
// A host fault ends the session with its code, location and unwound callers as module+offset, then the
// default handling, so a crash is reported instead of ending the run silently.
std::string host_location(DWORD64 address){
    HMODULE module{};char name[MAX_PATH]="?";
    if(GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(address),&module))GetModuleFileNameA(module,name,MAX_PATH);
    const std::string path(name);
    char offset[32];std::snprintf(offset,sizeof offset,"+0x%llX",static_cast<unsigned long long>(address-reinterpret_cast<DWORD64>(module)));
    return path.substr(path.find_last_of("\\/")+1)+offset;
}
LONG WINAPI report_host_fault(EXCEPTION_POINTERS* fault){
    const auto& record=*fault->ExceptionRecord;
    std::fprintf(stderr,"Host exception 0x%08lX at %s",record.ExceptionCode,host_location(fault->ContextRecord->Rip).c_str());
    if(record.ExceptionCode==EXCEPTION_ACCESS_VIOLATION&&record.NumberParameters>=2)
        std::fprintf(stderr," (%s 0x%llX)",record.ExceptionInformation[0]==1?"write":record.ExceptionInformation[0]==8?"execute":"read",
                     static_cast<unsigned long long>(record.ExceptionInformation[1]));
    std::fprintf(stderr,"\n");
    CONTEXT context=*fault->ContextRecord;
    for(int depth=0;depth<24&&context.Rip;++depth){
        DWORD64 base{};
        if(auto* function=RtlLookupFunctionEntry(context.Rip,&base,nullptr)){
            void* handler{};DWORD64 frame{};
            RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,context.Rip,function,&context,&handler,&frame,nullptr);
        }else{context.Rip=*reinterpret_cast<DWORD64*>(context.Rsp);context.Rsp+=8;}
        if(context.Rip)std::fprintf(stderr,"  from %s\n",host_location(context.Rip).c_str());
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif
template<class F> void reject(F f){
    try{f();}catch(const psprecomp::Error&){return;}
    throw std::runtime_error("Invalid AOT input accepted");
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
    SetUnhandledExceptionFilter(report_host_fault);
#else
int main(int argc,char** argv){
#endif
    try{
        using namespace pspnative;
        const bool cycle=argc>1&&std::filesystem::path(argv[1])=="--cycle";
        const bool save=argc>1&&std::filesystem::path(argv[1])=="--list-save";
        const bool reload=argc>1&&std::filesystem::path(argv[1])=="--list-load";
        const bool savedata=save||reload||(argc>1&&std::filesystem::path(argv[1])=="--savedata");
        const bool vsh=argc>1&&std::filesystem::path(argv[1])=="--start-vsh";
        const bool start=vsh||savedata||cycle||(argc>1&&std::filesystem::path(argv[1])=="--start");
        // --resident N: the first N images coexist; every later one is an XMB plugin that shares its base with
        // others, so it registers and retires beside them with only the plugins whose variables it imports.
        const bool resident=argc>2&&std::filesystem::path(argv[1])=="--resident";
        int first_arg=vsh?4:start||resident?3:1;
        std::filesystem::path guest;
        unsigned base=psprecomp::kDefaultPspUserLoadBase;
        if(argc>first_arg+3&&std::filesystem::path(argv[first_arg])=="--guest"){
            guest=argv[first_arg+1];
            require(psprecomp::sha256_file(guest)==std::filesystem::path(argv[first_arg+2]).string(),"Guest source mismatch");
            base=static_cast<unsigned>(std::stoul(std::filesystem::path(argv[first_arg+3]).string(),nullptr,0));
            first_arg+=4;
        }
        const int sfo=first_arg;
        if(savedata){
            require(argc>first_arg+10&&std::filesystem::path(argv[first_arg])=="--sfo","Expected SFO metadata and isolated storage");
            first_arg+=10;
        }
        // The modules come in a UTF-8 file, one field per line: a whole XMB set exceeds a Windows command line.
        if(argc!=first_arg+2||std::filesystem::path(argv[first_arg])!="--modules")throw std::runtime_error("Expected --modules and its list");
        std::vector<AotArtifact> artifacts;
        std::ifstream list(std::filesystem::path(argv[first_arg+1]),std::ios::binary);
        for(std::string field[5];std::getline(list,field[0]);){
            for(unsigned i=1;i<5;++i)if(!std::getline(list,field[i]))
                throw std::runtime_error("Expected PRX, library, source hash, library hash and base per module");
            const auto path=[](const std::string& text){return std::filesystem::path(std::u8string(text.begin(),text.end()));};
            artifacts.push_back({path(field[0]),path(field[1]),field[2],field[3],static_cast<unsigned>(std::stoul(field[4],nullptr,0))});
        }
        require(!artifacts.empty(),"Empty module list");
        // Session supervisor state that survives LoadExec reboots: the host window, the UMD in the drive,
        // the console state on disk and the offline-prepared modules. Every boot gets a fresh Runtime
        // (RAM), Kernel and device services, as the original reboot reloads the kernel and clears memory.
        const auto& profile=selected_profile();
        std::optional<HostWindow> host_window;
        std::optional<Content> drive;
        const auto disc_path=vsh?host::env_path("PSP_NATIVE_VSH_UMD"):std::filesystem::path{};
        const bool umd=!disc_path.empty();

        std::optional<Kernel::LoadExecRequest> pending_exec;
        std::vector<std::uint8_t> vshmain_arguments,carried_game_info;
        // One host deadline spans all LoadExec generations. An interactive session opts out explicitly.
        unsigned session_seconds=20;
        if(const char* text=vsh?std::getenv("PSP_NATIVE_VSH_SECONDS"):nullptr){
            const auto end=text+std::string_view(text).size();
            const auto parsed=std::from_chars(text,end,session_seconds);
            require(parsed.ec==std::errc{}&&parsed.ptr==end&&session_seconds<=3600,
                    "PSP_NATIVE_VSH_SECONDS must be 0-3600");
        }
        using Clock=std::chrono::steady_clock;
        const auto session_end=session_seconds?Clock::now()+std::chrono::seconds(session_seconds):Clock::time_point::max();
        // The game boot after sceKernelLoadExecVSHDisc: a fresh RAM, kernel and services, the UMD still in
        // the drive, the console's flash1/ms0/IdStorage, and the game's offline-prepared module (scripts/psp.py
        // passes its artifact and the hash of the original module on the disc). Returns -1 after ExitGame.
        // scripts/psp.py: image|library|source hash|library hash|base|hash of the original module on the disc.
        auto game_fields=[]{
            std::vector<std::string> fields;
            const char* spec=std::getenv("PSP_NATIVE_VSH_GAME");
            if(!spec)return fields;
            for(std::string_view rest=spec;;){const auto bar=rest.find('|');fields.emplace_back(rest.substr(0,bar));if(bar==rest.npos)break;rest.remove_prefix(bar+1);}
            require(fields.size()==6&&fields[5].size()==64,"Invalid PSP_NATIVE_VSH_GAME");
            return fields;
        };
        if(umd){
            require(!game_fields().empty(),"Prepare the disc before inserting it");
            drive.emplace(disc_path);
        }
        const auto initial_artifacts=artifacts;
        auto game_generation=[&](const Kernel::LoadExecRequest& request)->int{
            require(vsh&&drive&&host_window,"LoadExec outside a VSH session with a UMD");
            require(request.api==0x120,"Only sceKernelLoadExecVSHDisc is modelled");
            const auto fields=game_fields();
            if(fields.empty())throw std::runtime_error("LoadExec needs the game's prepared module (scripts/psp.py --umd)");
            const AotArtifact artifact{fields[0],fields[1],fields[2],fields[3],static_cast<unsigned>(std::stoul(fields[4],nullptr,0))};
            // The module LoadExec names must be the original the offline preparation decrypted.
            auto folded=request.path;for(auto& c:folded)c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            require(folded.starts_with("DISC0:/"),"LoadExec module outside the disc");
            const auto* entry=drive->find_entry(request.path.substr(7));
            require(entry&&!entry->directory&&entry->size<=64*1024*1024,"LoadExec module missing from the disc");
            std::vector<std::uint8_t> original(entry->size);
            require(drive->read_entry(*entry,0,original)==original.size(),"Short LoadExec module read");
            require(module_digest(original)==fields[5],"The disc module differs from the prepared game");
            std::vector<std::uint8_t>().swap(original);
            psprecomp::Runtime runtime(profile.ram_size,profile.edram_size);
            const auto image=psprecomp::Elf32Image::from_file(artifact.image);
            runtime.memory().enable_data_cache();
            Kernel kernel(runtime,image,artifact.base,profile);
            kernel.game_info_seed=request.game_info;
            const auto flash=std::filesystem::canonical(initial_artifacts[std::stoul(std::filesystem::path(argv[2]).string())-1].image).parent_path().parent_path().parent_path();
            const auto state=std::filesystem::path(argv[3]);
            StorageServices storage(kernel,&*drive,state/"ms0");
            storage.mount_flash(flash);
            storage.mount_flash1(flash.parent_path()/"F1",state/"flash1");
            UtilityModules services(kernel);
            MediaServices media(kernel,services);
            SasServices sas(kernel,services);
            MpegServices mpeg(kernel,services);
            DeviceServices devices(kernel,true);
            DriverServices drivers(kernel);
            devices.bind_game_boot();
            if(const char* idstorage=std::getenv("PSP_NATIVE_IDSTORAGE")){
                std::map<unsigned,std::vector<std::uint8_t>> leaves;
                for(const auto& leaf:std::filesystem::directory_iterator(idstorage)){
                    const auto name=leaf.path().filename().string();
                    if(name=="manifest.json")continue;
                    require(leaf.is_regular_file()&&name.size()==8&&name.ends_with(".bin"),"Unexpected IdStorage entry");
                    std::ifstream stream(leaf.path(),std::ios::binary);
                    leaves[static_cast<unsigned>(std::stoul(name.substr(0,4),nullptr,16))]=std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),{});
                }
                devices.load_idstorage(std::move(leaves));
            }else if(const char* region=std::getenv("PSP_NATIVE_CONSOLE_REGION"))devices.configure_region(region);
            const std::function<std::string(std::string_view)> disc_digest=[&](std::string_view path)->std::string{
                const auto* prx=drive->find_entry(path);
                if(!prx||prx->directory)return {};
                if(prx->size>64*1024)throw psprecomp::Error("Unsupported disc PRX size");
                std::vector<std::uint8_t> bytes(prx->size);
                if(drive->read_entry(*prx,0,bytes)!=bytes.size())throw psprecomp::Error("Short PRX read");
                return module_digest(bytes);
            };
            services.bind_disc(disc_digest);
            services.bind_disc_descriptors([&](unsigned fd)->std::string{
                const auto bytes=storage.disc_module(fd);
                return bytes?module_digest(*bytes):std::string{};
            });
            AudioServices audio(kernel);
            HostWindow& window=*host_window;
            ControllerServices controller(kernel,window);
            DisplayServices display(kernel,window);
            // The reboot reloads display_01g as a boot module in mode 0: a game's movies show before it sets a mode.
            display.boot_mode();
            const auto options=ge_options();
            GeServices ge(kernel,options.direct,options.lanes,options.threaded);
            AotModules modules(kernel);
            const auto main=modules.load(artifact,true);
            // Game-mode pspbtcnf entries (mode bit 0x2) with original code here: the registry and the impose
            // driver, which owns the HOME screen (flash0:/kd/resource/impose.rsc). They start before the game.
            const auto bound=bind_firmware_aliases(kernel,flash,"_"+std::string(profile.generation));
            // A12/A16: with a registered savedata reference the game's savedata requests run the original utility
            // (game-mode pspbtcnf loads it before impose), which loads chnnlsv, PAF and the dialog itself; the
            // game's other sceUtility imports stay on HLE. Without it the HLE refuses the firmware dialogs explicitly.
#ifdef _WIN32
            const bool savedata_firmware=!host::env_path("PSP_NATIVE_SAVEDATA_TOOL").empty();
#else
            const bool savedata_firmware=false;  // the reference exchange (verified_exchange.hpp) is a Windows adapter
#endif
            std::vector<std::string> game_mode{"registry.prx"};
            if(savedata_firmware)game_mode.push_back("utility.prx");
            game_mode.push_back("impose_"+std::string(profile.generation)+".prx");
            if(savedata_firmware){
                modules.main_hle_libraries.insert("sceUtility");
                // utility+0x5D74..+0x644C: the system parameters come from the registry the user edits in the XMB.
                modules.main_firmware_nids={0x45C18506,0x41E30674,0xA5DA2406,0x34B78343};
                std::multimap<std::string,AotArtifact> files;
                for(const auto& a:initial_artifacts){
                    const auto path=std::filesystem::canonical(a.image).lexically_relative(flash);
                    require(!path.empty()&&*path.begin()!="..","Firmware module outside flash0");
                    files.emplace("flash0:/"+path.generic_string(),a);
                }
                // scripts/psp.py: the modules utility loads in a game, at the game boot's bases, as
                // image|library|source hash|library hash|base entries separated by ';'. They replace the VSH placements.
                if(const char* spec=std::getenv("PSP_NATIVE_VSH_SAVEDATA"))for(std::string_view rest=spec;!rest.empty();){
                    const auto end=rest.find(';');const auto item=rest.substr(0,end);
                    std::vector<std::string> f;
                    for(std::string_view part=item;;){const auto bar=part.find('|');f.emplace_back(part.substr(0,bar));if(bar==part.npos)break;part.remove_prefix(bar+1);}
                    require(f.size()==5,"Invalid PSP_NATIVE_VSH_SAVEDATA");
                    const AotArtifact a{f[0],f[1],f[2],f[3],static_cast<unsigned>(std::stoul(f[4],nullptr,0))};
                    const auto path=std::filesystem::canonical(a.image).lexically_relative(flash);
                    require(!path.empty()&&*path.begin()!="..","Savedata firmware outside flash0");
                    files.erase("flash0:/"+path.generic_string());files.emplace("flash0:/"+path.generic_string(),a);
                    rest=end==rest.npos?std::string_view{}:rest.substr(end+1);
                }
                std::function<void()> exchange;
#ifdef _WIN32
                exchange=[&kernel]{reference_request(kernel);};
#endif
                modules.bind_firmware(services,devices,std::move(files),disc_digest,std::move(exchange));
            }
            std::vector<unsigned> firmware;
            for(const auto& name:game_mode){
                const auto found=std::find_if(initial_artifacts.begin(),initial_artifacts.end(),[&](const AotArtifact& a){return a.image.filename()==name;});
                require(found!=initial_artifacts.end(),"Game-mode firmware module missing from the prepared set");
                firmware.push_back(modules.load(*found));
            }
            const auto links=modules.link();
            std::cout<<"Game module "<<request.path<<" mapped at "<<psprecomp::hex32(artifact.base)<<" (reused AOT library, linked stubs="<<links
                     <<", unbound NIDs="<<modules.unresolved().size()<<")"<<std::endl;
            // init.prx starts the module with LoadExec's argument block; without one, its path.
            std::string arguments=request.path;
            if(!request.arguments.empty()){
                require(request.arguments.back()==0,"LoadExec arguments without a terminator are not modelled");
                arguments.assign(request.arguments.begin(),request.arguments.end()-1);
            }
            (void)window.take_home();  // a HOME press from the VSH boot does not reach the game
            const auto capture_dir=host::env_path("PSP_NATIVE_CAPTURE_DIR");
            const bool capturing=!capture_dir.empty()&&capture_dir!="none";
            unsigned captures=0;auto next_capture=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            auto last_report=std::chrono::steady_clock::now();
            std::chrono::steady_clock::time_point last_flip{};std::vector<ControllerServices::Press> open_presses;
            // As in psp-session: the most frequent imports each second, when requested.
            const bool hle_counts=std::getenv("PSP_NATIVE_HLE_COUNTS")!=nullptr;std::vector<std::uint64_t> last_hle_calls;
            // Per-second host cost of the machine thread and the GE thread, as in psp-session's Perf line.
            auto last_costs=CostClock::instance().snapshot();auto last_ge_costs=ge.thread_costs();
#if __has_include(<native_achievements.hpp>)
            GameAchievements<> achievements;
#endif
            // HOME reaches the original impose driver through ctrl's special-button callbacks.
            const std::function<void()> game_pump=[&]{
                window.pump();audio.pump();storage.pump();controller.pump();ge.pump();display.pump();devices.pump();
#if __has_include(<native_achievements.hpp>)
                achievements.pump(display.presentations,runtime.memory());
#endif
                kernel.host_busy=ge.busy();
                (void)window.take_home();
                if(window.closing())runtime.stop("Host requested close");
                const auto now=std::chrono::steady_clock::now();
                if(capturing&&display.nonzero_frames&&now>=next_capture&&captures<16){window.capture(capture_dir);++captures;next_capture=now+std::chrono::seconds(20);}
                if(now-last_report>=std::chrono::seconds(1)){
                    last_report=now;
                    std::cout<<"Game t="<<kernel.now()/100000/10.0<<" ge_lists="<<ge.completed_lists<<" draws="<<ge.draws<<" display="<<display.presentations
                             <<" nonzero="<<display.nonzero_frames<<" changed="<<display.changed_images<<" disc_bytes="<<storage.read_bytes<<" last_open="<<storage.last_open;
                    const auto costs=CostClock::instance().snapshot(),ge_costs=ge.thread_costs();
                    for(unsigned i=0;i<costs.size();++i)if(costs[i]!=last_costs[i])std::cout<<' '<<cost_names[i]<<"_ms="<<(costs[i]-last_costs[i])/1000000;
                    for(unsigned i=0;i<ge_costs.size();++i)if(ge_costs[i]!=last_ge_costs[i])std::cout<<" ge_thread_"<<cost_names[i]<<"_ms="<<(ge_costs[i]-last_ge_costs[i])/1000000;
                    // Application frame intervals (ms, host time) this second, and per press the host time from its first
                    // sample to the application's first read of it and from that read to the next framebuffer switch.
                    {std::cout<<" flips="<<display.flips.size()<<" ft_ms=";bool first=true;
                     for(const auto flip:display.flips){if(last_flip!=std::chrono::steady_clock::time_point{}){std::cout<<(first?"":",")<<std::lround(std::chrono::duration<double,std::milli>(flip-last_flip).count());first=false;}last_flip=flip;}
                     for(const auto& press:controller.presses)open_presses.push_back(press);controller.presses.clear();
                     for(auto it=open_presses.begin();it!=open_presses.end();){
                         const auto next=std::find_if(display.flips.begin(),display.flips.end(),[&](auto flip){return flip>=it->read;});
                         if(next==display.flips.end()){++it;continue;}
                         std::cout<<" input_ms="<<std::lround(std::chrono::duration<double,std::milli>(it->read-it->sampled).count())<<'+'<<std::lround(std::chrono::duration<double,std::milli>(*next-it->read).count());
                         it=open_presses.erase(it);
                     }
                     display.flips.clear();}
                    // Cumulative device-side audio: zero frames padded for a starved queue, drained device buffers, clipped mixes.
                    {const auto channels=audio.statistics();std::cout<<" audio_mix="<<channels.mixed<<" audio_device="<<channels.device<<" pad_frames="<<channels.padding<<" drain="<<channels.drained<<" clip="<<channels.clipped;}
                    std::cout<<std::endl;last_costs=costs;last_ge_costs=ge_costs;
                    if(hle_counts){
                        last_hle_calls.resize(kernel.hle_calls.size());std::vector<std::pair<std::uint64_t,std::size_t>> calls;
                        for(std::size_t i=0;i<kernel.hle_calls.size();++i)if(const auto delta=kernel.hle_calls[i]-last_hle_calls[i])calls.emplace_back(delta,i);
                        std::sort(calls.rbegin(),calls.rend());std::cout<<"HLE calls:";
                        for(std::size_t i=0;i<calls.size()&&i<16;++i)std::cout<<' '<<kernel.hle_names[calls[i].second]<<'='<<calls[i].first;
                        std::cout<<std::endl;last_hle_calls=kernel.hle_calls;
                    }
                }
                if(now>=session_end)runtime.stop("VSH probe duration reached");
            };
            std::cout<<"Game-mode firmware: aliases="<<bound.aliases<<" constants="<<bound.constants<<std::endl;
            for(const auto id:firmware){
                bool started=false;
                kernel.pump=[&]{
                    window.pump();audio.pump();storage.pump();controller.pump();ge.pump();display.pump();devices.pump();
                    if(window.closing()){runtime.stop("Host requested close");return;}
                    if(modules.transition_done(id)){started=true;runtime.stop("module_start returned");}
                    if(std::chrono::steady_clock::now()>=session_end)runtime.stop("VSH probe duration reached");
                };
                modules.begin(id,true,32,256*1024,0x80000000);
                kernel.tick();
                do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(!started&&modules.service_request());
                if(runtime.stop_reason()=="Host requested close")return 0;
                const auto status=modules.finish(id);
                if(!status||*status!=0)throw std::runtime_error("Game-mode module_start failed: "+runtime.stop_reason());
            }
            for(const auto& [entry,gp]:devices.finish_init()){
                const auto uid=kernel.start_call("init_callback",entry,gp,0,0,0,32,0x4000,1);
                kernel.pump=[&,uid]{window.pump();audio.pump();storage.pump();controller.pump();ge.pump();display.pump();devices.pump();
                    if(window.closing()){runtime.stop("Host requested close");return;}
                    if(kernel.call_done(uid))runtime.stop("init callback returned");};
                kernel.tick();
                do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
                if(runtime.stop_reason()=="Host requested close")return 0;
                require(kernel.collect_call(uid).has_value(),"Game-mode init callback failed");
            }
            if(savedata_firmware){
                StorageServices::SavedataFirmware original{modules.resolve("sceUtility",0x50C4CD57),modules.resolve("sceUtility",0x8874DBE0),
                    modules.resolve("sceUtility",0xD4B95FFB),modules.resolve("sceUtility",0x9790B33C),modules.global_pointer(firmware[1])};
                require(original.init&&original.status&&original.update&&original.shutdown,"Incomplete original savedata exports");
                storage.forward_savedata(original);
                std::cout<<"Savedata: original utility at "<<psprecomp::hex32(original.init)<<std::endl;
            }
            kernel.pump=game_pump;
            kernel.boot(modules.entry(main),arguments,modules.start_thread(main));
#if __has_include(<native_achievements.hpp>)
            if(drive->container()=="iso9660")achievements.start(disc_path,session_seconds,display.presentations);
#endif
            std::cout<<"Booting game entry "<<psprecomp::hex32(modules.entry(main))<<std::endl;
            do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
            ge.drain();
            if(capturing&&display.nonzero_frames)window.capture(capture_dir);
            std::cout<<"Game display nonzero frames="<<display.nonzero_frames<<" changed="<<display.changed_images<<" GE lists="<<ge.completed_lists<<" draws="<<ge.draws<<'\n';
            std::cout<<runtime.stop_reason()<<" pc="<<psprecomp::hex32(runtime.cpu().pc)<<std::endl;
            if(kernel.exited){
                carried_game_info=kernel.carried_game_info();
                std::cout<<"ExitGame: rebooting into the VSH"<<std::endl;return -1;
            }
            std::cout<<kernel.thread_summary();
            return session_finished(runtime.stop_reason())?0:1;
        };
        auto vsh_generation=[&]()->int{
        auto artifacts=initial_artifacts;
        psprecomp::Runtime runtime(profile.ram_size,profile.edram_size);
        auto game=guest.empty()?psprecomp::Elf32Image::from_bytes(fixture_elf()):psprecomp::Elf32Image::from_file(guest);
        if(guest.empty())game.load_into(runtime.memory());
        else{
            const auto reloc=game.load_and_relocate(runtime.memory(),base);
            require(!reloc.invalid&&!reloc.unsupported,"Guest relocation failed");
            std::cout<<"Guest ELF mapped without executing game code\n";
        }
        runtime.memory().enable_data_cache();
        Kernel kernel(runtime,game,base,profile,vsh);
        kernel.game_info_seed=std::exchange(carried_game_info,{});
        std::optional<Content>& disc=drive;
        // scripts/psp.py --umd: an original game disc in the drive at power on, read in place.
        std::optional<StorageServices> storage;
        std::string title;
        auto& memory=runtime.memory();
        if(savedata){
            const auto info=kernel.game_info();
            disc.emplace(std::filesystem::path(argv[sfo+8]));
            if(save)std::filesystem::create_directories(std::filesystem::path(argv[sfo+9])/"PSP"/"SAVEDATA");
            storage.emplace(kernel,&*disc,std::filesystem::path(argv[sfo+9]));
            auto text=[&](int offset){return std::filesystem::path(argv[sfo+offset]).string();};
            title=text(1);
            require(title.size()==9,"Unexpected disc ID length");
            auto& mem=runtime.memory();
            auto field=[&](unsigned offset,unsigned capacity,std::string value){
                require(value.size()<capacity,"Invalid GameInfo field");
                for(char ch:value)mem.store8(info+offset++,ch);
            };
            mem.store32(info+4,0x100); // SFO fields present
            field(68,16,title);
            mem.store32(info+84,std::stoul(text(2)));
            field(88,8,text(3));
            field(180,16,text(4));
            field(196,8,text(5));
            mem.store32(info+212,std::stoul(text(6)));
            mem.store32(info+216,std::stoul(text(7)));
        }
        UtilityModules services(kernel);
        MediaServices media(kernel,services);
        SasServices sas(kernel,services);
        MpegServices mpeg(kernel,services);
        DeviceServices devices(kernel,disc.has_value());
        std::optional<DriverServices> drivers;
        if(vsh)drivers.emplace(kernel);
        // Direct VSH: the first boot_count images follow the btcnf VSH order and
        // end with vshmain; later images are plugins the firmware loads itself.
        std::filesystem::path flash;
        std::multimap<std::string,AotArtifact> flash_files;
        std::size_t boot_count=artifacts.size();
        if(vsh){
            boot_count=std::stoul(std::filesystem::path(argv[2]).string());
            require(boot_count&&boot_count<=artifacts.size(),"Invalid VSH boot count");
            const auto main=std::filesystem::canonical(artifacts[boot_count-1].image);
            flash=main.parent_path().parent_path().parent_path();
            require(guest.empty()&&main==flash/"vsh"/"module"/"vshmain.prx","Expected original vshmain last");
            for(const auto& a:artifacts){
                const auto path=std::filesystem::canonical(a.image).lexically_relative(flash);
                require(!path.empty()&&*path.begin()!="..","Mixed firmware roots");
                flash_files.emplace("flash0:/"+path.generic_string(),a);
            }
            const auto state=std::filesystem::path(argv[3]);
            // Empty disposable storage, or a console state from an earlier boot (its flash1, ms0, ef0 and the
            // IdStorage the user imported for this console).
            require(std::filesystem::is_directory(state),"Expected console storage");
            for(const auto& entry:std::filesystem::directory_iterator(state)){
                // A formatted volume's previous contents stay beside it under a name of their own.
                auto name=entry.path().filename().string();
                if(const auto kept=name.find(".before-format-");kept!=name.npos&&entry.is_directory())name.resize(kept);
                const bool internal=kernel.profile.internal_storage;
                require(entry.is_directory()?name=="flash1"||name=="ms0"||name=="idstorage"||(internal&&name=="ef0"):
                        entry.is_regular_file()&&(name=="console.json"||(internal&&name=="hibernation.bin")),"Unexpected console state entry");
            }
            std::filesystem::create_directory(state/"flash1");
            storage.emplace(kernel,disc?&*disc:nullptr,state/"ms0");
            storage->mount_flash(flash);
            storage->mount_flash1(flash.parent_path()/"F1",state/"flash1");
            devices.load_font_registry(psprecomp::Elf32Image::from_file(main));
            devices.bind_vsh_boot();
            // scripts/psp.py passes the index container with the plaintext imported against it.
            if(const char* container=std::getenv("PSP_NATIVE_VSH_INDEX_CONTAINER")){
                const char* text=std::getenv("PSP_NATIVE_VSH_INDEX_TEXT");
                require(text!=nullptr,"Index container without plaintext");
                auto bytes=[](const char* path){
                    std::ifstream stream(path,std::ios::binary);
                    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),{});
                };
                devices.add_decrypted_resource(bytes(container),bytes(text));
            }
            // scripts/psp.py verifies the console's IdStorage manifest before passing its leaves.
            if(const char* idstorage=std::getenv("PSP_NATIVE_IDSTORAGE")){
                std::map<unsigned,std::vector<std::uint8_t>> leaves;
                for(const auto& entry:std::filesystem::directory_iterator(idstorage)){
                    const auto name=entry.path().filename().string();
                    if(name=="manifest.json")continue;
                    require(entry.is_regular_file()&&name.size()==8&&name.ends_with(".bin"),"Unexpected IdStorage entry");
                    std::ifstream stream(entry.path(),std::ios::binary);
                    leaves[static_cast<unsigned>(std::stoul(name.substr(0,4),nullptr,16))]=
                        std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),{});
                }
                devices.load_idstorage(std::move(leaves));
            }
            // Or the console's regional configuration (scripts/psp.py keeps it in console.json).
            if(const char* region=std::getenv("PSP_NATIVE_CONSOLE_REGION"))devices.configure_region(region);
            media.bind_media_engine(flash);
            // VSH-mode pspbtcnf entries /kd/avcodec.prx and /kd/libatrac3plus.prx are HLE providers.
            services.boot_resident(0x300);services.boot_resident(0x302);
        }
        AudioServices audio(kernel);
        if(!host_window)host_window.emplace(profile.title);
        HostWindow& window=*host_window;
        ControllerServices controller(kernel,window);
        DisplayServices display(kernel,window);
        if(vsh)display.boot_mode();
        // The XMB renders with the game's GE configuration; isolated utility checks keep the synchronous reference.
        const auto options=vsh?ge_options():GeOptions{false,false,1};
        GeServices ge(kernel,options.direct,options.lanes,options.threaded);
        const auto initial=runtime.function_count();
        AotModules modules(kernel);
        // The utility owns this lock during an actual dialog. For isolated
        // module cycles the caller reserves partition 5 through the same HLE.
        const bool reserve_volatile=!savedata&&!vsh&&std::any_of(artifacts.begin(),artifacts.end(),
            [](const auto& a){return a.base>=0x08400000&&a.base<0x08800000;});
        auto volatile_call=[&](unsigned nid){
            auto& cpu=runtime.cpu();
            cpu.gpr[4]=cpu.gpr[5]=cpu.gpr[6]=0;
            runtime.invoke_import("sceSuspendForUser",nid,cpu);
            require(cpu.gpr[2]==0,"Volatile partition request failed");
        };
        if(reserve_volatile)volatile_call(0x3E0271D3);
        auto bad=artifacts.front();
        bad.library_hash[0]=bad.library_hash[0]=='0'?'1':'0';
        reject([&]{modules.load(bad);});
        bad=artifacts.front();
        bad.source_hash[0]=bad.source_hash[0]=='0'?'1':'0';
        reject([&]{modules.load(bad);});
        bad=artifacts.front();bad.base+=0x1000;
        reject([&]{modules.load(bad);});
        require(runtime.function_count()==initial,"Failed load changed dispatch");
        const auto first=modules.load(artifacts.front());
        const auto pc=modules.entry(first);
        require(runtime.has_function(pc),"Missing PRX entry");
        const auto output=kernel.allocate(256,256,true);
        require(output!=0,"No room for query result");
        auto query=[&]{
            auto& cpu=runtime.cpu();
            cpu.gpr[4]=pc;
            cpu.gpr[5]=0;
            cpu.gpr[6]=output;
            runtime.invoke_import("SysMemUserForUser",0x2A3E5280,cpu);
            return cpu.gpr[2];
        };
        const bool user_visible=!kernel.kernel_address(pc);
        require(query()==(user_visible?0:0x800200d3u),"Incorrect PRX memory visibility");
        const auto block=user_visible?runtime.memory().load32(output):0;
        reject([&]{modules.load(artifacts.front());});
        reject([&]{runtime.memory().store32(pc,0);});
        modules.unload(first);
        require(query()==(user_visible?0x800200cbu:0x800200d3u),"PRX memory block survived unload");
        require(!runtime.has_function(pc)&&runtime.function_count()==initial,"Stale dispatch after unload");
        runtime.memory().store32(pc,0);
        std::function<void()> reference;
        if(vsh){
            const auto bound=bind_firmware_aliases(kernel,flash,"_"+std::string(profile.generation));
            std::cout<<"Firmware driver aliases="<<bound.aliases<<" constant exports="<<bound.constants<<std::endl;
            modules.bind_firmware(services,devices,flash_files);
            artifacts.resize(boot_count);
        }
        if(savedata){
            std::multimap<std::string,AotArtifact> files;
            const auto flash=artifacts.front().image.parent_path().parent_path();
            require(flash.filename()=="F0","Expected a common firmware root");
            storage->mount_flash(flash);
            devices.load_font_registry(psprecomp::Elf32Image::from_file(flash/"vsh/module/vshmain.prx"));
            for(const auto& a:artifacts){
                const auto path=a.image.lexically_relative(flash);
                require(!path.empty()&&*path.begin()!="..","Mixed firmware roots");
                files.emplace("flash0:/"+path.generic_string(),a);
            }
#ifdef _WIN32
            if((save||reload)&&!host::env_path("PSP_NATIVE_SAVEDATA_TOOL").empty()){
                const auto temp=host::env_path("PSP_NATIVE_PROBE_STICK");
                require(!temp.empty()&&std::filesystem::equivalent(temp,argv[sfo+9])&&
                        (!save||std::filesystem::is_empty(temp/"PSP"/"SAVEDATA")),
                        "Reference requires the disposable roundtrip stick");
                reference=[&kernel]{reference_request(kernel);};
            }
#endif
            modules.bind_firmware(services,devices,std::move(files),{},reference);
            artifacts.resize(1); // The firmware requests its own dependencies.
        }
        std::vector<AotArtifact> plugins;
        if(resident){
            const auto count=std::stoul(std::filesystem::path(argv[2]).string());
            require(count&&count<=artifacts.size(),"Invalid resident count");
            plugins.assign(artifacts.begin()+static_cast<std::ptrdiff_t>(count),artifacts.end());
            artifacts.resize(count);
        }
        std::vector<unsigned> ids;
        for(const auto& a:artifacts){
            const auto id=modules.load(a);
            require(id!=first&&runtime.has_function(modules.code_address(id)),"Stale PRX generation");
            ids.push_back(id);
        }
        const auto links=modules.link();
        if(user_visible)require(query()==0&&runtime.memory().load32(output)!=block,"Stale memory block UID");
        kernel.release(output,256);
        for(const auto& a:plugins){
            const auto before=runtime.function_count();
            std::vector<unsigned> loaded{modules.load(a)};
            // Modules import each other's variables, so a provider may only arrive after its client.
            for(const auto& library:modules.waiting(loaded.front())){
                const auto provider=std::find_if(plugins.begin(),plugins.end(),[&](const AotArtifact& other){
                    const auto exports=pspnative::firmware_exports(psprecomp::Elf32Image::from_file(other.image));
                    return std::any_of(exports.begin(),exports.end(),[&](const auto& e){return e.variable&&e.library==library;});
                });
                if(provider==plugins.end())throw std::runtime_error("No provider of PRX variables "+library);
                loaded.push_back(modules.load(*provider));
            }
            require(modules.waiting(loaded.front()).empty(),"PRX variables left unlinked");
            require(runtime.has_function(modules.code_address(loaded.front())),"Missing plugin entry");
            // Providers leave first: their clients must wait again and stay loadable.
            for(;loaded.size()>1;loaded.pop_back()){
                modules.unload(loaded.back());
                require(!modules.waiting(loaded.front()).empty(),"Unloaded provider still linked");
            }
            modules.unload(loaded.front());
            require(runtime.function_count()==before,"Plugin left dispatch entries");
        }
        const auto missing=modules.unresolved();
        std::map<std::string,std::string> names;
        for(const auto& [lib,nid]:missing)names[lib]+=' '+psprecomp::hex32(nid).substr(2);
        std::cout<<"Resident PRXs="<<ids.size()<<" linked stubs="<<links<<" unbound NIDs="<<missing.size()<<"\n";
        for(const auto& [name,nids]:names)std::cout<<name<<" unbound="<<nids.size()/9<<nids<<"\n";
        if(start){
            // Isolated diagnostic thread, using the same options as Kernel::boot.
            const auto count=std::stoul(std::filesystem::path(argv[2]).string());
            require(count&&count<=ids.size(),"Invalid startup count");
            bool captured=false;
            const auto capture_dir=host::env_path("PSP_NATIVE_CAPTURE_DIR");
            const bool capturing=!capture_dir.empty()&&capture_dir!="none";
            auto capture=[&]{
                if(!captured&&capturing&&display.nonzero_frames){
                    window.capture(capture_dir);
                    captured=true;
                }
            };
            // After vshmain's module_start the firmware owns the session: run its
            // threads with display, GE, input, audio and storage until the bound.
            auto run_vsh=[&]()->int{
                auto last_report=kernel.now();
                std::uint64_t captures=0,next_capture=0;
                kernel.pump=[&]{
                    window.pump();audio.pump();controller.pump();display.pump();
                    if(window.closing())runtime.stop("Host requested close");
                    if(capturing&&display.nonzero_frames&&kernel.now()>=next_capture&&captures<48){
                        window.capture(capture_dir);++captures;next_capture=kernel.now()+2500000;
                    }
                    ge.pump();devices.pump();
                    if(storage)storage->pump();
                    if(kernel.now()-last_report>=1000000){
                        last_report=kernel.now();
                        std::cout<<"VSH t="<<(last_report/100000)/10.0<<" ge_lists="<<ge.completed_lists<<" draws="<<ge.draws
                                 <<" display="<<display.presentations<<" nonzero="<<display.nonzero_frames<<" changed="<<display.changed_images
                                 <<" last_open="<<storage->last_open<<std::endl;
                    }
                    if(std::chrono::steady_clock::now()>=session_end)runtime.stop("VSH probe duration reached");
                };
                std::cout<<"Running original VSH threads"<<std::endl;
                do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
                if(kernel.load_exec){
                    // The reboot discards this boot's RAM, kernel and devices; the supervisor boots the game or the VSH.
                    pending_exec=std::move(kernel.load_exec);
                    std::cout<<"LoadExec api="<<psprecomp::hex32(pending_exec->api)<<" path="<<pending_exec->path<<" key="<<pending_exec->key
                             <<" args="<<pending_exec->arguments.size()<<" vshmain_args="<<pending_exec->vshmain_arguments.size();
                    // vshmain+0xF5F0 keeps returned arguments only when word 0 is their size and word 1 is 0x20.
                    for(std::size_t i=0;i+4<=pending_exec->vshmain_arguments.size()&&i<32;i+=4){
                        unsigned word=0;for(unsigned b=0;b<4;++b)word|=unsigned(pending_exec->vshmain_arguments[i+b])<<(8*b);
                        std::cout<<(i?" ":" vshmain_words=")<<psprecomp::hex32(word);
                    }
                    std::cout<<std::endl;
                    return 0;
                }
                ge.drain();
                if(capturing&&display.nonzero_frames)window.capture(capture_dir);
                std::cout<<"Display nonzero frames="<<display.nonzero_frames<<" changed="<<display.changed_images<<" presented="<<display.presentations<<'\n'<<display.summary()<<'\n';
                std::cout<<"GE lists="<<ge.completed_lists<<" draws="<<ge.draws<<" triangles="<<ge.triangles
                         <<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<'\n'<<ge.queue_summary()<<'\n';
                std::cout<<"Last storage request: "<<storage->last_open<<'\n'<<kernel.thread_summary();
                std::cout<<runtime.stop_reason()<<" pc="<<psprecomp::hex32(runtime.cpu().pc)<<std::endl;
                return session_finished(runtime.stop_reason())?0:1;
            };
            for(unsigned step=0;step<(cycle?2*count:count);++step){
                const bool starting=step<count;
                const auto i=starting?step:2*count-step-1;
                // Account for the separate, hash-verified reference process per request.
                const auto deadline=kernel.now()+(reference?30000000:save||reload?12000000:5000000);
                kernel.pump=[&,deadline]{
                    window.pump();audio.pump();controller.pump();display.pump();
                    // Capture before the back button starts the firmware's fade-out.
                    if(savedata&&capturing&&(window.controls().buttons&0x2000))capture();
                    if(window.closing()){runtime.stop("Host requested close");if(vsh)return;}
                    ge.pump();devices.pump();
                    if(storage)storage->pump();
                    if(kernel.now()>deadline)runtime.stop("PRX probe timeout");
                    // VSH modules leave resident threads; module_start itself must return.
                    else if(vsh&&modules.transition_done(ids[i]))runtime.stop("module_start returned");
                };
                std::cout<<(starting?"Starting":"Stopping")<<" PRX at "<<psprecomp::hex32(modules.entry(ids[i]))<<std::endl;
                // After ExitGame the reboot hands vshmain the arguments it gave sceKernelLoadExecVSH*.
                unsigned argument=0;const auto argument_size=static_cast<unsigned>(vsh&&starting&&i+1==count?vshmain_arguments.size():0);
                if(argument_size){
                    // init+0xAA4 allocates SceInitVSHParam in kernel partition 1.
                    argument=kernel.allocate_kernel(argument_size);
                    require(argument!=0,"No memory for vshmain arguments");
                    runtime.memory().copy_in(argument,vshmain_arguments);
                }
                modules.begin(ids[i],starting,32,256*1024,0x80000000,argument_size,argument);
                kernel.tick();
                reject([&]{modules.unload(ids[i]);});
                do{runtime.run(runtime.cpu().pc,vsh?UINT64_MAX:1000000);}while(vsh&&modules.service_request());
                if(vsh&&runtime.stop_reason()=="Host requested close")return 0;
                auto result=modules.finish(ids[i]);
                if(!result)throw std::runtime_error(runtime.stop_reason()+" pc="+psprecomp::hex32(runtime.cpu().pc));
                std::cout<<(starting?"module_start":"module_stop")<<" returned "<<*result<<" ("<<runtime.stop_reason()<<")\n";
                if(*result!=0)return 1;
                if(runtime.stop_reason()!="All PSP threads exited"&&!(vsh&&runtime.stop_reason()=="module_start returned"))return 1;
            }
            if(vsh){
                // init.prx runs the callbacks boot modules queued once loading ends.
                for(const auto& [entry,gp]:devices.finish_init()){
                    require(runtime.has_function(entry),"Unprepared init callback");
                    const auto uid=kernel.start_call("init_callback",entry,gp,0,0,0,32,0x4000,1);
                    kernel.pump=[&,uid]{
                        window.pump();audio.pump();controller.pump();display.pump();
                        if(window.closing()){runtime.stop("Host requested close");return;}
                        ge.pump();devices.pump();storage->pump();
                        if(kernel.call_done(uid))runtime.stop("init callback returned");
                    };
                    kernel.tick();
                    do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
                    if(runtime.stop_reason()=="Host requested close")return 0;
                    const auto status=kernel.collect_call(uid);
                    if(!status)throw std::runtime_error(runtime.stop_reason()+" pc="+psprecomp::hex32(runtime.cpu().pc));
                    std::cout<<"Init callback "<<psprecomp::hex32(entry)<<" returned "<<*status<<'\n';
                }
                return run_vsh();
            }
            if(savedata){
                const auto pc=modules.resolve("sceUtility",0x50C4CD57);
                require(pc&&runtime.has_function(pc),"No original savedata export");
                const auto request=kernel.allocate(2048);
                require(request!=0,"Cannot allocate savedata request");
                auto& mem=runtime.memory();
                mem.zero(request,2048);
                mem.store32(request,1536);
                for(unsigned id:{8u,9u}){
                    auto& cpu=runtime.cpu();
                    cpu.gpr[4]=id;cpu.gpr[5]=request+4*(id-7);
                    runtime.invoke_import("sceUtility",0xA5DA2406,cpu);
                    require(cpu.gpr[2]==0,"Missing shared utility settings");
                }
                for(unsigned i=0;i<4;++i)mem.store32(request+12+4*i,32);
                mem.store32(request+48,save?5:4); // LISTSAVE / LISTLOAD
                mem.store32(request+0x5ec,1); // Version 1 request has no title key.
                auto field=[&](unsigned offset,std::string_view value){
                    for(char ch:value)mem.store8(request+offset++,ch);
                };
                field(60,title);field(76,"00");field(1536,"00");field(100,"DATA.BIN");
                mem.store32(request+96,request+1536);
                mem.store32(request+116,request+1600);mem.store32(request+120,448);
                constexpr std::string_view payload="PSP native persistence check";
                if(save){
                    mem.store32(request+1476,request+1576);
                    mem.store32(request+1592,request+256);
                    field(128,"PSP");field(256,"Memory Stick");field(384,"Persistence check");
                    field(1600,payload);mem.store32(request+124,unsigned(payload.size()));
                }
                // Act as the application's caller. All status, drawing,
                // selection and shutdown logic remain in the original PRXs.
                const auto caller=kernel.allocate(256);
                require(caller!=0,"No room for probe return address");
                static std::function<void()> poll;
                runtime.register_function(caller,[](auto&,auto&){poll();},"savedata probe caller");
                const auto status=modules.resolve("sceUtility",0x8874DBE0);
                const auto update=modules.resolve("sceUtility",0xD4B95FFB);
                const auto shutdown=modules.resolve("sceUtility",0x9790B33C);
                require(status&&update&&shutdown,"Incomplete savedata exports");
                unsigned next=pc,last=~0u;
                bool closing=false,completed=false;
                kernel.boot(caller,"");
                auto display_call=[&](unsigned nid,unsigned a,unsigned b,unsigned c,unsigned sync=0){
                    auto& cpu=runtime.cpu();
                    cpu.gpr[4]=a;cpu.gpr[5]=b;cpu.gpr[6]=c;cpu.gpr[7]=sync;cpu.gpr[31]=caller;
                    runtime.invoke_import("sceDisplay",nid,cpu);
                    require(!cpu.gpr[2],"Probe framebuffer setup failed");
                };
                display_call(0x0E20F177,0,480,272);
                display_call(0x289D82FE,0x04000000,512,3);
                // Utility draws into the application's current render target.
                // Scanout alone does not initialize the GE.
                const auto list=kernel.allocate(256);
                require(list!=0,"No room for application GE state");

                constexpr unsigned frame_bytes=512*272*4;
                unsigned back=0x04000000+frame_bytes;
                bool pending_frame=false;
                // The application supplies a fresh background before each utility update.
                // Keep the previous complete frame on scanout while PAF draws the next.
                auto begin_frame=[&]{
                    mem.zero(back|0x40000000u,frame_bytes);
                    unsigned cursor=list;
                    for(unsigned word:{0x9c000000u|(back&0xffffffu),0x9d040200u,0xd2000003u,
                                       0x15000000u,0x16000000u|479u|(271u<<10),
                                       0xd4000000u,0xd5000000u|479u|(271u<<10),0x0f000000u,0x0c000000u}){
                        mem.store32(cursor,word);cursor+=4;
                    }
                    mem.dcache_range(list,cursor-list,true,false);
                    auto& cpu=runtime.cpu();
                    cpu.gpr[4]=list;cpu.gpr[5]=0;cpu.gpr[6]=UINT32_MAX;cpu.gpr[7]=0;cpu.gpr[31]=caller;
                    runtime.invoke_import("sceGe_user",0xAB49E76A,cpu);
                    require(cpu.gpr[2]<0x80000000,"Application GE setup failed");
                    ge.pump();ge.drain();
                    pending_frame=true;
                };
                poll=[&]{
                    if(!next){
                        next=status;
                        runtime.cpu().gpr[31]=caller;
                        if(pending_frame){
                            ge.pump();ge.drain();
                            display_call(0x289D82FE,back,512,3,1);
                            back^=frame_bytes;
                            pending_frame=false;
                        }
                        runtime.invoke_import("sceDisplay",0x984C27E7,runtime.cpu());
                        return;
                    }
                    const auto call=next;
                    if(call==update)begin_frame();
                    kernel.invoke(call,call==pc?request:call==update?1:0,0,0,[&,call](unsigned value){
                        next=0;
                        if(call!=status){
                            if(value)runtime.stop("Savedata export failed "+psprecomp::hex32(value));
                            return;
                        }
                        if(value!=last)std::cout<<"Original savedata status "<<value<<std::endl;
                        last=value;
                        if(value==2)next=update;
                        else if(value==3&&!closing){next=shutdown;closing=true;}
                        else if(value==0&&closing){completed=true;runtime.stop("Savedata shutdown complete");}
                        else if(value>4)runtime.stop("Unexpected savedata status");
                    });
                };
                runtime.cpu().gpr[28]=modules.global_pointer(ids.front());
                std::cout<<"Original sceUtilitySavedataInitStart at "<<psprecomp::hex32(pc)<<std::endl;
                do{runtime.run(runtime.cpu().pc,1000000);}while(modules.service_request());
                ge.drain();
                kernel.release(list,256);
                std::cout<<"GE lists="<<ge.completed_lists<<" draws="<<ge.draws<<" triangles="<<ge.triangles
                         <<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<std::endl;
                std::cout<<"Last storage request: "<<storage->last_open<<'\n';
                std::cout<<"Display nonzero frames="<<display.nonzero_frames<<" changed="<<display.changed_images<<" presented="<<display.presentations<<'\n';
                if(completed&&!display.nonzero_frames)throw std::runtime_error("Savedata closed without visible output");
                capture();
                std::cout<<runtime.stop_reason()<<" pc="<<psprecomp::hex32(runtime.cpu().pc)<<std::endl;
                if(!completed){std::cout<<"Savedata incomplete, no final result\n";return 1;}
                std::cout<<"Savedata result "<<psprecomp::hex32(mem.load32(request+28))<<std::endl;
                if(!save&&!reload)return mem.load32(request+28)==0x80110307?0:1;
                if(mem.load32(request+28)!=0)return 1;
                if(reload){
                    require(mem.load32(request+124)==payload.size(),"Unexpected savedata length");
                    for(unsigned i=0;i<payload.size();++i)
                        require(mem.load8(request+1600+i)==payload[i],"Savedata payload mismatch");
                    std::cout<<"Savedata matched all "<<payload.size()<<" payload bytes\n";
                }
                return 0;
            }
            if(!cycle)return 0;
        }
        for(auto it=ids.rbegin();it!=ids.rend();++it){
            try{modules.unload(*it);}
            catch(const psprecomp::Error& e){
                if(!links||std::string_view(e.what())!="PRX still imported")throw;
                require(runtime.has_function(modules.code_address(*it)),"Referenced PRX was detached");
                std::cout<<"Verified dependent PRX blocks unloading\n";
                break;
            }
        }
        if(!links)require(runtime.function_count()==initial,"Teardown left dispatch entries");
        if(reserve_volatile&&runtime.function_count()==initial)volatile_call(0xA569E425);
        std::cout<<"Verified independent AOT registration, collision rejection, unload and reload\n";
        return 0;
        };
        for(;;){
            const int status=vsh_generation();
            if(!start&&status==0&&!game_fields().empty()){
                // prepare-prx: the game's library registers as a main module over its own image, then retires.
                const auto fields=game_fields();
                const AotArtifact artifact{fields[0],fields[1],fields[2],fields[3],static_cast<unsigned>(std::stoul(fields[4],nullptr,0))};
                psprecomp::Runtime runtime(profile.ram_size,profile.edram_size);
                const auto image=psprecomp::Elf32Image::from_file(artifact.image);
                Kernel kernel(runtime,image,artifact.base,profile);
                const auto initial=runtime.function_count();
                {
                    AotModules modules(kernel);
                    reject([&]{modules.load(artifact);});  // not as a PRX over the kernel's main reservation
                    const auto main=modules.load(artifact,true);
                    require(runtime.has_function(modules.entry(main)),"Missing game entry");
                    reject([&]{modules.load(artifact,true);});
                    // The kernel predates the mapping; its boot thread must still start with the module's gp.
                    // God of War: Ghost of Sparta is linked without small data: its gp is zero.
                    kernel.boot(modules.entry(main),"disc0:/PSP_GAME/SYSDIR/EBOOT.BIN",modules.start_thread(main));
                    require(runtime.cpu().gpr[28]==modules.global_pointer(main),
                            "Game boot thread without the module's gp");
                }
                require(runtime.function_count()==initial,"Game library left dispatch entries");
                std::cout<<"Verified game main-module registration and retirement\n";
            }
            if(!pending_exec)return status;
            const auto request=std::move(*pending_exec);pending_exec.reset();
            if(request.api==0x220){
                std::cout<<"ExitVSHVSH: rebooting into the VSH"<<std::endl;
                carried_game_info=request.game_info;
            }else if(const int game_status=game_generation(request);game_status>=0)return game_status;
            // ExitGame: loadexec+0xB68 passes the VSH parameter the game boot's init kept as chunk 0, and
            // init gives it to vshmain with its header; sysmem's game information follows (type 0x20).
            vshmain_arguments=Kernel::vsh_parameter_block(request.vshmain_arguments);
        }
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
