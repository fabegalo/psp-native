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
#include "psp_audio.hpp"
#include "host_window.hpp"
#include "psp_controls.hpp"
#include "psp_display.hpp"
#include "verified_exchange.hpp"
#endif
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
#ifdef _WIN32
// Only for the disposable, keyless version-1 roundtrip. No game entry runs.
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
    const bool allowed=(cmd==4&&(slot==3||slot==4||slot==5))||
        (cmd==7&&(slot==4||slot==83))||((cmd==5||cmd==8)&&slot==256);
    require(allowed&&size==length-20&&size%16==0&&mem.load32(in)==(encrypt?4:5)&&
            (capacity==length||(!encrypt&&capacity==size)),"Unexpected KIRK reference header");
    const auto written=encrypt?length:size;
    pspnative::host::verified_exchange(_wgetenv(L"PSP_NATIVE_SAVEDATA_TOOL"),
        std::getenv("PSP_NATIVE_SAVEDATA_SHA256"),length,std::to_wstring(cmd)+L" "+std::to_wstring(size),
        [&](auto* data){mem.copy_out(in,{data,length});},
        [&](auto* data){
            mem.dcache_range(out,written,true,true);
            mem.device_copy_in(out,{data,written});
        });
    kernel.result(0);
}
#endif
template<class F> void reject(F f){
    try{f();}catch(const psprecomp::Error&){return;}
    throw std::runtime_error("Invalid AOT input accepted");
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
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
        int first_arg=vsh?4:start?3:1;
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
        if(argc<=first_arg||(argc-first_arg)%5)throw std::runtime_error("Expected PRX, library, source hash, library hash and base per module");
        std::vector<AotArtifact> artifacts;
        for(int i=first_arg;i<argc;i+=5){
            auto text=[&](int offset){return std::filesystem::path(argv[i+offset]).string();};
            artifacts.push_back({argv[i],argv[i+1],text(2),text(3),static_cast<unsigned>(std::stoul(text(4),nullptr,0))});
        }
        psprecomp::Runtime runtime;
        auto game=guest.empty()?psprecomp::Elf32Image::from_bytes(fixture_elf()):psprecomp::Elf32Image::from_file(guest);
        if(guest.empty())game.load_into(runtime.memory());
        else{
            const auto reloc=game.load_and_relocate(runtime.memory(),base);
            require(!reloc.invalid&&!reloc.unsupported,"Guest relocation failed");
            std::cout<<"Guest ELF mapped without executing game code\n";
        }
        runtime.memory().enable_data_cache();
        Kernel kernel(runtime,game,base);
        std::optional<Content> disc;
        // scripts/psp.py --umd: an original game disc in the drive at power on, read in place.
        if(const char* umd=vsh?std::getenv("PSP_NATIVE_VSH_UMD"):nullptr)disc.emplace(std::filesystem::path(umd));
        std::optional<StorageServices> storage;
        std::string title;
        auto& memory=runtime.memory();
        unsigned info=0;
        if(vsh||savedata){
            info=kernel.allocate(256,256,true);
            require(info!=0,"No memory for GameInfo");
            memory.zero(info,256);
            memory.store32(info,220);
            kernel.bind("SysMemForKernel",0xEF29061C,"sceKernelGetGameInfo",[&kernel,info]{kernel.result(info);});
        }
        if(savedata){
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
        std::map<std::string,AotArtifact> flash_files;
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
                require(flash_files.emplace("flash0:/"+path.generic_string(),a).second,"Duplicate firmware path");
            }
            const auto state=std::filesystem::path(argv[3]);
            // Empty disposable storage, or a console state from an earlier boot (its flash1, ms0 and the
            // IdStorage the user imported for this console).
            require(std::filesystem::is_directory(state),"Expected console storage");
            for(const auto& entry:std::filesystem::directory_iterator(state))
                require(entry.is_directory()&&(entry.path().filename()=="flash1"||entry.path().filename()=="ms0"||
                        entry.path().filename()=="idstorage")||entry.is_regular_file()&&entry.path().filename()=="console.json",
                        "Unexpected console state entry");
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
#ifdef _WIN32
        AudioServices audio(kernel);
        HostWindow window;
        ControllerServices controller(kernel,window);
        DisplayServices display(kernel,window);
        if(vsh)display.boot_mode();
#endif
        GeServices ge(kernel,false,1,false);
        const auto initial=runtime.function_count();
        AotModules modules(kernel);
        // The utility owns this lock during an actual dialog. For isolated
        // module cycles the caller reserves partition 5 through the same HLE.
        const bool reserve_volatile=!savedata&&std::any_of(artifacts.begin(),artifacts.end(),
            [](const auto& a){return a.base>=0x08400000&&a.base<0x08800000;});
        auto volatile_call=[&](unsigned nid){
            auto& cpu=runtime.cpu();
            cpu.gpr[4]=cpu.gpr[5]=cpu.gpr[6]=0;
            runtime.invoke_import("sceSuspendForUser",nid,cpu);
            require(cpu.gpr[2]==0,"Volatile partition request failed");
        };
        if(reserve_volatile)volatile_call(0x3E0271D3);
        auto bad=artifacts.front();
        bad.library_hash[0]^=1;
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
        const bool user_visible=pc>=0x08400000;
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
            const auto bound=bind_firmware_aliases(kernel,flash,"_01g");
            std::cout<<"Firmware driver aliases="<<bound.aliases<<" constant exports="<<bound.constants<<std::endl;
            modules.bind_firmware(services,devices,flash_files);
            artifacts.resize(boot_count);
        }
        if(savedata){
            std::map<std::string,AotArtifact> files;
            const auto flash=artifacts.front().image.parent_path().parent_path();
            require(flash.filename()=="F0","Expected a common firmware root");
            storage->mount_flash(flash);
            devices.load_font_registry(psprecomp::Elf32Image::from_file(flash/"vsh/module/vshmain.prx"));
            for(const auto& a:artifacts){
                const auto path=a.image.lexically_relative(flash);
                require(!path.empty()&&*path.begin()!="..","Mixed firmware roots");
                require(files.emplace("flash0:/"+path.generic_string(),a).second,"Duplicate firmware path");
            }
#ifdef _WIN32
            if((save||reload)&&_wgetenv(L"PSP_NATIVE_SAVEDATA_TOOL")){
                const auto* temp=_wgetenv(L"PSP_NATIVE_PROBE_STICK");
                require(temp&&std::filesystem::equivalent(temp,argv[sfo+9])&&
                        (!save||std::filesystem::is_empty(std::filesystem::path(temp)/"PSP"/"SAVEDATA")),
                        "Reference requires the disposable roundtrip stick");
                reference=[&kernel]{reference_request(kernel);};
            }
#endif
            modules.bind_firmware(services,devices,std::move(files),{},reference);
            artifacts.resize(1); // The firmware requests its own dependencies.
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
        const auto missing=modules.unresolved();
        std::map<std::string,unsigned> counts;
        for(const auto& [lib,nid]:missing)++counts[lib];
        std::cout<<"Resident PRXs="<<ids.size()<<" linked stubs="<<links<<" unbound NIDs="<<missing.size()<<"\n";
        for(const auto& [name,count]:counts)std::cout<<name<<" unbound="<<count<<"\n";
        if(start){
            // Isolated diagnostic thread, using the same options as Kernel::boot.
            const auto count=std::stoul(std::filesystem::path(argv[2]).string());
            require(count&&count<=ids.size(),"Invalid startup count");
#ifdef _WIN32
            bool captured=false;
            const auto* capture_dir=_wgetenv(L"PSP_NATIVE_CAPTURE_DIR");
            auto capture=[&]{
                if(!captured&&capture_dir&&*capture_dir&&display.nonzero_frames&&std::wstring_view(capture_dir)!=L"none"){
                    window.capture(capture_dir);
                    captured=true;
                }
            };
#endif
            // After vshmain's module_start the firmware owns the session: run its
            // threads with display, GE, input, audio and storage until the bound.
            auto run_vsh=[&]()->int{
                unsigned seconds=20;
                if(const auto* text=std::getenv("PSP_NATIVE_VSH_SECONDS"))seconds=std::stoul(text);
                require(seconds>=1&&seconds<=3600,"PSP_NATIVE_VSH_SECONDS must be 1-3600");
                const auto deadline=kernel.now()+std::uint64_t(seconds)*1000000;
                auto last_report=kernel.now();
#ifdef _WIN32
                std::uint64_t captures=0;
                const bool capturing=capture_dir&&*capture_dir&&std::wstring_view(capture_dir)!=L"none";
                std::uint64_t next_capture=0;
#endif
                kernel.pump=[&]{
#ifdef _WIN32
                    window.pump();audio.pump();controller.pump();display.pump();
                    if(window.closing())runtime.stop("Host requested close");
                    if(capturing&&display.nonzero_frames&&kernel.now()>=next_capture&&captures<8){
                        window.capture(capture_dir);++captures;next_capture=kernel.now()+2500000;
                    }
#endif
                    ge.pump();devices.pump();
                    if(storage)storage->pump();
                    if(kernel.now()-last_report>=1000000){
                        last_report=kernel.now();
                        std::cout<<"VSH t="<<(last_report/100000)/10.0<<" ge_lists="<<ge.completed_lists<<" draws="<<ge.draws
#ifdef _WIN32
                                 <<" display="<<display.presentations<<" nonzero="<<display.nonzero_frames<<" changed="<<display.changed_images
#endif
                                 <<" last_open="<<storage->last_open<<std::endl;
                    }
                    if(kernel.now()>deadline)runtime.stop("VSH probe duration reached");
                };
                std::cout<<"Running original VSH threads"<<std::endl;
                do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
#ifdef _WIN32
                ge.drain();
                if(capturing&&display.nonzero_frames)window.capture(capture_dir);
                std::cout<<"Display nonzero frames="<<display.nonzero_frames<<" changed="<<display.changed_images<<" presented="<<display.presentations<<'\n'<<display.summary()<<'\n';
#endif
                std::cout<<"GE lists="<<ge.completed_lists<<" draws="<<ge.draws<<" triangles="<<ge.triangles
                         <<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<'\n';
                std::cout<<"Last storage request: "<<storage->last_open<<'\n'<<kernel.thread_summary();
                std::cout<<runtime.stop_reason()<<" pc="<<psprecomp::hex32(runtime.cpu().pc)<<std::endl;
                return runtime.stop_reason()=="VSH probe duration reached"?0:1;
            };
            for(unsigned step=0;step<(cycle?2*count:count);++step){
                const bool starting=step<count;
                const auto i=starting?step:2*count-step-1;
                // Account for the separate, hash-verified reference process per request.
                const auto deadline=kernel.now()+(reference?30000000:save||reload?12000000:5000000);
                kernel.pump=[&,deadline]{
#ifdef _WIN32
                    window.pump();audio.pump();controller.pump();display.pump();
                    // Capture before the back button starts the firmware's fade-out.
                    if(savedata&&capture_dir&&(window.controls().buttons&0x2000))capture();
                    if(window.closing())runtime.stop("Host requested close");
#endif
                    ge.pump();devices.pump();
                    if(storage)storage->pump();
                    if(kernel.now()>deadline)runtime.stop("PRX probe timeout");
                    // VSH modules leave resident threads; module_start itself must return.
                    else if(vsh&&modules.transition_done(ids[i]))runtime.stop("module_start returned");
                };
                std::cout<<(starting?"Starting":"Stopping")<<" PRX at "<<psprecomp::hex32(modules.entry(ids[i]))<<std::endl;
                modules.begin(ids[i],starting,32,256*1024,0x80000000);
                kernel.tick();
                reject([&]{modules.unload(ids[i]);});
                do{runtime.run(runtime.cpu().pc,vsh?UINT64_MAX:1000000);}while(vsh&&modules.service_request());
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
#ifdef _WIN32
                        window.pump();audio.pump();controller.pump();display.pump();
#endif
                        ge.pump();devices.pump();storage->pump();
                        if(kernel.call_done(uid))runtime.stop("init callback returned");
                    };
                    kernel.tick();
                    do{runtime.run(runtime.cpu().pc,UINT64_MAX);}while(modules.service_request());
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
#ifdef _WIN32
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
#endif
                poll=[&]{
                    if(!next){
                        next=status;
                        runtime.cpu().gpr[31]=caller;
#ifdef _WIN32
                        if(pending_frame){
                            ge.pump();ge.drain();
                            display_call(0x289D82FE,back,512,3,1);
                            back^=frame_bytes;
                            pending_frame=false;
                        }
                        runtime.invoke_import("sceDisplay",0x984C27E7,runtime.cpu());
#else
                        kernel.delay(16683);
#endif
                        return;
                    }
                    const auto call=next;
#ifdef _WIN32
                    if(call==update)begin_frame();
#endif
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
#ifdef _WIN32
                ge.drain();
                kernel.release(list,256);
#endif
                std::cout<<"GE lists="<<ge.completed_lists<<" draws="<<ge.draws<<" triangles="<<ge.triangles
                         <<" pixels="<<ge.pixels<<" colored="<<ge.colored_pixels<<std::endl;
                std::cout<<"Last storage request: "<<storage->last_open<<'\n';
#ifdef _WIN32
                std::cout<<"Display nonzero frames="<<display.nonzero_frames<<" changed="<<display.changed_images<<" presented="<<display.presentations<<'\n';
                if(completed&&!display.nonzero_frames)throw std::runtime_error("Savedata closed without visible output");
                capture();
#endif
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
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
