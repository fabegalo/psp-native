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
        // Bound native stack use; deeper optimized chaining still needs separate qualification.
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
        pspnative::GeServices ge(kernel);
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
        bool captured=false;auto interval_start=std::chrono::steady_clock::now(),next_capture=interval_start+std::chrono::seconds(15);
        std::chrono::steady_clock::duration ge_time{},display_time{};std::uint64_t previous_sets=0,previous_images=0;
        kernel.pump=[&]{
            window.pump();storage->pump();controller.pump();const auto ge_start=std::chrono::steady_clock::now();
            ge.pump();const auto display_start=std::chrono::steady_clock::now();ge_time+=display_start-ge_start;
            display.pump();const auto now=std::chrono::steady_clock::now();display_time+=now-display_start;
            if(display.nonzero_frames>=30&&(!captured||now>=next_capture)){
                captured=true;next_capture=now+std::chrono::seconds(15);
                std::cout<<"Progress: pc="<<psprecomp::hex32(cpu.pc)<<" thread="<<psprecomp::runtime_thread_uid()<<" disc_bytes="<<storage->read_bytes<<" last_open="<<storage->last_open<<" display="<<display.presentations<<" buttons="<<controller.button_samples<<'\n';
                const auto elapsed=std::chrono::duration<double>(now-interval_start).count();
                std::cout<<"Performance: interval_s="<<elapsed<<" guest_framebuffer_sets_per_s="<<(display.framebuffer_sets-previous_sets)/elapsed<<" changed_images_per_s="<<(display.changed_images-previous_images)/elapsed<<" ge_ms="<<std::chrono::duration<double,std::milli>(ge_time).count()<<" display_ms="<<std::chrono::duration<double,std::milli>(display_time).count()<<'\n';
                interval_start=now;previous_sets=display.framebuffer_sets;previous_images=display.changed_images;ge_time={};display_time={};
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
