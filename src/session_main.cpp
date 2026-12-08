#include "prepared_module.hpp"
#include "psp_kernel.hpp"
#include "psp_storage.hpp"
#include "psp_media.hpp"
#include "psp_sas.hpp"
#include "psp_mpeg.hpp"
#include "psp_audio.hpp"
#include "psp_devices.hpp"
#include "psp_controls.hpp"
#include "psp_ge.hpp"
#include "psp_display.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"
#include "psprecomp/program_analysis.hpp"
#include "psprecomp/sha256.hpp"
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>

namespace {
std::chrono::steady_clock::time_point deadline;
void heartbeat(std::uint64_t, std::uint32_t) {
    if (std::chrono::steady_clock::now() >= deadline)
        throw psprecomp::Error("Session duration limit reached");
}
}

int wmain(int argc, wchar_t** argv) {
    std::cout.setf(std::ios::unitbuf);
    try {
        if (argc < 2 || argc > 3) { std::cerr << "Usage: psp-session <prepared module.elf> [original UMD ISO]\n";return 2; }
        unsigned seconds=60;
        if(const auto* text=std::getenv("PSP_NATIVE_SESSION_SECONDS")){const std::string_view value{text};const auto parsed=std::from_chars(value.data(),value.data()+value.size(),seconds);if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||seconds<1||seconds>3600)throw psprecomp::Error("PSP_NATIVE_SESSION_SECONDS must be an integer from 1 to 3600");}
        const std::filesystem::path input = argv[1];
        if (psprecomp::sha256_file(input) != pspnative::module_sha256)
            throw psprecomp::Error("Module differs from the compiled AOT source");
        // shortcut: /Od corpus frames overflow a 1 MiB host stack at the SDK's 48-level default; qualify optimized chaining separately.
        if(!std::getenv("PSPRECOMP_CHAIN_DEPTH"))_putenv_s("PSPRECOMP_CHAIN_DEPTH","1");
        psprecomp::Runtime machine;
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
        pspnative::Kernel kernel(machine,image,pspnative::module_load_base);
        pspnative::UtilityModules modules(kernel);
        pspnative::MediaServices media(kernel,modules);
        pspnative::SasServices sas(kernel,modules);
        pspnative::MpegServices mpeg(kernel,modules);
        pspnative::AudioServices audio(kernel);
        pspnative::DeviceServices devices(kernel,argc==3);
        pspnative::HostWindow window;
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
        pspnative::GeServices ge(kernel,direct_raster_memory,raster_threads);
        std::cout<<"GE: software; raster memory="<<(direct_raster_memory?"validated live views":"checked")<<" requested CPU lanes="<<raster_threads<<'\n';
        pspnative::DisplayServices display(kernel,window);
        std::optional<pspnative::Content> disc;
        std::unique_ptr<pspnative::StorageServices> storage;
        if(argc==3) {
            disc.emplace(std::filesystem::path(argv[2]));bool matched=false;
            for(std::size_t i=0;i<disc->entries().size();++i) {
                const auto& entry=disc->entries()[i];
                if(entry.size!=image.bytes().size() || disc->format(entry)!="elf")continue;
                std::vector<std::uint8_t> bytes(entry.size);
                if(disc->read_entry(i,0,bytes)==bytes.size() && bytes==image.bytes()){matched=true;break;}
            }
            if(!matched)throw psprecomp::Error("Mounted disc does not contain the compiled original module");
        }
        storage=std::make_unique<pspnative::StorageServices>(kernel,disc?&*disc:nullptr,pspnative::memory_stick_root);
        bool captured=false;auto next_capture=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        kernel.pump=[&]{
            window.pump();
            if(window.take_raster_toggle()){
                ge.toggle_parallel();std::cout<<"GE parallel="<<ge.parallel_enabled()<<" lists="<<ge.completed_lists<<" ge_ns="<<ge.pump_nanoseconds<<'\n';
            }
            storage->pump();controller.pump();ge.pump();display.pump();const auto now=std::chrono::steady_clock::now();
            if(display.nonzero_frames>=30&&(!captured||now>=next_capture)){
                captured=true;next_capture=now+std::chrono::seconds(15);
                std::cout<<"Progress: pc="<<psprecomp::hex32(cpu.pc)<<" thread="<<psprecomp::runtime_thread_uid()<<" disc_bytes="<<storage->read_bytes<<" last_open="<<storage->last_open<<" display="<<display.presentations<<" buttons="<<controller.button_samples
                    <<" scanout_changes="<<display.changed_images<<" framebuffer_sets="<<display.framebuffer_sets
                    <<" ge_lists="<<ge.completed_lists<<" ge_draws="<<ge.draws<<" ge_pixels="<<ge.pixels<<" ge_triangles="<<ge.triangles<<" ge_ns="<<ge.pump_nanoseconds<<" parallel="<<ge.parallel_enabled()<<" parallel_jobs="<<ge.parallel_jobs<<" lanes="<<ge.raster_lanes()<<'\n';
                try{window.capture(pspnative::capture_root);}catch(const std::exception& error){std::cerr<<"Frame capture: "<<error.what()<<'\n';}
            }
            if(window.take_home()&&kernel.exit_callback)kernel.notify(kernel.exit_callback,0);
            if(window.closing()&&!kernel.exit_callback)machine.stop("Host requested session close");
            if(now>=deadline)machine.stop("Session duration limit reached");
        };
        deadline=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);
        kernel.boot(image.runtime_entry(pspnative::module_load_base),argument);
        std::cout << "Executing original module " << info->name << " entry=" << psprecomp::hex32(image.runtime_entry(pspnative::module_load_base)) << '\n';
        auto capture=[&]{if(display.nonzero_frames)try{window.capture(pspnative::capture_root);}catch(const std::exception& error){std::cerr<<"Frame capture: "<<error.what()<<'\n';}};
        auto report=[&]{
        const auto audio_stats=audio.statistics();std::cout<<"Audio: submitted="<<audio_stats.submitted<<" played="<<audio_stats.played<<" nonzero="<<audio_stats.nonzero<<'\n';
        std::cout<<"GE: commands="<<ge.commands<<" draws="<<ge.draws<<" clears="<<ge.clears<<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<" triangles="<<ge.triangles<<" culled="<<ge.culled_triangles<<" inputs="<<ge.fragment_inputs<<" colored_inputs="<<ge.colored_inputs<<"; display="<<display.presentations<<" colored="<<display.nonzero_frames<<"; controls="<<controller.reads<<" active="<<controller.active_samples<<" buttons="<<controller.button_samples<<'\n';
        };
        try{machine.run(cpu.pc,100'000'000);}catch(...){capture();report();throw;}
        capture();report();
        std::cerr << machine.stop_reason() << " pc=" << psprecomp::hex32(cpu.pc) << " ra=" << psprecomp::hex32(cpu.gpr[31])
            << " a0=" << psprecomp::hex32(cpu.gpr[4]) << " a1=" << psprecomp::hex32(cpu.gpr[5])
            << " a2=" << psprecomp::hex32(cpu.gpr[6]) << " a3=" << psprecomp::hex32(cpu.gpr[7]) << '\n';
        return kernel.exited?0:1;
    } catch (const std::exception& e) { std::cerr << "psp-session: " << e.what() << '\n';return 1; }
}
