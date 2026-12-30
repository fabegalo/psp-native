#include "prepared_module.hpp"
#include "disc_identity.hpp"
#include "psp_kernel.hpp"
#include "psp_modules.hpp"
#include "psp_storage.hpp"
#include "psp_media.hpp"
#include "psp_sas.hpp"
#include "psp_mpeg.hpp"
#include "psp_audio.hpp"
#include "psp_devices.hpp"
#include "psp_controls.hpp"
#include "psp_ge.hpp"
#include "psp_display.hpp"
#include "psp_achievements.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"
#include "psprecomp/program_analysis.hpp"
#include "psprecomp/sha256.hpp"
#include <limits>
#include <string_view>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include "host_env.hpp"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace {
std::chrono::steady_clock::time_point deadline;
void heartbeat(std::uint64_t, std::uint32_t) {
    if (std::chrono::steady_clock::now() >= deadline)
        throw psprecomp::Error("Session duration limit reached");
}
struct ProcessUsage {std::uint64_t cpu_100ns{},resident{},committed{};};
#ifdef _WIN32
// Windows defaults to ~15.6 ms timer slices; 1 ms keeps idle vblank/device/audio polling near its requested period.
struct TimerPeriod {TimerPeriod(){timeBeginPeriod(1);}~TimerPeriod(){timeEndPeriod(1);}};
ProcessUsage process_usage() {
    FILETIME created{},exited{},kernel_time{},user_time{};GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel_time,&user_time);
    auto ticks=[](FILETIME time){return (std::uint64_t(time.dwHighDateTime)<<32)|time.dwLowDateTime;};
    PROCESS_MEMORY_COUNTERS memory{};K32GetProcessMemoryInfo(GetCurrentProcess(),&memory,sizeof(memory));
    return {ticks(kernel_time)+ticks(user_time),memory.WorkingSetSize,memory.PagefileUsage};
}
#else
struct TimerPeriod {TimerPeriod(){}};
// ru_maxrss is the peak resident size: kilobytes on Linux, bytes on macOS. No portable commit size exists.
ProcessUsage process_usage() {
    rusage usage{};getrusage(RUSAGE_SELF,&usage);
    auto ticks=[](const timeval& time){return std::uint64_t(time.tv_sec)*10000000+std::uint64_t(time.tv_usec)*10;};
#ifdef __APPLE__
    const std::uint64_t resident=usage.ru_maxrss;
#else
    const std::uint64_t resident=std::uint64_t(usage.ru_maxrss)*1024;
#endif
    return {ticks(usage.ru_utime)+ticks(usage.ru_stime),resident,0};
}
#endif
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    std::cout.setf(std::ios::unitbuf);
    try {
        if (argc == 2 && std::filesystem::path(argv[1]) == "--version") { std::cout<<"psp-native "<<PSP_NATIVE_VERSION<<"\n";return 0; }
        if (argc < 2 || argc > 3) { std::cerr << "Usage: psp-session <prepared module.elf> [original UMD ISO]\n";return 2; }
        std::cout<<"psp-native "<<PSP_NATIVE_VERSION<<" native session\n";
        // 0 (the launcher's choice) runs until the window closes or the software exits; bring-up runs stay bounded.
        unsigned seconds=60;
        if(const auto* text=std::getenv("PSP_NATIVE_SESSION_SECONDS")){const std::string_view value{text};const auto parsed=std::from_chars(value.data(),value.data()+value.size(),seconds);if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||seconds>3600)throw psprecomp::Error("PSP_NATIVE_SESSION_SECONDS must be an integer from 0 (no limit) to 3600");}
        // A release package keeps the Memory Stick and diagnostics in the user's data folder; "none" disables captures.
        const auto memory_stick=pspnative::host::env_path("PSP_NATIVE_MEMORY_STICK"),capture_text=pspnative::host::env_path("PSP_NATIVE_CAPTURE_DIR");
        const auto memory_stick_root=memory_stick.empty()?std::filesystem::path(pspnative::memory_stick_root):memory_stick;
        const bool captures=capture_text!="none";
        const auto capture_root=capture_text.empty()?std::filesystem::path(pspnative::capture_root):capture_text;
        const std::filesystem::path input = argv[1];
        if (psprecomp::sha256_file(input) != pspnative::module_sha256)
            throw psprecomp::Error("Module differs from the compiled AOT source");
        const TimerPeriod timer_period;
        // shortcut: /Od corpus frames overflow a 1 MiB host stack at the SDK's 48-level default; qualify optimized chaining separately.
        #ifdef _WIN32
        if(!std::getenv("PSPRECOMP_CHAIN_DEPTH"))_putenv_s("PSPRECOMP_CHAIN_DEPTH","1");
#else
        setenv("PSPRECOMP_CHAIN_DEPTH","1",0);
#endif
        const auto& profile=pspnative::selected_profile();
        psprecomp::Runtime machine(profile.ram_size,profile.edram_size);
        auto image = psprecomp::Elf32Image::from_file(input);
        auto relocations = image.load_and_relocate(machine.memory(), pspnative::module_load_base);
        if (relocations.invalid || relocations.unsupported) throw psprecomp::Error("Unsupported relocation");
        auto info = image.find_module_info(machine.memory(), pspnative::module_load_base);
        if (!info) throw psprecomp::Error("Missing PSP module information");
        const auto program=psprecomp::analyze_program(image,machine.memory(),pspnative::module_load_base);
        for(const auto& range:program.executable_ranges)
            machine.memory().protect_executable(range.start,range.end-range.start);
        machine.memory().enable_data_cache();
        auto& cpu=machine.cpu();
        const std::string argument="disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
        psprecomp::register_generated_functions(machine);
        psprecomp::set_runtime_heartbeat_hook(&heartbeat,1024);
        pspnative::Kernel kernel(machine,image,pspnative::module_load_base,profile);
        pspnative::UtilityModules modules(kernel);
        pspnative::MediaServices media(kernel,modules);
        pspnative::SasServices sas(kernel,modules);
        pspnative::MpegServices mpeg(kernel,modules);
        pspnative::AudioServices audio(kernel);
        pspnative::DeviceServices devices(kernel,argc==3);
        pspnative::HostWindow window(profile.title);
        pspnative::ControllerServices controller(kernel,window);
        bool direct_raster_memory=false;unsigned raster_threads=1;
        if(const auto* text=std::getenv("PSP_NATIVE_RASTER_MEMORY")){
            const std::string_view value{text};if(value=="direct")direct_raster_memory=true;
            else if(value!="checked")throw psprecomp::Error("PSP_NATIVE_RASTER_MEMORY must be checked or direct");
        }
        if(const auto* text=std::getenv("PSP_NATIVE_RASTER_THREADS")){
            const std::string_view value{text};const auto parsed=std::from_chars(value.data(),value.data()+value.size(),raster_threads);
            if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||raster_threads<1||raster_threads>8)
                throw psprecomp::Error("PSP_NATIVE_RASTER_THREADS must be from 1 to 8");
        }
        bool ge_thread=true;  // A6: display lists execute beside the guest; sync keeps them in pump() for comparisons
        if(const auto* text=std::getenv("PSP_NATIVE_GE_EXECUTION")){
            const std::string_view value{text};if(value=="sync")ge_thread=false;
            else if(value!="thread")throw psprecomp::Error("PSP_NATIVE_GE_EXECUTION must be thread or sync");
        }
        pspnative::GeServices ge(kernel,direct_raster_memory,raster_threads,ge_thread);
        std::cout<<"GE: software; raster memory="<<(direct_raster_memory?"validated live views":"checked")<<" requested CPU lanes="<<raster_threads<<" execution="<<(ge_thread?"thread":"sync")<<'\n';
        pspnative::DisplayServices display(kernel,window);
        // A game always starts after the kernel boot, whose display_01g module is already in mode 0.
        display.boot_mode();
        std::optional<pspnative::Content> disc;
        std::unique_ptr<pspnative::StorageServices> storage;
        if(argc==3) {
            disc.emplace(std::filesystem::path(argv[2]));
            if(!pspnative::disc_contains_module(*disc,image.bytes(),pspnative::source_module_sha256))
                throw psprecomp::Error("Mounted disc does not contain the compiled original module");
            modules.bind_disc([&disc](std::string_view path)->std::string {
                const auto* entry=disc->find_entry(path);
                if(!entry||entry->directory)return {};
                if(entry->size>64*1024)throw psprecomp::Error("Unsupported disc PRX size");
                std::vector<std::uint8_t> bytes(entry->size);
                if(disc->read_entry(*entry,0,bytes)!=bytes.size())throw psprecomp::Error("Short PRX read");
                return pspnative::module_digest(bytes);
            });
            modules.bind_disc_descriptors([&storage](unsigned fd)->std::string {
                auto bytes=storage->disc_module(fd);
                return bytes?pspnative::module_digest(*bytes):std::string{};
            });
        }
        storage=std::make_unique<pspnative::StorageServices>(kernel,disc?&*disc:nullptr,memory_stick_root);
        bool captured=false;auto next_capture=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        // One compact line per second: guest-visible frame rate plus exclusive host cost per component.
        struct PerfSample {std::chrono::steady_clock::time_point at;pspnative::CostClock::Totals costs,ge_costs;std::uint64_t frames,lists,pixels,triangles,ticks,vblank_waits,cpu,draws,pumps,stalls,avc,pictures,atrac,pcm_submitted,pcm_played,parallel_pixels;};
        auto perf_sample=[&](std::chrono::steady_clock::time_point at){
            const auto pcm=audio.statistics();
            return PerfSample{at,pspnative::CostClock::instance().snapshot(),ge.thread_costs(),display.changed_images,ge.completed_lists,ge.pixels,ge.triangles,kernel.ticks,display.vblank_waits,process_usage().cpu_100ns,ge.draws,ge.pumps,ge.stall_breaks,mpeg.avc_units,mpeg.avc_pictures,mpeg.atrac_units,pcm.submitted,pcm.played,ge.parallel_pixels};
        };
        const auto session_start=std::chrono::steady_clock::now();auto last_perf=perf_sample(session_start);
        // PSP_NATIVE_HLE_COUNTS prints the most frequent HLE imports of each Perf second.
        const bool hle_counts=std::getenv("PSP_NATIVE_HLE_COUNTS")!=nullptr;std::vector<std::uint64_t> last_hle_calls,last_idle_waits;std::array<std::uint64_t,8> last_channel_pcm{};
#if __has_include(<native_achievements.hpp>)
        pspnative::GameAchievements<> achievements;
#endif
        kernel.pump=[&]{
            pspnative::CostScope host_cost(pspnative::Cost::Host);
            window.pump();
            if(window.take_raster_toggle()){
                ge.toggle_parallel();std::cout<<"GE parallel="<<ge.parallel_enabled()<<" lists="<<ge.completed_lists<<" ge_ns="<<ge.pump_nanoseconds<<'\n';
            }
            audio.pump();storage->pump();controller.pump();ge.pump();display.pump();devices.pump();const auto now=std::chrono::steady_clock::now();
#if __has_include(<native_achievements.hpp>)
            achievements.pump(display.presentations,machine.memory());
#endif
            if(now-last_perf.at>=std::chrono::seconds(1)){
                const auto sample=perf_sample(now);const double wall=std::chrono::duration<double,std::milli>(sample.at-last_perf.at).count();
                const auto memory=process_usage();
                std::ostringstream line;line<<std::fixed<<std::setprecision(1)<<"Perf: t="<<std::chrono::duration<double>(now-session_start).count()<<" wall_ms="<<wall
                    <<" fps="<<(sample.frames-last_perf.frames)*1000.0/wall<<" lists="<<sample.lists-last_perf.lists<<" vwaits="<<sample.vblank_waits-last_perf.vblank_waits
                    <<" kpixels="<<(sample.pixels-last_perf.pixels)/1000<<" parallel_kpixels="<<(sample.parallel_pixels-last_perf.parallel_pixels)/1000<<" triangles="<<sample.triangles-last_perf.triangles<<" ticks="<<sample.ticks-last_perf.ticks
                    <<" draws="<<sample.draws-last_perf.draws<<" pumps="<<sample.pumps-last_perf.pumps<<" stalls="<<sample.stalls-last_perf.stalls
                    <<" avc="<<sample.avc-last_perf.avc<<" pictures="<<sample.pictures-last_perf.pictures<<" atrac="<<sample.atrac-last_perf.atrac<<" video_pts_s="<<mpeg.video_pts/90000.0
                    <<" pcm_in="<<sample.pcm_submitted-last_perf.pcm_submitted<<" pcm_out="<<sample.pcm_played-last_perf.pcm_played;
                {const auto channels=audio.statistics();for(unsigned i=0;i<8;++i)if(const auto submitted=channels.channel_submitted[i]-last_channel_pcm[i])line<<" pcm_ch"<<i<<'x'<<channels.channel_samples[i]<<'='<<submitted;last_channel_pcm=channels.channel_submitted;
                    line<<" mix="<<channels.mixed<<" sent="<<channels.sent<<" device="<<channels.device
                        <<" pad_frames="<<channels.padding<<" drain="<<channels.drained<<" clip="<<channels.clipped<<" idle_pcm="<<channels.empty;}
                for(unsigned i=0;i<sample.costs.size();++i)line<<' '<<pspnative::cost_names[i]<<"_ms="<<(sample.costs[i]-last_perf.costs[i])/1e6;
                if(ge.threaded())for(const auto cost:{pspnative::Cost::Ge,pspnative::Cost::GeWait,pspnative::Cost::Idle})
                    line<<" ge_thread_"<<pspnative::cost_names[unsigned(cost)]<<"_ms="<<(sample.ge_costs[unsigned(cost)]-last_perf.ge_costs[unsigned(cost)])/1e6;
                {   // The imports most often holding threads while every guest thread waited and the host slept.
                    last_idle_waits.resize(kernel.idle_waits.size());std::vector<std::pair<std::uint64_t,std::size_t>> idle;
                    for(std::size_t i=0;i<kernel.idle_waits.size();++i)if(const auto delta=kernel.idle_waits[i]-last_idle_waits[i])idle.emplace_back(delta,i);
                    std::sort(idle.rbegin(),idle.rend());line<<" idle_waits=";
                    for(std::size_t i=0;i<idle.size()&&i<4;++i)line<<(i?",":"")<<kernel.hle_names[idle[i].second].substr(kernel.hle_names[idle[i].second].find("::")+2)<<':'<<idle[i].first;
                    last_idle_waits=kernel.idle_waits;
                }
                line<<" proc_cpu="<<(sample.cpu-last_perf.cpu)/1e4/wall<<" ws_mb="<<(memory.resident>>20)<<" private_mb="<<(memory.committed>>20)<<" last_open="<<storage->last_open<<" opened="<<storage->opened<<'\n';storage->opened.clear();
                std::cout<<line.str();last_perf=sample;
                if(hle_counts){
                    last_hle_calls.resize(kernel.hle_calls.size());std::vector<std::pair<std::uint64_t,std::size_t>> calls;
                    for(std::size_t i=0;i<kernel.hle_calls.size();++i)if(const auto delta=kernel.hle_calls[i]-last_hle_calls[i])calls.emplace_back(delta,i);
                    std::sort(calls.rbegin(),calls.rend());std::ostringstream counts;counts<<"HLE calls:";
                    for(std::size_t i=0;i<calls.size()&&i<16;++i)counts<<' '<<kernel.hle_names[calls[i].second]<<'='<<calls[i].first;
                    std::cout<<counts.str()<<std::endl;last_hle_calls=kernel.hle_calls;
                }
            }
            if(display.nonzero_frames>=30&&(!captured||now>=next_capture)){
                captured=true;next_capture=now+std::chrono::seconds(15);
                std::cout<<"Progress: pc="<<psprecomp::hex32(cpu.pc)<<" thread="<<psprecomp::runtime_thread_uid()<<" disc_bytes="<<storage->read_bytes<<" last_open="<<storage->last_open<<" display="<<display.presentations<<" buttons="<<controller.button_samples
                    <<" scanout_changes="<<display.changed_images<<" framebuffer_sets="<<display.framebuffer_sets
                    <<" ge_lists="<<ge.completed_lists<<" ge_draws="<<ge.draws<<" ge_pixels="<<ge.pixels<<" ge_triangles="<<ge.triangles<<" ge_ns="<<ge.pump_nanoseconds<<" parallel="<<ge.parallel_enabled()<<" parallel_jobs="<<ge.parallel_jobs<<" lanes="<<ge.raster_lanes()<<'\n';
                if(captures)try{window.capture(capture_root);}catch(const std::exception& error){std::cerr<<"Frame capture: "<<error.what()<<'\n';}
            }
            kernel.host_busy=ge.busy();
            if(window.take_home()&&kernel.exit_callback)kernel.notify(kernel.exit_callback,0);
            if(window.closing()&&!kernel.exit_callback)machine.stop("Host requested session close");
            if(now>=deadline)machine.stop("Session duration limit reached");
        };
        deadline=seconds?std::chrono::steady_clock::now()+std::chrono::seconds(seconds):std::chrono::steady_clock::time_point::max();
        kernel.boot(image.runtime_entry(pspnative::module_load_base),argument,
                    pspnative::module_start_thread(machine.memory(),pspnative::prx_functions(machine.memory(),*info,true)));
#if __has_include(<native_achievements.hpp>)
        if(disc && disc->container()=="iso9660")achievements.start(argv[2],seconds,display.presentations);
#endif
        std::cout << "Executing original module " << info->name << " entry=" << psprecomp::hex32(image.runtime_entry(pspnative::module_load_base)) << '\n';
        auto capture=[&]{if(captures&&display.nonzero_frames)try{window.capture(capture_root);}catch(const std::exception& error){std::cerr<<"Frame capture: "<<error.what()<<'\n';}};
        auto report=[&]{
        std::cout<<"Storage: read_bytes="<<storage->read_bytes<<" last_open="<<storage->last_open<<'\n';
        const auto audio_stats=audio.statistics();std::cout<<"Audio: submitted="<<audio_stats.submitted<<" played="<<audio_stats.played<<" nonzero="<<audio_stats.nonzero<<'\n';
        std::cout<<"GE: commands="<<ge.commands<<" draws="<<ge.draws<<" clears="<<ge.clears<<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<" triangles="<<ge.triangles<<" culled="<<ge.culled_triangles<<" inputs="<<ge.fragment_inputs<<" colored_inputs="<<ge.colored_inputs<<"; display="<<display.presentations<<" colored="<<display.nonzero_frames<<"; controls="<<controller.reads<<" active="<<controller.active_samples<<" buttons="<<controller.button_samples<<'\n';
        };
        // The session deadline bounds execution; a dispatch count would end faster sessions early.
        try{machine.run(cpu.pc,std::numeric_limits<std::uint64_t>::max());}catch(...){capture();report();throw;}
        capture();report();
        std::cerr << machine.stop_reason() << " pc=" << psprecomp::hex32(cpu.pc) << " ra=" << psprecomp::hex32(cpu.gpr[31])
            << " a0=" << psprecomp::hex32(cpu.gpr[4]) << " a1=" << psprecomp::hex32(cpu.gpr[5])
            << " a2=" << psprecomp::hex32(cpu.gpr[6]) << " a3=" << psprecomp::hex32(cpu.gpr[7]) << '\n';
        return kernel.exited?0:1;
    } catch (const std::exception& e) { std::cerr << "psp-session: " << e.what() << '\n';return 1; }
}
