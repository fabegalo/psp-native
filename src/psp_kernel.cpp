#include "psp_kernel.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace pspnative {
namespace {
Kernel* active;
constexpr unsigned no_memory=0x80020190, bad_priority=0x80020193, bad_stack=0x80020194;
constexpr unsigned bad_thread=0x80020198, bad_sema=0x80020199, bad_event=0x8002019a;
constexpr unsigned bad_mbx=0x8002019b, bad_pipe=0x8002019e, bad_fpl=0x8002019d, dormant=0x800201a2;
constexpr unsigned terminated=0x800201ac;
constexpr unsigned not_dormant=0x800201a4, wait_timeout=0x800201a8, deleted=0x800201b5;
constexpr unsigned illegal=0x800200d2;
constexpr unsigned bad_vpl=0x8002019c, bad_memsize=0x800201b8, bad_block=0x800201b6, bad_count=0x800201bd;
constexpr unsigned bad_mutex=0x800201c3, mutex_locked=0x800201c4, mutex_unlocked=0x800201c5;
constexpr unsigned mutex_overflow=0x800201c6, mutex_underflow=0x800201c7, mutex_recursive=0x800201c8;
constexpr unsigned wait_cancel=0x800201a9, bad_attr=0x80020191;
constexpr unsigned bad_alarm=0x8002019f, bad_vtimer=0x800201be, busy_vtimer=0x800201bf;
unsigned align_up(unsigned n,unsigned a) { return (n+a-1)&~(a-1); }
// The padded last blocks after `size` bytes in all, of which `rest` (below 64) are still in `data`.
template<class Block>
void digest_end(const std::uint8_t* data,std::size_t rest,std::uint64_t size,bool big_endian,Block block){
    std::uint8_t tail[128]{};
    if(rest)std::memcpy(tail,data,rest);
    tail[rest]=0x80;
    const std::size_t total=rest<56?64:128;
    for(int i=0;i<8;++i)tail[big_endian?total-1-i:total-8+i]=std::uint8_t(size*8>>(8*i));
    block(tail);if(total==128)block(tail+64);
}
struct Md5 {
    static constexpr unsigned size=16;
    std::uint32_t h[5]={0x67452301,0xefcdab89,0x98badcfe,0x10325476};
    void block(const std::uint8_t* b);
    void end(const std::uint8_t* data,std::size_t rest,std::uint64_t total){digest_end(data,rest,total,false,[&](const auto* b){block(b);});}
    std::uint8_t byte(unsigned i)const{return std::uint8_t(h[i/4]>>(8*(i%4)));}
};
struct Sha1 {
    static constexpr unsigned size=20;
    std::uint32_t h[5]={0x67452301,0xEFCDAB89,0x98BADCFE,0x10325476,0xC3D2E1F0};
    void block(const std::uint8_t* b);
    void end(const std::uint8_t* data,std::size_t rest,std::uint64_t total){digest_end(data,rest,total,true,[&](const auto* b){block(b);});}
    std::uint8_t byte(unsigned i)const{return std::uint8_t(h[i/4]>>(24-8*(i%4)));}
};
template<class Digest>
std::array<std::uint8_t,Digest::size> digest(std::span<const std::uint8_t> data){
    Digest state;std::size_t at=0;
    for(;data.size()-at>=64;at+=64)state.block(data.data()+at);
    state.end(data.data()+at,data.size()-at,data.size());
    std::array<std::uint8_t,Digest::size> out{};
    for(unsigned i=0;i<Digest::size;++i)out[i]=state.byte(i);
    return out;
}
// RFC 1321.
void Md5::block(const std::uint8_t* b){
    static constexpr std::uint32_t k[64]={
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static constexpr int r[64]={7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                                4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    std::uint32_t w[16];
    for(int i=0;i<16;++i)w[i]=b[4*i]|std::uint32_t(b[4*i+1])<<8|std::uint32_t(b[4*i+2])<<16|std::uint32_t(b[4*i+3])<<24;
    auto a=h[0],bb=h[1],c=h[2],d=h[3];
    for(int i=0;i<64;++i){
        std::uint32_t f;int g;
        if(i<16){f=(bb&c)|(~bb&d);g=i;}
        else if(i<32){f=(d&bb)|(~d&c);g=(5*i+1)&15;}
        else if(i<48){f=bb^c^d;g=(3*i+5)&15;}
        else{f=c^(bb|~d);g=(7*i)&15;}
        const auto t=a+f+k[i]+w[g];
        a=d;d=c;c=bb;bb+=(t<<r[i])|(t>>(32-r[i]));
    }
    h[0]+=a;h[1]+=bb;h[2]+=c;h[3]+=d;
}
// FIPS 180-4, used by the original registry among others.
void Sha1::block(const std::uint8_t* b){
    auto rol=[](std::uint32_t v,int n){return (v<<n)|(v>>(32-n));};
    std::uint32_t w[80];
    for(int i=0;i<16;++i)w[i]=std::uint32_t(b[4*i])<<24|std::uint32_t(b[4*i+1])<<16|std::uint32_t(b[4*i+2])<<8|b[4*i+3];
    for(int i=16;i<80;++i)w[i]=rol(w[i-3]^w[i-8]^w[i-14]^w[i-16],1);
    auto a=h[0],bb=h[1],c=h[2],d=h[3],e=h[4];
    for(int i=0;i<80;++i){
        const auto f=i<20?((bb&c)|(~bb&d)):i<40?(bb^c^d):i<60?((bb&c)|(bb&d)|(c&d)):(bb^c^d);
        const std::uint32_t k=i<20?0x5A827999:i<40?0x6ED9EBA1:i<60?0x8F1BBCDC:0xCA62C1D6;
        const auto t=rol(a,5)+f+e+k+w[i];e=d;d=c;c=rol(bb,30);bb=a;a=t;
    }
    h[0]+=a;h[1]+=bb;h[2]+=c;h[3]+=d;h[4]+=e;
}
}

const HardwareProfile& selected_profile(){
    const auto* name=std::getenv("PSP_NATIVE_MODEL");
    if(!name)return psp_1000;
    for(const auto* profile:{&psp_1000,&psp_2000,&psp_3000,&psp_go,&psp_street})if(profile->name==name)return *profile;
    throw psprecomp::Error("Unsupported PSP_NATIVE_MODEL: "+std::string(name));
}
Kernel::Partition Kernel::partition(unsigned id) const {
    if(large_vsh){
        if(id==1)return {1,0x08000000,0x00800000};
        if(id==2)return {2,0x08800000,0x03000000};
        if(id==5)return {5,0x0B800000,0x00800000};
        return {};
    }
    if(id==1)return {1,0x08000000,0x00400000};
    if(id==5)return {5,0x08400000,0x00400000};
    if(id==2)return {2,0x08800000,0x01800000};
    if(profile.ram_size>0x02000000){
        if(id==9)return {9,0x0A000000,0x01800000};
        if(id==8||id==12)return {8,0x0B800000,0x00400000};
    }
    return {};
}
unsigned Kernel::partition_at(unsigned address) const {
    for(const auto id:{1u,5u,2u,9u,8u})if(const auto part=partition(id);address-part.base<part.size)return id;
    return 0;
}
unsigned Kernel::partition_error(unsigned id) const {
    if(id==2||(id==5&&volatile_locked))return 0;
    const auto part=partition(id);
    if(part.size&&id!=5&&kernel_address(machine.cpu().pc))return 0;
    return id==3||id==4||(part.size&&id!=5)?0x800200d1u:illegal;
}
Kernel::Kernel(psprecomp::Runtime& runtime,const psprecomp::Elf32Image& image,unsigned base,const HardwareProfile& hardware,bool vsh)
    : machine(runtime),memory(runtime.memory()),profile(hardware),large_vsh(vsh&&hardware.ram_size>0x02000000) {
    if(active) throw psprecomp::Error("Only one console kernel may own the session");
    if(memory.size()!=profile.ram_size||memory.vram_bytes().size()!=profile.edram_size)
        throw psprecomp::Error("The machine's memory differs from its hardware profile");
    trace_all_hle=std::getenv("PSP_NATIVE_TRACE_ALL_HLE")!=nullptr;
    free_[partition(2).base]=partition(2).size;
    for(std::size_t i=0;i<image.segments().size();++i) {
        const auto& segment=image.segments()[i];
        if(segment.type==1 && segment.memory_size) reserve(image.segment_runtime_address(i,base),segment.memory_size);
    }
    const auto info=image.find_module_info(memory,base);
    if(!info) throw psprecomp::Error("Module information is required");
    gp_=info->gp;
    // The thread and callback return stubs are kernel code, as in the firmware: they take nothing from the game's
    // partition, and their code guard (which also covers the page before them) stays off the stacks at its top,
    // where every store would otherwise take the exact code-overlap check.
    return_pc_=allocate_firmware(1,256,256,false);callback_return_pc_=return_pc_+4;
    if(!return_pc_) throw psprecomp::Error("No memory for thread return trampolines");
    machine.register_function(return_pc_,&trampoline,"kernel.thread_return");
    machine.register_function(callback_return_pc_,&trampoline,"kernel.callback_return");
    memory.protect_executable(return_pc_,8);
    active=this;
    register_services();
    psprecomp::set_runtime_starvation_hook(&dispatch_tick,256);
}
std::string Kernel::format_guest(unsigned format_address,unsigned first) const {
    const auto format=memory.read_c_string(format_address,4096);std::ostringstream output;unsigned parameter=first;
    for(std::size_t i=0;i<format.size();++i) {
        if(format[i]!='%') {output<<format[i];continue;}
        if(++i>=format.size()) break;if(format[i]=='%'){output<<'%';continue;}
        bool zero=false,left=false;
        for(;i<format.size()&&(format[i]=='0'||format[i]=='-');++i)(format[i]=='0'?zero:left)=true;
        unsigned width=0;
        while(i<format.size() && format[i]>='0' && format[i]<='9') width=std::min(256u,width*10+unsigned(format[i++]-'0'));
        std::optional<unsigned> precision;
        if(i<format.size()&&format[i]=='.'){precision=0;++i;while(i<format.size()&&format[i]>='0'&&format[i]<='9')precision=std::min(4096u,*precision*10+unsigned(format[i++]-'0'));}
        if(i>=format.size()) break;
        if(parameter>=8)throw psprecomp::Error("Guest printf requires stack arguments");
        const auto value=arg(parameter++);std::string field;
        if(format[i]=='s'){field=memory.read_c_string(value,4096);if(precision&&field.size()>*precision)field.resize(*precision);}
        else if(format[i]=='d'||format[i]=='i') field=std::to_string(static_cast<int>(value));
        else if(format[i]=='u') field=std::to_string(value);
        else if(format[i]=='x'||format[i]=='X'||format[i]=='p'){std::ostringstream hex;hex<<(format[i]=='X'?std::uppercase:std::nouppercase)<<std::hex<<value;field=hex.str();}
        else if(format[i]=='c') field=std::string(1,char(value));
        else throw psprecomp::Error("Unsupported guest printf format");
        if(precision&&format[i]!='s'&&format[i]!='c'&&field.size()<*precision)field.insert(field.front()=='-'?1:0,*precision-field.size(),'0');
        if(field.size()<width){
            if(left)field.append(width-field.size(),' ');
            else if(zero&&!precision&&format[i]!='s'&&format[i]!='c')field.insert(field.front()=='-'?1:0,width-field.size(),'0');
            else field.insert(0,width-field.size(),' ');
        }
        output<<field;
    }
    auto text=output.str();if(text.size()>4096) throw psprecomp::Error("Guest printf budget exceeded");
    return text;
}
Kernel::~Kernel() {psprecomp::set_runtime_starvation_hook(nullptr,0);active=nullptr;}

unsigned Kernel::arg(unsigned i) const {return i<8 ? machine.cpu().gpr[4+i] : memory.load32(machine.cpu().gpr[29]+16+4*(i-8));}
void Kernel::result(std::uint64_t value) {machine.cpu().gpr[2]=static_cast<unsigned>(value);machine.cpu().gpr[3]=static_cast<unsigned>(value>>32);}
#ifdef _WIN32
// Auto-reset: a wake while the machine thread runs ends its next idle sleep at once, so none is lost.
static HANDLE wake_event(){static const HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);return event;}
#endif
// shortcut: other hosts sleep the whole interval (at most 1 ms); add a waitable wake when they are qualified.
void Kernel::wake_idle() {
#ifdef _WIN32
    if(const auto event=wake_event())SetEvent(event);
#endif
}
// shortcut: host-derived time supports bring-up; calibrate hardware cycles before timing qualification.
void Kernel::idle_sleep(std::uint64_t microseconds) {
    if(!microseconds)return;
#ifdef _WIN32
    // Sleep() rounds a 1 ms request up to about 2 ms even at 1 ms timer resolution; this timer is exact to ~0.3 ms.
    struct Timer {HANDLE handle=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);~Timer(){if(handle)CloseHandle(handle);}};
    static thread_local Timer timer;
    LARGE_INTEGER due;due.QuadPart=-std::int64_t(microseconds)*10;const HANDLE handles[]{timer.handle,wake_event()};
    if(timer.handle&&handles[1]&&SetWaitableTimer(timer.handle,&due,0,nullptr,nullptr,FALSE)){
        const auto woken=WaitForMultipleObjects(2,handles,FALSE,INFINITE);if(woken==WAIT_OBJECT_0||woken==WAIT_OBJECT_0+1)return;
    }
#endif
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
}
std::uint64_t Kernel::now() const {return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-epoch_).count();}
void Kernel::prx_jump(psprecomp::Runtime& machine,psprecomp::AllegrexContext& cpu){
    if(!active||&active->machine!=&machine)throw psprecomp::Error("PRX dispatch outside its session");
    const auto target=active->prx_targets_.at(machine.memory().canonical(cpu.pc));
    if(target){cpu.pc=target;return;}
    // The provider was unloaded: loadcore turns the stub into a call that reports the missing link.
    active->result(0x8002013a);cpu.pc=cpu.gpr[31];
}
bool Kernel::alias(const std::string& library,unsigned nid,const std::string& source_library,unsigned source_nid) {
    const auto it=services_.find({source_library,source_nid});
    if(it==services_.end()||machine.has_hle(library,nid)) return false;
    auto [name,function]=it->second;
    bind(library,nid,std::move(name),std::move(function));
    return true;
}
void Kernel::bind(std::string library,unsigned nid,std::string name,std::function<void()> function) {
    services_[{library,nid}]={name,function};
    const auto label=library+"::"+name;
    const auto cost=library=="sceAtrac3plus"||library=="sceSasCore"||library=="sceAudio"?Cost::Audio:library=="sceMpeg"?Cost::Video
        :library=="IoFileMgrForUser"||library=="sceUmdUser"?Cost::Io:library=="ThreadManForUser"||library=="ThreadManForKernel"||library=="SysMemUserForUser"||library=="UtilsForUser"||library=="Kernel_Library"||library=="InterruptManager"?Cost::Kernel:Cost::Other;
    const auto slot=hle_names.size();hle_names.push_back(label);hle_calls.push_back(0);idle_waits.push_back(0);
    machine.register_hle(std::move(library),nid,[this,label,cost,slot,function=std::move(function)](auto&,auto& cpu) {
        ++hle_calls[slot];
        if(traced_.size()<256 && traced_.insert(label).second) std::cout << "HLE " << label << '\n';
        const bool trace_all=trace_all_hle;
        if(trace_all)std::cout<<"CALL "<<label<<" a0="<<psprecomp::hex32(cpu.gpr[4])<<" a1="<<psprecomp::hex32(cpu.gpr[5])<<" ra="<<psprecomp::hex32(cpu.gpr[31])<<'\n';
        const auto token=psprecomp::capture_runtime_execution_context();const auto pc=cpu.pc;
        {CostScope scope(cost);const auto caller=calling_hle_;calling_hle_=unsigned(slot);function();calling_hle_=caller;}
        if(trace_all)std::cout<<"  -> "<<psprecomp::hex32(cpu.gpr[2])<<'\n';
        if(!machine.stopped() && psprecomp::runtime_execution_context_matches(token) && cpu.pc==pc) cpu.pc=cpu.gpr[31];
        if(!machine.stopped()) tick();
    });
}
void Kernel::reserve(unsigned first,unsigned size) {
    const std::uint64_t last=std::uint64_t(first)+size;
    for(auto it=free_.begin();it!=free_.end();) {
        const auto lo=it->first;const std::uint64_t hi=std::uint64_t(lo)+it->second;
        if(last<=lo || first>=hi) {++it;continue;}
        it=free_.erase(it);
        if(first>lo) free_[lo]=first-lo;
        if(last<hi) free_[static_cast<unsigned>(last)]=static_cast<unsigned>(hi-last);
    }
}
unsigned Kernel::game_info() {
    if(game_info_)return game_info_;
    game_info_=allocate_kernel(256);
    if(!game_info_)throw psprecomp::Error("No kernel memory for sysmem's game information");
    memory.zero(game_info_,256);
    if(game_info_seed.empty())memory.store32(game_info_,0xdc);
    else{
        if(game_info_seed.size()!=0xdc)throw psprecomp::Error("Carried game information is not 0xDC bytes");
        memory.copy_in(game_info_,game_info_seed);
    }
    return game_info_;
}

std::vector<std::uint8_t> Kernel::carried_game_info() {
    if(!game_info_&&game_info_seed.empty())return {};
    const auto block=game_info();
    if(!memory.load32(block+4))return {};
    std::vector<std::uint8_t> out(0xdc);memory.copy_out(block,out);return out;
}

std::vector<std::uint8_t> Kernel::vsh_parameter_block(std::vector<std::uint8_t> parameter) {
    if(parameter.empty())return parameter;
    if(parameter.size()<0x1c)throw psprecomp::Error("VSH parameter shorter than init's header");
    parameter.resize((parameter.size()+255)&~std::size_t(255));
    auto word=[&](std::size_t at,unsigned value){for(unsigned b=0;b<4;++b)parameter[at+b]=std::uint8_t(value>>(8*b));};
    word(0,unsigned(parameter.size()));word(4,0x20);word(0x14,0);word(0x18,0);
    return parameter;
}

unsigned Kernel::allocate(unsigned size,unsigned alignment,bool high) {
    if(!size || alignment<4 || (alignment&(alignment-1)) || size>partition(2).size) return 0;
    size=align_up(size,256);
    unsigned selected=0;
    for(const auto& [base,length]:free_) {
        if(length<size) continue;
        const auto candidate=high ? ((base+length-size)&~(alignment-1)) : align_up(base,alignment);
        if(candidate<base || std::uint64_t(candidate)+size>std::uint64_t(base)+length) continue;
        selected=candidate;if(!high) break;
    }
    if(selected) {reserve(selected,size);memory.zero(selected,size);}
    return selected;
}
void Kernel::release(unsigned address,unsigned size) {
    size=align_up(size,256);
    if(partition_at(address)!=2){
        for(auto it=prx_blocks_.begin();it!=prx_blocks_.end();++it){
            if(it->second!=std::pair(address,size))continue;
            memory.dcache_range(address,size,false,true);
            prx_blocks_.erase(it);
            return;
        }
        throw psprecomp::Error("Missing firmware allocation");
    }
    auto next=free_.lower_bound(address);
    if(next!=free_.end() && std::uint64_t(address)+size>next->first) throw psprecomp::Error("Overlapping kernel free");
    if(next!=free_.begin()) {auto previous=std::prev(next);if(std::uint64_t(previous->first)+previous->second>address) throw psprecomp::Error("Duplicate kernel free");
        if(previous->first+previous->second==address) {address=previous->first;size+=previous->second;free_.erase(previous);}}
    next=free_.lower_bound(address);
    if(next!=free_.end() && address+size==next->first) {size+=next->second;free_.erase(next);}
    free_[address]=size;
}
unsigned Kernel::allocate_firmware(unsigned part,unsigned size,unsigned alignment,bool high){
    const auto range=partition(part);
    if(range.id==2||!size||size>range.size||alignment>range.size)return 0;
    size=align_up(size,256);
    unsigned low=range.base,top=low+range.size;
    while(top>=low+size){
        const auto candidate=high?((top-size)&~(alignment-1)):align_up(low,alignment);
        if(candidate<low||candidate+size>top)return 0;
        bool busy=false;
        for(const auto& [uid,block]:prx_blocks_){
            if(block.first>=candidate+size||candidate>=block.first+block.second)continue;
            if(high)top=std::min(top,block.first);
            else low=std::max(low,block.first+block.second);
            busy=true;
        }
        if(busy)continue;
        memory.zero(candidate,size);
        prx_blocks_[new_uid()]={candidate,size};
        return candidate;
    }
    return 0;
}
unsigned Kernel::new_thread(std::string name,unsigned entry,unsigned priority,unsigned stack_size,unsigned attributes,unsigned stack_partition) {
    if(priority<8 || priority>119) return bad_priority;
    if(stack_size<512 || stack_size>memory.size()) return bad_stack;
    if(!machine.has_function(entry)) {machine.stop("Unprepared thread entry "+psprecomp::hex32(entry));return 0x80020192;}
    stack_size=align_up(stack_size,256);
    // SCE_KERNEL_TH_LOW_STACK (0x00400000) takes the stack from the low end of its partition.
    const bool high=!(attributes&0x00400000u);
    const auto stack=stack_partition==2?allocate(stack_size,256,high):allocate_firmware(stack_partition,stack_size,256,high);
    if(!stack) return no_memory;
    const auto id=next_id_++;
    auto& t=threads_[id];t.name=std::move(name);t.entry=entry;t.gp=gp_;t.priority=priority;t.stack=stack;t.stack_size=stack_size;t.attributes=attributes;
    for(const auto& [block,range]:prx_blocks_){
        if(memory.canonical(entry)-range.first<range.second&&
           memory.canonical(machine.cpu().pc)-range.first<range.second)t.gp=machine.cpu().gpr[28];
    }
    t.initial_priority=priority;
    t.working_directory=current_?threads_.at(current_).working_directory:"disc0:/";
    return id;
}
std::string& Kernel::working_directory() {return threads_.at(current_).working_directory;}
unsigned Kernel::object_type(unsigned id) const {
    const auto timer=timers_.find(id);
    return threads_.contains(id)?1:semaphores_.contains(id)?2:events_.contains(id)?3:mailboxes_.contains(id)?4:vpls_.contains(id)?5:
           pools_.contains(id)?6:pipes_.contains(id)?7:callbacks_.contains(id)?8:timer!=timers_.end()?timer->second.alarm?10:11:
           mutexes_.contains(id)?12:lwmutexes_.contains(id)?13:0;
}
unsigned Kernel::current_priority() const {return threads_.at(current_).priority;}
bool Kernel::can_run_io(unsigned priority) const {
    if(!interrupts_enabled||!dispatch_enabled_)return false;
    return std::none_of(threads_.begin(),threads_.end(),[priority](const auto& entry){const auto& t=entry.second;return (t.state==State::Running||t.state==State::Ready)&&t.priority<priority;});
}
void Kernel::start(unsigned id,unsigned size,unsigned pointer) {
    auto& t=threads_.at(id);t.cpu={};t.cpu.eat_vfpu_prefixes();
    // Account for the actual TLS, aligned argument packet, entry frame and
    // stack UID. A minimum-size thread still has room for short arguments.
    if(t.stack_size<512||size>t.stack_size||align_up(size,16)+256+64+4>t.stack_size)
        throw psprecomp::Error("Thread arguments exceed its stack");
    // PSP user-thread ABI reserves 256 bytes above the arguments for $k0 TLS.
    const unsigned local=t.stack+t.stack_size-256;
    memory.zero(local,256);
    memory.store32(local+192,id);memory.store32(local+200,t.stack);
    memory.store32(local+248,UINT32_MAX);memory.store32(local+252,UINT32_MAX);
    memory.store32(t.stack,id);t.cpu.gpr[26]=local;
    const unsigned arguments=local-align_up(size,16);
    t.cpu.gpr[29]=arguments-64;
    if(size) {std::vector<std::uint8_t> bytes(size);memory.copy_out(pointer,bytes);memory.copy_in(arguments,bytes);}
    t.cpu.gpr[4]=size;t.cpu.gpr[5]=size ? arguments : 0;
    t.cpu.gpr[28]=t.gp;t.cpu.gpr[31]=return_pc_;t.cpu.pc=t.entry;
    t.order=++order_;t.state=State::Ready;t.wait=Wait::None;
}
unsigned Kernel::start_call(std::string name,unsigned entry,unsigned gp,unsigned a0,unsigned a1,unsigned a2,
                            unsigned priority,unsigned stack_size,unsigned partition){
    const auto uid=new_thread(std::move(name),entry,priority,stack_size,0x80000000|0x1000,partition);
    if(uid>=0x80000000)throw psprecomp::Error("Cannot create firmware call thread "+psprecomp::hex32(uid));
    auto& t=threads_.at(uid);t.gp=gp;t.host_call=true;start(uid,0,0);
    t.cpu.gpr[4]=a0;t.cpu.gpr[5]=a1;t.cpu.gpr[6]=a2;
    return uid;
}
std::string Kernel::thread_summary() const {
    static constexpr const char* states[]{"dormant","ready","running","waiting","dead"};
    std::string out="interrupts="+std::string(interrupts_enabled?"on":"off")+" dispatch="+(dispatch_enabled_?"on":"off")
        +" interrupt_thread="+psprecomp::hex32(interrupt_thread_)+"\n";
    for(const auto& [uid,t]:threads_){
        if(t.state==State::Dead)continue;
        out+=psprecomp::hex32(uid)+" "+t.name+" "+states[int(t.state)]+" pri="+std::to_string(t.priority);
        if(t.state==State::Waiting){
            out+=" wait="+std::to_string(int(t.wait))+" id="+psprecomp::hex32(t.wait_id);
            if(t.wait_hle<hle_names.size())out+=" via "+hle_names[t.wait_hle];
        }
        out+=" pc="+psprecomp::hex32(t.cpu.pc)+" ra="+psprecomp::hex32(t.cpu.gpr[31])+"\n";
    }
    return out;
}
bool Kernel::call_done(unsigned uid) const {const auto it=threads_.find(uid);return it!=threads_.end()&&it->second.state==State::Dead;}
std::vector<std::pair<unsigned,unsigned>> Kernel::system_event_handlers(unsigned event) const {
    const unsigned types=event<0x10000?0xff00:0xff0000;
    std::vector<std::pair<unsigned,unsigned>> found;
    for(const auto area:system_events_)
        if(memory.load32(area+8)&types)found.emplace_back(memory.load32(area+12),memory.load32(area+16));
    return found;
}
std::optional<int> Kernel::collect_call(unsigned uid){
    auto& t=threads_.at(uid);
    if(t.state!=State::Dead)return {};
    const int status=t.exit_status;
    release(t.stack,t.stack_size);
    if(current_==uid)current_=0;
    threads_.erase(uid);
    return status;
}
void Kernel::boot(unsigned entry,std::string_view arguments,StartThread thread) {
    // modulemgr _PrologueModule: the module's own start thread parameters, the privilege bits replaced by
    // user mode. LEGO Batman asks for a 1 KiB stack; 256 KiB below user_main left its heap too small for
    // CHEMICALWORKS. _StartModule deletes the thread once it ends, so even the default stack returns.
    const auto id=new_thread("module_start",entry,thread.priority,thread.stack_size,0x80000000|(thread.attributes&0x0fffffffu));
    if(id>=0x80000000) throw psprecomp::Error("Cannot create initial thread");
    threads_.at(id).delete_on_exit=true;
    const auto buffer=allocate(static_cast<unsigned>(arguments.size()+1));
    memory.copy_in(buffer,std::span(reinterpret_cast<const std::uint8_t*>(arguments.data()),arguments.size()));memory.store8(buffer+static_cast<unsigned>(arguments.size()),0);
    start(id,static_cast<unsigned>(arguments.size()+1),buffer);release(buffer,static_cast<unsigned>(arguments.size()+1));schedule();
}
void Kernel::wake(Thread& t,unsigned value) {t.state=t.suspended?State::Suspended:State::Ready;t.wait=Wait::None;t.order=++order_;t.cpu.gpr[2]=value;if(t.timeout) memory.store32(t.timeout,t.due>now()?static_cast<unsigned>(t.due-now()):0);t.timeout=0;t.due=0;t.poll={};}
bool Kernel::event_match(Event& e,Thread& t) {
    const bool matched=(t.mode&1) ? (e.bits&t.count)!=0 : (e.bits&t.count)==t.count;
    if(!matched) return false;
    if(t.out) memory.store32(t.out,e.bits);
    if(t.mode&0x10) e.bits=0;
    else if(t.mode&0x20) e.bits&=~t.count;
    return true;
}
void Kernel::update_waiters() {
    const auto clock=now();
    for(auto& [id,t]:threads_) {
        if(t.state!=State::Waiting) continue;
        if(t.callbacks){waiting_callback(id,t);if(t.state!=State::Waiting)continue;}
        const bool pool_ready=t.wait==Wait::FixedPool&&pools_.contains(t.wait_id)&&!pools_.at(t.wait_id).free.empty();
        if(t.due && clock>=t.due && !pool_ready) {
            if(t.wait==Wait::LwMutex)memory.store32(t.out+12,memory.load32(t.out+12)-1);
            wake(t,t.wait==Wait::Delay?0:wait_timeout);continue;
        }
        if(t.wait==Wait::Semaphore) {auto it=semaphores_.find(t.wait_id);if(it!=semaphores_.end() && it->second.count>=int(t.count)) {it->second.count-=t.count;wake(t,0);}}
        else if(t.wait==Wait::Event) {auto it=events_.find(t.wait_id);if(it!=events_.end() && event_match(it->second,t)) wake(t,0);}
        else if(t.wait==Wait::ThreadEnd) {auto it=threads_.find(t.wait_id);if(it==threads_.end())wake(t,terminated);else if(it->second.state==State::Dead)wake(t,static_cast<unsigned>(it->second.exit_status));}
        else if(t.wait==Wait::Mailbox) {auto it=mailboxes_.find(t.wait_id);if(it!=mailboxes_.end() && !it->second.messages.empty()) {memory.store32(t.out,it->second.messages.front());it->second.messages.pop_front();wake(t,0);}}
        else if(t.wait==Wait::Sleep && t.wakeups) {--t.wakeups;wake(t,0);}
        else if(t.wait==Wait::FixedPool && !pools_.contains(t.wait_id)) wake(t,deleted);
        else if(t.wait==Wait::VarPool && !vpls_.contains(t.wait_id)) wake(t,deleted);
        else if(t.wait==Wait::Mutex && !mutexes_.contains(t.wait_id)) wake(t,deleted);
        else if(t.wait==Wait::Device && t.poll) {
            const auto value=t.poll();
            if(value) {
                if(t.wait_id) {
                    auto& event=events_.at(t.wait_id);event.bits|=t.count;
                    event_match(event,t);
                }
                wake(t,*value);
            }
        }
    }
    for(auto& [id,pool]:vpls_)for(;;) {
        // FIFO, or by priority with attribute 0x100; only the head waiter is served.
        Thread* best=nullptr;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::VarPool&&t.wait_id==id) {
            const auto priority=(pool.attributes&0x100)?t.priority:0;
            if(!best||std::pair(priority,t.order)<std::pair((pool.attributes&0x100)?best->priority:0,best->order))best=&t;
        }
        if(!best)break;
        const auto address=take_vpl(pool,best->count);
        if(!address)break;
        memory.store32(best->out,address);wake(*best,0);
    }
    // Waiters are served by the opposite call; this resumes those that ran a callback meanwhile.
    for(auto& [id,pipe]:pipes_)for(const bool receiving:{true,false}) {
        unsigned uid=0;
        while(auto* t=pipe_waiter(id,pipe,receiving,&uid)) {
            const bool whole=!(t->mode&1);
            const auto moved=pipe_transfer(id,pipe,receiving,t->out,t->count,whole);
            if(moved&&t->moved_to)memory.store32(t->moved_to,memory.load32(t->moved_to)+moved);
            if(whole?t->count!=0:!moved){if(moved)pipe.started=uid;break;}
            wake(*t,0);
        }
    }
    for(auto& [id,mutex]:mutexes_){
        if(mutex.owner&&(!threads_.contains(mutex.owner)||threads_.at(mutex.owner).state==State::Dead)){mutex.owner=0;mutex.count=0;}
        if(!mutex.owner)grant_mutex(mutex,id);
    }
    for(auto& [id,pool]:pools_)while(!pool.free.empty()) {
        Thread* best=nullptr;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::FixedPool&&t.wait_id==id) {
            const auto priority=(pool.attributes&0x100)?t.priority:0;
            if(!best||std::pair(priority,t.order)<std::pair((pool.attributes&0x100)?best->priority:0,best->order))best=&t;
        }
        if(!best)break;
        memory.store32(best->out,take_fpl(pool));wake(*best,0);
    }
}
unsigned Kernel::take_fpl(Pool& pool) {
    if(pool.free.empty())return 0;
    auto block=pool.free.lower_bound(pool.next);if(block==pool.free.end())block=pool.free.begin();
    const auto address=*block;pool.next=address+pool.stride;pool.free.erase(block);return address;
}
void Kernel::allocate_fpl(bool blocking,bool callbacks) {
    auto it=pools_.find(arg(0));if(it==pools_.end()){result(bad_fpl);return;}
    if(!memory.contains(arg(1),4)||(blocking&&arg(2)&&!memory.contains(arg(2),4))){result(0x800200d3);return;}
    if(blocking&&(!interrupts_enabled||!dispatch_enabled_)){result(0x800201a7);return;}
    if(!callbacks||!has_pending_callback())if(const auto address=take_fpl(it->second)){memory.store32(arg(1),address);result(0);return;}
    if(!blocking){result(no_memory);return;}
    if(it->second.free.empty()&&arg(2)&&!memory.load32(arg(2))){result(wait_timeout);return;}
    wait(Wait::FixedPool,arg(0),0,0,arg(1),arg(2),callbacks);
}
unsigned Kernel::take_vpl(VarPool& pool,unsigned size) {
    const auto need=static_cast<unsigned>(align_up(size,8)+8);
    for(auto it=pool.free.rbegin();it!=pool.free.rend();++it) {
        auto [start,length]=*it;
        if(length<need)continue;
        const auto block=start+length-need;
        if(length==need)pool.free.erase(start);else pool.free[start]=length-need;
        pool.used[block+8]=need;
        memory.store32(block,need);memory.store32(block+4,0);
        return block+8;
    }
    return 0;
}
void Kernel::allocate_vpl(bool blocking,bool callbacks) {
    auto it=vpls_.find(arg(0));if(it==vpls_.end()){result(bad_vpl);return;}
    auto& pool=it->second;const auto size=arg(1);
    if(!size||size>pool.size){result(bad_memsize);return;}
    if(!memory.contains(arg(2),4)||(blocking&&arg(3)&&!memory.contains(arg(3),4))){result(0x800200d3);return;}
    if(blocking&&(!interrupts_enabled||!dispatch_enabled_)){result(0x800201a7);return;}
    const bool queued=std::any_of(threads_.begin(),threads_.end(),[&](const auto& item){
        return item.second.state==State::Waiting&&item.second.wait==Wait::VarPool&&item.second.wait_id==arg(0);});
    if(!queued&&(!callbacks||!has_pending_callback()))if(const auto address=take_vpl(pool,size)){memory.store32(arg(2),address);result(0);return;}
    if(!blocking){result(no_memory);return;}
    if(arg(3)&&!memory.load32(arg(3))){result(wait_timeout);return;}
    wait(Wait::VarPool,arg(0),size,0,arg(2),arg(3),callbacks);
}
// Message pipes, threadman+0x9468 to +0xb16c. Senders queue by priority with attribute 0x100, receivers with 0x1000.
Kernel::Thread* Kernel::pipe_waiter(unsigned id,const MessagePipe& pipe,bool receiving,unsigned* found) {
    Thread* best=nullptr;const bool ranked=(pipe.attributes&(receiving?0x1000u:0x100u))!=0;
    for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::MessagePipe&&t.wait_id==id&&((t.mode&2)!=0)==receiving) {
        const bool first=uid==pipe.started;
        if(first||!best||std::pair(ranked?t.priority:0,t.order)<std::pair(ranked?best->priority:0,best->order)){best=&t;if(found)*found=uid;}
        if(first)break;
    }
    return best;
}
// Moves what it can between one side (advancing address and left), the waiters of the other side and the ring.
unsigned Kernel::pipe_transfer(unsigned id,MessagePipe& pipe,bool receiving,unsigned& address,unsigned& left,bool whole) {
    std::vector<std::uint8_t> bytes;
    const auto copy=[&](unsigned to,unsigned from,unsigned size){
        if(!size)return;
        bytes.resize(size);memory.copy_out(from,bytes);memory.copy_in(to,bytes);
    };
    const auto store=[&](unsigned& from,unsigned& size,unsigned n){
        const auto at=pipe.size?(pipe.read+pipe.used)%pipe.size:0,first=std::min(n,pipe.size-at);
        copy(pipe.base+at,from,first);copy(pipe.base,from+first,n-first);
        pipe.used+=n;from+=n;size-=n;
    };
    const auto moved=[&](Thread& t,unsigned n){if(n&&t.moved_to)memory.store32(t.moved_to,memory.load32(t.moved_to)+n);};
    const auto before=left;unsigned uid=0;
    if(!receiving) {
        while(left)if(auto* t=pipe_waiter(id,pipe,true,&uid)) {
            const auto n=std::min(left,t->count);
            copy(t->out,address,n);address+=n;left-=n;t->out+=n;t->count-=n;moved(*t,n);
            if((t->mode&1)||!t->count)wake(*t,0);else pipe.started=uid;
        } else break;
        const auto n=std::min(left,pipe.size-pipe.used);
        if(whole?n==left:n!=0)store(address,left,n);
        return before-left;
    }
    if(const auto n=std::min(left,pipe.used)) {
        const auto first=std::min(n,pipe.size-pipe.read);
        copy(address,pipe.base+pipe.read,first);copy(address+first,pipe.base,n-first);
        pipe.read=(pipe.read+n)%pipe.size;pipe.used-=n;address+=n;left-=n;
    }
    // Waiting senders hand over the rest and refill the ring.
    while(auto* t=pipe_waiter(id,pipe,false,&uid)) {
        const auto had=t->count;const bool part=(t->mode&1)!=0;bool served=left!=0;
        if(left){const auto n=std::min(left,t->count);copy(address,t->out,n);address+=n;left-=n;t->out+=n;t->count-=n;}
        const auto n=std::min(t->count,pipe.size-pipe.used);
        if((part&&n)||n==t->count){store(t->out,t->count,n);served=true;}
        moved(*t,had-t->count);
        if(!(part&&served)&&t->count){pipe.started=uid;break;}
        wake(*t,0);
    }
    return before-left;
}
void Kernel::use_pipe(bool receiving,bool blocking,bool callbacks) {
    const auto id=arg(0),size=arg(2),mode=arg(3),moved_to=arg(4),timeout=blocking?arg(5):0;
    auto address=arg(1),left=size;
    if((size&&!memory.contains(address,size))||(moved_to&&!memory.contains(moved_to,4))||(timeout&&!memory.contains(timeout,4))){
        result(0x800200d3);return;
    }
    if(mode>1){result(0x80020195);return;}
    if(blocking&&interrupt_thread_){result(0x80020064);return;}
    if(blocking&&(!interrupts_enabled||!dispatch_enabled_)){result(0x800201a7);return;}
    const auto it=pipes_.find(id);if(it==pipes_.end()){result(bad_pipe);return;}
    auto& pipe=it->second;
    if(pipe.size&&size>pipe.size){result(0x800201bc);return;}
    const bool whole=!mode;
    unsigned uid=0;const auto* ahead=pipe_waiter(id,pipe,receiving,&uid);
    const bool ranked=(pipe.attributes&(receiving?0x1000u:0x100u))!=0;
    const bool queued=ahead&&(!ranked||uid==pipe.started||threads_.at(current_).priority>=ahead->priority);
    if(!blocking) {
        const auto refused=receiving?0x800201b4u:0x800201b3u;
        std::uint64_t ready=receiving?pipe.used:pipe.size-pipe.used;
        for(const auto& [other,t]:threads_)
            if(t.state==State::Waiting&&t.wait==Wait::MessagePipe&&t.wait_id==id&&((t.mode&2)!=0)!=receiving)ready+=t.count;
        if(queued||(whole&&ready<size)){result(refused);return;}
        const auto moved=pipe_transfer(id,pipe,receiving,address,left,whole);
        if(moved_to)memory.store32(moved_to,moved);
        result((whole?left!=0:!moved)?refused:0);return;
    }
    const bool held=queued||(callbacks&&has_pending_callback());
    const auto moved=held?0:pipe_transfer(id,pipe,receiving,address,left,whole);
    if(moved_to)memory.store32(moved_to,moved);
    if(!held&&(whole?!left:moved!=0)){result(0);return;}
    if(moved)pipe.started=current_;
    threads_.at(current_).moved_to=moved_to;
    wait(Wait::MessagePipe,id,left,mode|(receiving?2u:0u),address,timeout,callbacks);
}
bool Kernel::grant_mutex(Mutex& mutex,unsigned id) {
    Thread* best=nullptr;unsigned best_id=0;
    for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Mutex&&t.wait_id==id) {
        const auto priority=(mutex.attributes&0x100)?t.priority:0;
        if(!best||std::pair(priority,t.order)<std::pair((mutex.attributes&0x100)?best->priority:0,best->order)){best=&t;best_id=uid;}
    }
    if(!best)return false;
    mutex.owner=best_id;mutex.count=static_cast<int>(best->count);wake(*best,0);return true;
}
void Kernel::lock_mutex(bool blocking,bool callbacks) {
    auto it=mutexes_.find(arg(0));if(it==mutexes_.end()){result(bad_mutex);return;}
    auto& mutex=it->second;const int count=static_cast<int>(arg(1));
    if(count<=0||(count>1&&!(mutex.attributes&0x200))){result(bad_count);return;}
    if(blocking&&arg(2)&&!memory.contains(arg(2),4)){result(0x800200d3);return;}
    if(mutex.owner&&(!threads_.contains(mutex.owner)||threads_.at(mutex.owner).state==State::Dead)){mutex.owner=0;mutex.count=0;}
    if(!mutex.owner){mutex.owner=current_;mutex.count=count;result(0);return;}
    if(mutex.owner==current_) {
        if(!(mutex.attributes&0x200)){result(blocking?mutex_recursive:mutex_locked);return;}
        if(mutex.count>0x7fffffff-count){result(mutex_overflow);return;}
        mutex.count+=count;result(0);return;
    }
    if(!blocking){result(mutex_locked);return;}
    if(arg(2)&&!memory.load32(arg(2))){result(wait_timeout);return;}
    wait(Wait::Mutex,arg(0),static_cast<unsigned>(count),0,0,arg(2),callbacks);
}
std::string Kernel::object_name(unsigned at) const {
    std::string name;
    for(unsigned i=0;i<31&&memory.contains(at+i,1);++i){const char c=static_cast<char>(memory.load8(at+i));if(!c)break;name.push_back(c);}
    return name;
}
std::uint64_t Kernel::timer_due(const Timer& timer) const {
    if(!timer.active||!timer.handler)return 0;
    if(timer.alarm)return std::max<std::uint64_t>(1,timer.schedule);
    const auto clock=now(),reads=timer.base+clock;
    if(timer.schedule<=reads)return clock;
    const auto left=timer.schedule-reads;return left>UINT64_MAX-clock?0:clock+left;
}
void Kernel::dispatch_timers() {
    if(timers_.empty()||!interrupts_enabled||interrupt_thread_)return;
    unsigned id=0;std::uint64_t due=UINT64_MAX;
    for(const auto& [uid,timer]:timers_)if(const auto at=timer_due(timer);at&&at<due){id=uid;due=at;}
    const auto clock=now();
    if(!id||due>clock)return;
    const auto timer=timers_.at(id);
    // threadman+0x1147C/+0x11574: an alarm handler takes its argument; a VTimer handler its UID, pointers to the
    // schedule and to the timer's clock (copied to the stack), and its argument.
    const auto prepare=[&](psprecomp::AllegrexContext& cpu){
        if(timer.alarm)return;
        const auto stack=(cpu.gpr[29]-16)&~15u;const std::uint64_t values[]{timer.schedule,clock+timer.base};
        for(unsigned i=0;i<2;++i){
            memory.store32(stack+8*i,static_cast<unsigned>(values[i]));memory.store32(stack+8*i+4,static_cast<unsigned>(values[i]>>32));
        }
        cpu.gpr[29]=stack;cpu.gpr[5]=stack;cpu.gpr[6]=stack+8;cpu.gpr[7]=timer.argument;
    };
    const auto finish=[this,id](unsigned value){
        running_timer_=0;const auto it=timers_.find(id);if(it==timers_.end())return;
        // The next call comes the returned microseconds after this schedule, 100 at the least; 0 ends the calls.
        if(value)it->second.schedule+=std::max(100u,value);
        else if(it->second.alarm)timers_.erase(it);
        else it->second.handler=0;
    };
    if(interrupt(timer.handler,timer.alarm?timer.argument:id,0,timer.gp,0,prepare,finish))running_timer_=id;
}
void Kernel::tick() {
    CostScope scope(Cost::Scheduler);++ticks;
    if(pump) pump();
    dispatch_timers();
    update_waiters();
    if(current_ && threads_.at(current_).state==State::Running) {
        if(!interrupts_enabled||!dispatch_enabled_) return;
        const auto priority=threads_.at(current_).priority;
        if(std::none_of(threads_.begin(),threads_.end(),[&](const auto& item){return item.second.state==State::Ready && item.second.priority<priority;})) return;
    }
    schedule();
}
void Kernel::schedule(bool rotate) {
    if(current_) {
        auto& old=threads_.at(current_);
        old.run_us+=now()-old.scheduled_at;
        if(old.state==State::Waiting)++old.releases;
    }
    if(current_ && threads_.at(current_).state==State::Running) {
        auto& old=threads_.at(current_);old.cpu=machine.cpu();old.state=State::Ready;if(rotate) old.order=++order_;
    }
    for(;;) {
        auto best=threads_.end();
        for(auto it=threads_.begin();it!=threads_.end();++it) if(it->second.state==State::Ready && (best==threads_.end() || std::pair(it->first==interrupt_thread_?0:it->second.priority,it->second.order)<std::pair(best->first==interrupt_thread_?0:best->second.priority,best->second.order))) best=it;
        if(best!=threads_.end()) {
            if(current_&&current_!=best->first&&threads_.at(current_).state==State::Ready)
                ++threads_.at(current_).preemptions;
            current_=best->first;best->second.state=State::Running;machine.cpu()=best->second.cpu;
            best->second.scheduled_at=now();
            if(best->second.replace_context){psprecomp::set_runtime_thread_identity(-1,"callback-ready");best->second.replace_context=false;}
            psprecomp::set_runtime_thread_identity(current_,best->second.name);
            // Threads that exited with sceKernelExitDeleteThread no longer run on their stacks.
            for(auto it=threads_.begin();it!=threads_.end();)
                if(it->first!=current_&&it->second.state==State::Dead&&it->second.delete_on_exit){release(it->second.stack,it->second.stack_size);it=threads_.erase(it);}
                else ++it;
            return;
        }
        // A suspended thread is blocked, not finished: interrupts and devices may still resume it.
        if(std::none_of(threads_.begin(),threads_.end(),[](const auto& item){return item.second.state==State::Waiting||item.second.state==State::Suspended;})) {machine.stop("All PSP threads exited");return;}
        if(machine.stopped()) return;
        // The PSP's kernel, its idle thread and interrupts share the 16 KiB data cache and push out lines the application
        // left dirty; this one runs on the host and touches none. Write them back whenever every thread sleeps: GTA: Vice
        // City Stories queues a GE list built three frames earlier and never written back.
        memory.dcache_all(true,false);
        // No guest thread can execute while all are blocked; devices and timers remain live.
        // Queued host device work (GE commands) continues without yielding a host timer slice.
        if(!host_busy){
            // Sleep to the earliest thread deadline, polling devices at least every millisecond.
            std::uint64_t wait=1000;const auto clock=now();
            for(const auto& [id,t]:threads_)if(t.state==State::Waiting){
                if(t.wait_hle<idle_waits.size())++idle_waits[t.wait_hle];
                if(t.due)wait=std::min(wait,t.due>clock?t.due-clock:0);
            }
            if(interrupts_enabled&&!interrupt_thread_)for(const auto& [id,timer]:timers_)
                if(const auto due=timer_due(timer))wait=std::min(wait,due>clock?due-clock:0);
            CostScope idle(Cost::Idle);idle_sleep(wait);
        }
        if(pump) pump();
        dispatch_timers();
        update_waiters();
    }
}
void Kernel::wait(Wait type,unsigned id,unsigned count,unsigned mode,unsigned out,unsigned timeout,bool cb) {
    if(!interrupts_enabled||!dispatch_enabled_) {result(0x800201a7);return;}
    auto& t=threads_.at(current_);result(0);machine.cpu().pc=machine.cpu().gpr[31];t.cpu=machine.cpu();
    t.state=State::Waiting;t.wait_hle=calling_hle_;t.wait=type;t.wait_id=id;t.count=count;t.mode=mode;t.out=out;t.timeout=timeout;t.callbacks=cb;
    t.order=++order_;
    t.due=timeout ? now()+memory.load32(timeout) : 0;schedule();
}
void Kernel::delay(std::uint64_t usec,bool cb) {
    if(!interrupts_enabled||!dispatch_enabled_) {result(0x800201a7);return;}
    auto& t=threads_.at(current_);result(0);machine.cpu().pc=machine.cpu().gpr[31];t.cpu=machine.cpu();t.state=State::Waiting;t.wait_hle=calling_hle_;t.wait=Wait::Delay;t.due=now()+std::max<std::uint64_t>(1,usec);t.callbacks=cb;t.timeout=0;schedule();
}
unsigned Kernel::create_event(std::string name,unsigned attributes,unsigned bits) {
    const auto id=new_uid();events_[id]={bits,attributes,bits,std::move(name)};return id;
}
void Kernel::wait_device(std::function<std::optional<unsigned>()> poll,bool callbacks,unsigned event,unsigned mask) {
    if(!interrupts_enabled||!dispatch_enabled_){result(0x800201a7);return;}
    if(!callbacks||!has_pending_callback())if(const auto value=poll()){result(*value);return;}
    auto& t=threads_.at(current_);result(0);machine.cpu().pc=machine.cpu().gpr[31];t.cpu=machine.cpu();
    // Firmware drivers block their callers on kernel events, and games read a waiting thread's status at any moment.
    // Services without an event of their own share this one; the UID is this runtime's, not the firmware's.
    if(!event){if(!device_event_)device_event_=create_event("SceDevice",0x200,0);event=device_event_;mask=1;}
    t.wait_id=event;t.count=mask;t.mode=0x20;t.out=0;
    t.state=State::Waiting;t.wait_hle=calling_hle_;t.wait=Wait::Device;t.poll=std::move(poll);t.due=0;t.timeout=0;t.callbacks=callbacks;schedule();
}
void Kernel::exit_thread(int status) {dispatch_enabled_=true;auto& t=threads_.at(current_);t.exit_status=status;t.state=State::Dead;t.wait=Wait::None;tick();}
void Kernel::trampoline(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu) {
    if(!active) throw psprecomp::Error("Missing PSP kernel owner");
    // A host call collected while it was current leaves its finished context in the CPU (collect_call); no thread
    // returns there, so the scheduler picks the next one, waiting for devices if none is ready.
    if(!active->current_){active->schedule();return;}
    if(cpu.pc==active->callback_return_pc_) {
        auto& t=active->threads_.at(active->current_);if(t.returns.empty()) throw psprecomp::Error("Callback return stack empty");
        const auto result=cpu.gpr[2];auto frame=std::move(t.returns.back());t.returns.pop_back();cpu=frame.cpu;
        psprecomp::set_runtime_thread_identity(-1,"callback-return");psprecomp::set_runtime_thread_identity(active->current_,t.name);
        if(frame.finish)frame.finish(result);
        if(frame.wait){auto& wait=*frame.wait;t.cpu=cpu;t.state=State::Waiting;t.wait=wait.type;t.wait_id=wait.id;t.count=wait.count;t.mode=wait.mode;t.out=wait.out;t.timeout=wait.timeout;t.due=wait.due;t.callbacks=wait.callbacks;t.poll=std::move(wait.poll);t.moved_to=wait.moved_to;active->tick();}
    } else active->exit_thread(static_cast<int>(cpu.gpr[2]));
}
void Kernel::dispatch_tick(psprecomp::Runtime&,psprecomp::AllegrexContext&) {
    // Native frames still unwinding after a stop reach this too: the thread that asked for a module or a reboot
    // stays current until the request is answered, or another one would receive its result.
    if(!active||active->machine.stopped()) return;
    // Guest-only stretches observe host devices at most every 50 us; kernel calls still tick immediately.
    const auto now=std::chrono::steady_clock::now();
    if(now<active->next_observation_) return;
    active->next_observation_=now+std::chrono::microseconds(50);
    active->tick();
}
void Kernel::invoke(unsigned entry,unsigned a0,unsigned a1,unsigned a2,std::function<void(unsigned)> finish) {
    if(!machine.has_function(entry)) {machine.stop("Unprepared callback "+psprecomp::hex32(entry));return;}
    auto& t=threads_.at(current_);std::optional<WaitState> wait;
    const bool waiting=t.state==State::Waiting;
    if(waiting){machine.cpu()=t.cpu;wait=WaitState{t.wait,t.wait_id,t.count,t.mode,t.out,t.timeout,t.due,t.callbacks,std::move(t.poll),t.moved_to};t.wait=Wait::None;t.due=0;t.timeout=0;t.callbacks=false;}
    t.returns.push_back({machine.cpu(),std::move(wait),std::move(finish)});
    auto& cpu=machine.cpu();cpu.gpr[4]=a0;cpu.gpr[5]=a1;cpu.gpr[6]=a2;cpu.gpr[31]=callback_return_pc_;cpu.pc=entry;
    psprecomp::set_runtime_thread_identity(-1,"callback-entry");psprecomp::set_runtime_thread_identity(current_,t.name);
    if(waiting){t.cpu=cpu;t.state=State::Ready;t.order=++order_;}
}
bool Kernel::interrupt(unsigned entry,unsigned a0,unsigned a1,unsigned gp,unsigned a2,
                       const std::function<void(psprecomp::AllegrexContext&)>& prepare,std::function<void(unsigned)> finish) {
    if(!interrupts_enabled||interrupt_thread_||machine.stopped())return false;
    if(!current_||threads_.at(current_).state==State::Dead){
        // The CPU is idle after the running thread exited. Handlers borrow a live
        // thread's context (its wait is restored on return), as they do while it blocks.
        const auto live=std::find_if(threads_.begin(),threads_.end(),[](const auto& item){
            return item.second.state==State::Waiting||item.second.state==State::Ready;});
        if(live==threads_.end())return false;
        current_=live->first;
        if(live->second.state==State::Ready){live->second.state=State::Running;machine.cpu()=live->second.cpu;}
    }
    interrupt_thread_=current_;interrupts_enabled=false;
    invoke(entry,a0,a1,a2,[this,finish=std::move(finish)](unsigned value){interrupt_thread_=0;interrupts_enabled=true;if(finish)finish(value);});
    machine.cpu().gpr[28]=gp;
    if(prepare&&!machine.stopped())prepare(machine.cpu());
    auto& t=threads_.at(current_);if(t.state==State::Ready)t.cpu=machine.cpu();
    return !machine.stopped();
}
void Kernel::waiting_callback(unsigned id,Thread& t) {
    if(t.suspended)return;  // callbacks run only once the thread is dispatched again
    for(auto& [callback,cb]:callbacks_)if(cb.owner==id&&cb.count) {
        if(!machine.has_function(cb.entry)){machine.stop("Unprepared callback "+psprecomp::hex32(cb.entry));return;}
        WaitState wait{t.wait,t.wait_id,t.count,t.mode,t.out,t.timeout,t.due,t.callbacks,std::move(t.poll),t.moved_to};
        t.returns.push_back({t.cpu,std::move(wait),{}});
        t.wait=Wait::None;t.due=0;t.timeout=0;t.callbacks=false;
        t.cpu.gpr[4]=cb.count;t.cpu.gpr[5]=cb.notify_arg;t.cpu.gpr[6]=cb.argument;t.cpu.gpr[31]=callback_return_pc_;t.cpu.pc=cb.entry;cb.count=0;
        t.state=State::Ready;t.order=++order_;t.replace_context=true;return;
    }
}
void Kernel::notify(unsigned id,unsigned argument) {auto& cb=callbacks_.at(id);++cb.count;cb.notify_arg=argument;}
bool Kernel::has_pending_callback() const {return std::any_of(callbacks_.begin(),callbacks_.end(),[this](const auto& entry){return entry.second.owner==current_&&entry.second.count;});}
void Kernel::check_callbacks() {
    for(auto& [id,cb]:callbacks_) if(cb.owner==current_ && cb.count) {
        result(1);machine.cpu().pc=machine.cpu().gpr[31];const auto count=cb.count;cb.count=0;invoke(cb.entry,count,cb.notify_arg,cb.argument);return;
    }
    result(0);
}

void Kernel::register_services() {
    auto sm=[this](unsigned nid,const char* name,std::function<void()> fn){bind("SysMemUserForUser",nid,name,std::move(fn));};
    sm(0xEBD5C3E6,"sceKernelSetCompiledSdkVersion395",[this]{compiled_sdk=arg(0);result(0);});
    sm(0x7591C7DB,"sceKernelSetCompiledSdkVersion",[this]{compiled_sdk=arg(0);result(0);});
    sm(0xFC114573,"sceKernelGetCompiledSdkVersion",[this]{result(compiled_sdk);});
    sm(0x1B4217BC,"sceKernelSetCompiledSdkVersion630_650",[this]{
        const auto version=arg(0)>>16;
        if(version<0x0603||version>0x0605){machine.stop("Unsupported compiled SDK version for 6.30-6.50 registration");return;}
        compiled_sdk=arg(0);result(0);
    });
    sm(0x342061E5,"sceKernelSetCompiledSdkVersion370",[this]{
        if((arg(0)&0xffff0000)!=0x03070000){machine.stop("Invalid 3.70 compiled SDK version requires firmware reset behavior");return;}
        compiled_sdk=arg(0);result(0);
    });
    sm(0x358CA1BB,"sceKernelSetCompiledSdkVersion660",[this]{
        // sysmem+0x9F50: any other release wipes the boot ROM window and resets.
        if((arg(0)&0xffff0000)!=0x06060000){machine.stop("Invalid 6.60 compiled SDK version requires firmware reset behavior");return;}
        compiled_sdk=arg(0);result(0);
    });
    sm(0xF77D77CB,"sceKernelSetCompilerVersion",[this]{compiler_version=arg(0);result(0);});
    sm(0x3FC9AE6A,"sceKernelDevkitVersion",[this]{result(0x06060110);});
    sm(0xA291F107,"sceKernelMaxFreeMemSize",[this]{unsigned maximum=0;for(auto [base,size]:free_) maximum=std::max(maximum,size);result(maximum);});
    sm(0xACBD88CA,"sceKernelTotalMemSize",[this]{result(partition(2).size);});
    // sysmem+0x43A0: any partition's size; impose places its data in partition 8 where the console has one.
    bind("SysMemForKernel",0x53D50AC2,"SysMemForKernel_53D50AC2",[this]{
        const auto id=arg(0);
        if(id==1||id==3||id==4)throw psprecomp::Error("The sizes of the kernel's own partitions are not modelled");
        const auto part=partition(id);result(part.size?part.size:0x800200d6u);
    });
    sm(0xF919F628,"sceKernelTotalFreeMemSize",[this]{unsigned total=0;for(auto [base,size]:free_) total+=size;result(total);});
    sm(0x237DBD4F,"sceKernelAllocPartitionMemory",[this]{
        if(arg(0)!=2) {result(0x800200d6);return;}
        const auto type=arg(2),size=arg(3),option=arg(4);unsigned address=0;
        if(type==0 || type==1) address=allocate(size,256,type==1);
        else if(type==3 || type==4) address=allocate(size,option,type==4);
        else if(type==2) {for(auto [base,length]:free_) if(option>=base && std::uint64_t(option)+align_up(size,256)<=std::uint64_t(base)+length) {address=option;reserve(address,align_up(size,256));break;}}
        else {result(0x800200d8);return;}
        if(!address) {result(0x800200d9);return;}const auto uid=next_id_++;blocks_[uid]={address,align_up(size,256)};result(uid);
    });
    sm(0x2A3E5280,"sceKernelQueryMemoryInfo",[this]{
        const auto address=arg(0),partition=arg(1),block=arg(2);
        if((address|partition|block)&0x80000000u){result(0x800200d1);return;}
        const auto pc=memory.canonical(address);
        const auto part=partition_at(pc);
        if((part!=5&&part!=2)||
           (partition&&!memory.contains(partition,4))||(block&&!memory.contains(block,4))){
            result(0x800200d3);return;
        }
        if(block){
            unsigned id=0;
            for(const auto* table:{&blocks_,&prx_blocks_})
                for(const auto& [uid,range]:*table)if(pc-range.first<range.second)id=uid;
            if(!id){result(0x800200cb);return;}
            memory.store32(block,id);
        }
        if(partition)memory.store32(partition,part);
        result(0);
    });
    sm(0x9D9A5BA1,"sceKernelGetBlockHeadAddr",[this]{
        for(const auto* table:{&blocks_,&prx_blocks_}){
            auto it=table->find(arg(0));
            if(it!=table->end()){result(it->second.first);return;}
        }
        result(0x800200cb);
    });
    sm(0xB6D61D02,"sceKernelFreePartitionMemory",[this]{auto it=blocks_.find(arg(0));if(it==blocks_.end()){result(0x800200cb);return;}release(it->second.first,it->second.second);blocks_.erase(it);result(0);});
    sm(0x13A5ABEF,"sceKernelPrintf",[this]{
        const auto text=format_guest(arg(0),1);std::cout<<text;result(text.size());
    });
    // Retail consoles install no Kprintf handler: the text goes nowhere and 0 returns.
    // It is echoed to the host log for diagnostics only.
    bind("KDebugForKernel",0x84F370BC,"Kprintf",[this]{std::cout<<"Kprintf: "<<format_guest(arg(0),1);result(0);});
    bind("SysclibForKernel",0xC2145E80,"snprintf",[this]{
        const auto dst=arg(0),size=arg(1);
        const auto text=format_guest(arg(2),3);
        if(size){
            const auto n=static_cast<unsigned>(std::min<std::size_t>(text.size(),size-1));
            if(!memory.contains(dst,n+1))throw psprecomp::Error("Invalid snprintf destination");
            memory.copy_in(dst,std::span(reinterpret_cast<const std::uint8_t*>(text.data()),n));memory.store8(dst+n,0);
        }
        result(text.size());
    });
    bind("SysclibForKernel",0x81D0D1F7,"memcmp",[this]{
        const auto a=arg(0),b=arg(1),size=arg(2);
        for(unsigned i=0;i<size;++i){
            const int left=memory.load8(a+i),right=memory.load8(b+i);
            if(left!=right){result(unsigned(left-right));return;}
        }
        result(0);
    });
    auto md5_digest=[this]{
        const auto data=arg(0),size=arg(1),out=arg(2);
        if(!out||(size&&!memory.contains(data,size))||!memory.contains(out,16)){result(0x800200d3);return;}
        std::vector<std::uint8_t> bytes(size);memory.copy_out(data,bytes);
        memory.copy_in(out,digest<Md5>(bytes));result(0);
    };
    bind("UtilsForKernel",0xC8186A58,"sceKernelUtilsMd5Digest",md5_digest);
    bind("UtilsForUser",0xC8186A58,"sceKernelUtilsMd5Digest",md5_digest);
    bind("UtilsForKernel",0x840259F1,"sceKernelUtilsSha1Digest",[this]{
        const auto data=arg(0),size=arg(1),out=arg(2);
        if(!out||(size&&!memory.contains(data,size))||!memory.contains(out,20)){result(0x800200d3);return;}
        std::vector<std::uint8_t> bytes(size);memory.copy_out(data,bytes);
        memory.copy_in(out,digest<Sha1>(bytes));result(0);
    });
    // sysmem+0xECB8..+0xF57C: a caller-owned context of the hash words, the buffered byte count (+20), the finished
    // flag (+22), the total length (+24) and one block (+32).
    auto incremental=[this]<class Digest>(Digest,unsigned init,unsigned update,unsigned finish,const std::string& name){
        for(const char* library:{"UtilsForUser","UtilsForKernel"}){
            bind(library,init,name+"BlockInit",[this]{
                const auto context=arg(0);if(!context||!memory.contains(context,96)){result(0x800200d3);return;}
                for(unsigned i=0;i<Digest::size/4;++i)memory.store32(context+4*i,Digest{}.h[i]);
                memory.store32(context+20,0);memory.store32(context+24,0);memory.store32(context+28,0);result(0);
            });
            bind(library,update,name+"BlockUpdate",[this]{
                const auto context=arg(0),data=arg(1),size=arg(2);
                if(!context||!data||!memory.contains(context,96)||(size&&!memory.contains(data,size))){result(0x800200d3);return;}
                const unsigned held=memory.load16(context+20);
                if(memory.load16(context+22)){result(~0u);return;}
                if(held>=64){result(0x800201bc);return;}
                Digest state;for(unsigned i=0;i<Digest::size/4;++i)state.h[i]=memory.load32(context+4*i);
                std::vector<std::uint8_t> bytes(held+size);
                memory.copy_out(context+32,std::span(bytes).first(held));memory.copy_out(data,std::span(bytes).subspan(held));
                std::size_t at=0;for(;bytes.size()-at>=64;at+=64)state.block(bytes.data()+at);
                for(unsigned i=0;i<Digest::size/4;++i)memory.store32(context+4*i,state.h[i]);
                memory.copy_in(context+32,std::span<const std::uint8_t>(bytes).subspan(at));
                const auto total=(memory.load32(context+24)|std::uint64_t(memory.load32(context+28))<<32)+size;
                memory.store32(context+24,unsigned(total));memory.store32(context+28,unsigned(total>>32));
                memory.store16(context+20,static_cast<std::uint16_t>(bytes.size()-at));result(0);
            });
            bind(library,finish,name+"BlockResult",[this]{
                const auto context=arg(0),out=arg(1);
                if(!context||!out||!memory.contains(context,96)||!memory.contains(out,Digest::size)){result(0x800200d3);return;}
                const unsigned held=memory.load16(context+20);
                Digest state;for(unsigned i=0;i<Digest::size/4;++i)state.h[i]=memory.load32(context+4*i);
                if(!memory.load16(context+22)){
                    if(held>=64){result(0x800201bc);return;}
                    std::array<std::uint8_t,64> bytes{};memory.copy_out(context+32,std::span(bytes).first(held));
                    state.end(bytes.data(),held,memory.load32(context+24)|std::uint64_t(memory.load32(context+28))<<32);
                    for(unsigned i=0;i<Digest::size/4;++i)memory.store32(context+4*i,state.h[i]);
                    memory.store16(context+22,1);memory.zero(context+32,64);
                }
                for(unsigned i=0;i<Digest::size;++i)memory.store8(out+i,state.byte(i));
                result(0);
            });
        }
    };
    incremental(Md5{},0x9E5C5086,0x61E1E525,0xB8D24E78,"sceKernelUtilsMd5");
    incremental(Sha1{},0xF8FCD5BA,0x346F6DA8,0x585F1C09,"sceKernelUtilsSha1");
    auto tm=[this](unsigned nid,const char* name,std::function<void()> fn){
        // Shared ThreadMan exports imported by utility.prx and chnnlsv.prx.
        // Kernel-only operations still require their own ABI and privilege checks.
        switch(nid){
        case 0x293B45B8: case 0x369ED59D: case 0xCEADEB47:
        case 0x446D8DE6: case 0xF475845D: case 0x278C0DF5: case 0x9FA03CD3: case 0x809CE29B:
        case 0xD6DA4BA1: case 0x3F53E640: case 0x4E3A1105: case 0x28B6489C:
        case 0x56C039B5: case 0x89B3D48C: case 0xAF36D708: case 0xBED27435: case 0xEC0A693F:
        case 0xB736E9FF: case 0x1D371B8A: case 0x39810265:
        case 0xB7D098C6: case 0xF8170FBE: case 0xB011B11F: case 0x5BF4DD27: case 0x0DDCD2C9:
        case 0x6B30100F: case 0x87D9223C: case 0xA9C2CB9A:
        case 0x55C20A00: case 0x1FB15A32: case 0x812346E4: case 0x402FCF22: case 0xEF9E4C70:
            bind("ThreadManForKernel",nid,name,fn);
        }
        bind("ThreadManForUser",nid,name,std::move(fn));
    };
    tm(0x446D8DE6,"sceKernelCreateThread",[this]{
        auto attributes=arg(4);
        // threadman+0x12DE0: user callers lose bits 27-31; 0x00800000 asks for a plain
        // user thread, otherwise the creator's privilege level (VSH, APP, ...) is inherited.
        if(!kernel_address(machine.cpu().pc)){
            attributes&=0x07ffffffu;
            if(attributes&0x00800000u)attributes=(attributes&~0x00800000u)|0x80000000u;
            else attributes|=threads_.at(current_).attributes&0xf0000000u;
        }
        // SceKernelThreadOptParam{size,stackMpid}: a stack partition as for FPLs (0 is the user partition);
        // the volatile partition only while it is locked, e.g. by the utility for its dialog modules.
        unsigned part=2;
        if(const auto option=arg(5)){
            if(!memory.contains(option,4)){result(0x800200d3);return;}
            if(memory.load32(option)>=8){
                if(!memory.contains(option,8)){result(0x800200d3);return;}
                part=memory.load32(option+4);if(!part)part=2;
            }
        }
        if(const auto error=partition_error(part)){result(error);return;}
        result(new_thread(object_name(arg(0)),arg(1),arg(2),arg(3),attributes,part));
    });
    // threadman+0x152C0: runs entry(argument) on a fresh partition-1 stack and returns
    // its result. Kernel threads get the 0xFF stack fill unless NO_FILLSTACK, and the
    // block's first word is the thread UID; CLEAR_STACK zeroes it before release.
    bind("ThreadManForKernel",0xBC31C1B9,"sceKernelExtendKernelStack",[this]{
        const auto size=arg(0),entry=arg(1),argument=arg(2);
        if(interrupt_thread_){result(0x80020064);return;}
        if(!kernel_address(machine.cpu().pc)){result(0x800200d1);return;}
        if(!kernel_address(entry)){result(0x800200d3);return;}
        if(size<0x200){result(0x80020194);return;}
        const auto bytes=align_up(size,256);
        const auto block=allocate_firmware(1,bytes,256,true);
        if(!block){result(0x80020190);return;}
        const auto attributes=threads_.at(current_).attributes;
        const bool kernel_thread=!(attributes&0x80000000u);
        if(kernel_thread&&!(attributes&0x00100000u))for(unsigned at=0;at<bytes;at+=4)memory.store32(block+at,0xffffffffu);
        memory.store32(block,current_);
        machine.cpu().pc=machine.cpu().gpr[31];
        invoke(entry,argument,0,0,[this,block,bytes,clear=kernel_thread&&(attributes&0x00200000u)](unsigned value){
            machine.cpu().gpr[2]=value;
            if(clear)memory.zero(block,bytes);
            release(block,bytes);
        });
        machine.cpu().gpr[29]=block+bytes;
    });
    // threadman+0x16E9C: the level is the thread's privilege nibble with bit 3 flipped
    // (kernel 8, user 0, MS 1, USB/WLAN 2, APP 3, VSH 4).
    bind("ThreadManForKernel",0xF6427665,"sceKernelGetUserLevel",[this]{
        if(interrupt_thread_)result(0x80020064);else result(user_level());
    });
    tm(0xF475845D,"sceKernelStartThread",[this]{
        auto it=threads_.find(arg(0));if(it==threads_.end()){result(bad_thread);return;}
        auto& t=it->second;
        if(t.state!=State::Dormant&&t.state!=State::Dead){result(not_dormant);return;}
        if(t.state==State::Dead){t.priority=t.initial_priority;t.wakeups=0;t.replace_context=true;}
        t.exit_status=static_cast<int>(not_dormant);
        start(it->first,arg(1),arg(2));result(0);
    });
    tm(0x616403BA,"sceKernelTerminateThread",[this]{
        const auto it=threads_.find(arg(0));if(it==threads_.end()){result(bad_thread);return;}
        if(it->first==current_){result(illegal);return;}
        auto& t=it->second;
        if(t.state==State::Dormant||t.state==State::Dead){result(dormant);return;}
        if(!t.returns.empty())throw psprecomp::Error("Termination during a guest callback requires cancellation");
        t.state=State::Dead;t.wait=Wait::None;t.poll={};t.due=0;t.timeout=0;t.callbacks=t.suspended=false;
        t.exit_status=static_cast<int>(terminated);
        result(0);
    });
    // threadman+0x13A34: a negative status becomes ILLEGAL_ARGUMENT.
    const auto exit_argument=[this]{const auto status=static_cast<int>(arg(0));return status<0?static_cast<int>(0x800200d2):status;};
    tm(0xAA73C935,"sceKernelExitThread",[this,exit_argument]{exit_thread(exit_argument());});
    tm(0x809CE29B,"sceKernelExitDeleteThread",[this,exit_argument]{
        auto& t=threads_.at(current_);if(!t.host_call)t.delete_on_exit=true;exit_thread(exit_argument());});
    const auto thread_id=[this]{result(current_);};
    tm(0x293B45B8,"sceKernelGetThreadId",thread_id);
    bind("Kernel_Library",0x293B45B8,"sceKernelGetThreadId",thread_id);
    // Unused stack of the calling thread: its stack pointer above the stack's low end.
    const auto check_stack=[this]{
        const auto& t=threads_.at(current_);const auto sp=machine.cpu().gpr[29];
        result(t.stack&&sp>=t.stack&&sp<=t.stack+t.stack_size?sp-t.stack:0);
    };
    tm(0xD13BDE95,"sceKernelCheckThreadStack",check_stack);
    bind("Kernel_Library",0xD13BDE95,"sceKernelCheckThreadStack",check_stack);
    tm(0x19CFF145,"sceKernelCreateLwMutex",[this]{
        const auto area=arg(0),attr=arg(2),count=arg(3);
        if(!memory.contains(area,32)||!arg(1)){result(0x800200d3);return;}
        memory.read_c_string(arg(1),32);
        if(arg(4)||attr&~0x300u){machine.stop("Unsupported lightweight mutex options");return;}
        if(int(count)<0||(count>1&&!(attr&0x200))){result(0x800201bd);return;}
        const auto id=new_uid();
        lwmutexes_[id]=area;
        memory.store32(area,count);
        memory.store32(area+4,count?current_:0);
        memory.store32(area+8,attr);
        memory.store32(area+12,0);
        memory.store32(area+16,id);
        result(0);
    });
    auto mutex_id=[this](unsigned area){
        if(!memory.contains(area,32))return 0u;
        const auto id=memory.load32(area+16);
        auto it=lwmutexes_.find(id);
        return it!=lwmutexes_.end()&&it->second==area?id:0u;
    };
    tm(0x60107536,"sceKernelDeleteLwMutex",[this,mutex_id]{
        const auto area=arg(0),id=mutex_id(area);
        if(!id){result(0x800201ca);return;}
        for(auto& [uid,t]:threads_)if(t.wait==Wait::LwMutex&&t.wait_id==id)wake(t,deleted);
        lwmutexes_.erase(id);
        memory.store32(area+12,0);
        memory.store32(area+16,~0u);
        result(0);
    });
    auto lock_mutex=[this,mutex_id](bool blocking){
        const auto area=arg(0),count=arg(1),id=mutex_id(area);
        if(!id){result(0x800201ca);return;}
        const bool recursive=memory.load32(area+8)&0x200;
        if(int(count)<=0||(count>1&&!recursive)){result(0x800201bd);return;}
        const auto level=memory.load32(area);
        if(level&&memory.load32(area+4)!=current_){
            if(!blocking){result(0x800201cb);return;}
            if(!interrupts_enabled||!dispatch_enabled_){result(0x800201a7);return;}
            if(arg(2)&&!memory.contains(arg(2),4)){result(0x800200d3);return;}
            if(arg(2)&&!memory.load32(arg(2))){result(wait_timeout);return;}
            memory.store32(area+12,memory.load32(area+12)+1);
            wait(Wait::LwMutex,id,count,0,area,arg(2),false);
            return;
        }
        if(level&&!recursive){result(blocking?0x800201cf:0x800201cb);return;}
        if(level>0x7fffffffu-count){result(0x800201cd);return;}
        memory.store32(area+4,current_);
        memory.store32(area,level+count);
        result(0);
    };
    bind("Kernel_Library",0xBEA46419,"sceKernelLockLwMutex",[lock_mutex]{lock_mutex(true);});
    // usersystemlib+0x2C0 reports every failure of the newer call as 0x800201c4.
    bind("Kernel_Library",0x37431849,"sceKernelTryLockLwMutex_600",[lock_mutex]{lock_mutex(false);});
    bind("Kernel_Library",0xDC692EE3,"sceKernelTryLockLwMutex",[this,lock_mutex]{
        lock_mutex(false);
        if(machine.cpu().gpr[2])result(0x800201c4);
    });
    bind("Kernel_Library",0x15B6446B,"sceKernelUnlockLwMutex",[this,mutex_id]{
        const auto area=arg(0),count=arg(1),id=mutex_id(area);
        if(!id){result(0x800201ca);return;}
        const auto attr=memory.load32(area+8),level=memory.load32(area);
        if(int(count)<=0||(count>1&&!(attr&0x200))){result(0x800201bd);return;}
        if(!level||memory.load32(area+4)!=current_){result(0x800201cc);return;}
        if(count>level){result(0x800201ce);return;}
        memory.store32(area,level-count);
        if(count==level){
            unsigned next=0;
            auto key=[attr](const Thread& t){return std::pair(attr&0x100?t.priority:0,t.order);};
            for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::LwMutex&&t.wait_id==id)
                if(!next||key(t)<key(threads_.at(next)))next=uid;
            memory.store32(area+4,next);
            if(next){
                auto& t=threads_.at(next);
                memory.store32(area,t.count);
                memory.store32(area+12,memory.load32(area+12)-1);
                wake(t,0);
            }
        }
        result(0);
    });
    auto compare_strings=[this](unsigned limit){
        auto a=arg(0),b=arg(1);
        while(limit--){
            const int left=memory.load8(a++),right=memory.load8(b++);
            if(left!=right||!left){result(unsigned(left-right));return;}
        }
        result(0);
    };
    bind("SysclibForKernel",0xC0AB8932,"strcmp",[compare_strings]{compare_strings(UINT32_MAX);});
    bind("SysclibForKernel",0x7AB35214,"strncmp",[this,compare_strings]{compare_strings(arg(2));});
    bind("SysclibForKernel",0x52DF196C,"strlen",[this]{
        const auto p=arg(0);
        unsigned n=0;
        while(memory.load8(p+n))++n;
        result(n);
    });
    // sysmem+0x159C/+0x15A8: read and set the cache mode, which has no guest-visible effect here.
    bind("UtilsForKernel",0xA6B0A6B8,"UtilsForKernel_A6B0A6B8",[this]{result(cache_mode);});
    bind("UtilsForKernel",0x39FFB756,"UtilsForKernel_39FFB756",[this]{cache_mode=arg(0)&1;result(0);});
    // sysclib+0xE4CC: strtol whose base 0 also takes the 0b prefix; the value wraps instead of saturating.
    bind("SysclibForKernel",0x47DD934D,"strtol",[this]{
        const auto start=arg(0),end=arg(1);auto base=arg(2);
        if(!start){result(0);return;}
        auto at=start;auto next=[&]{return std::tolower(memory.load8(at));};
        while(std::isspace(next()))++at;
        bool negative=false;
        while(next()=='-'){negative=!negative;++at;}
        if(base-2>=35)base=0;
        if(next()=='0'){
            const auto kind=std::tolower(memory.load8(at+1));
            if(kind=='x'&&(!base||base==16)){at+=2;base=16;}
            else if(kind=='b'&&(!base||base==2)){at+=2;base=2;}
            else if(!base||base==8)base=8;
        }
        if(!base)base=10;
        unsigned value=0;
        for(;;++at){
            const int c=next();
            const unsigned digit=c>='0'&&c<='9'?unsigned(c-'0'):c>='a'&&c<='z'?unsigned(c-'a'+10):99;
            if(digit>=base)break;
            value=value*base+digit;
        }
        if(end)memory.store32(end,at);
        result(negative?0-value:value);
    });
    // sysclib+0xE494: NULL operands return 0.
    bind("SysclibForKernel",0xEC6F1CF2,"strcpy",[this]{
        const auto dst=arg(0),src=arg(1);
        if(!dst||!src){result(0);return;}
        for(unsigned i=0;;++i){const auto byte=memory.load8(src+i);memory.store8(dst+i,byte);if(!byte)break;}
        result(dst);
    });
    bind("SysclibForKernel",0x7661E728,"sprintf",[this]{
        const auto dst=arg(0);const auto text=format_guest(arg(1),2);
        if(!memory.contains(dst,unsigned(text.size())+1))throw psprecomp::Error("Invalid sprintf destination");
        for(unsigned i=0;i<text.size();++i)memory.store8(dst+i,static_cast<std::uint8_t>(text[i]));
        memory.store8(dst+unsigned(text.size()),0);result(text.size());
    });
    // sysclib+0xE35C: NULL operands return 0; otherwise src and its NUL go after dst.
    bind("SysclibForKernel",0x476FD94A,"strcat",[this]{
        const auto dst=arg(0),src=arg(1);
        if(!dst||!src){result(0);return;}
        unsigned end=dst,n=0;
        while(memory.load8(end))++end;
        while(memory.load8(src+n))++n;
        if(!memory.contains(end,n+1))throw psprecomp::Error("Invalid strcat destination");
        for(unsigned i=0;i<=n;++i)memory.store8(end+i,memory.load8(src+i));
        result(dst);
    });
    bind("SysclibForKernel",0xB49A7697,"strncpy",[this]{
        const auto dst=arg(0),src=arg(1),size=arg(2);
        if(size&&!memory.contains(dst,size))throw psprecomp::Error("Invalid strncpy destination");
        for(unsigned i=0;i<size;++i){
            const auto byte=memory.load8(src+i);
            if(!byte){memory.zero(dst+i,size-i);break;}
            memory.store8(dst+i,byte);
        }
        result(dst);
    });
    auto fill_memory=[this]{
        const auto dst=arg(0),value=arg(1)&255u,size=arg(2);
        if(size&&!memory.contains(dst,size))throw psprecomp::Error("Invalid sceKernelMemset range");
        if(size&&!value)memory.zero(dst,size);
        else if(size){
            std::array<std::uint8_t,1024> block;
            block.fill(static_cast<std::uint8_t>(value));
            for(unsigned pos=0;pos<size;){
                const auto n=std::min<std::size_t>(block.size(),size-pos);
                memory.copy_in(dst+pos,std::span(block).first(n));pos+=unsigned(n);
            }
        }
        result(dst);
    };
    bind("Kernel_Library",0xA089ECA4,"sceKernelMemset",fill_memory);
    bind("SysclibForKernel",0x10F3BB61,"memset",fill_memory);
    bind("SysMemForKernel",0x8AE776AF,"sceKernelMemset",fill_memory);
    // sysmem+0xA298: strncpy(record,src,8); returns 0.
    bind("SysMemForKernel",0x7FF2F35A,"sceKernelGetQTGP2",[this]{
        const auto out=arg(0);
        if(!out||!memory.contains(out,9)){result(0x800200d3);return;}
        for(unsigned i=0;i<8;++i)memory.store8(out+i,qtgp2[i]);
        memory.store8(out+8,0);result(0);
    });
    bind("SysMemForKernel",0xA03CB480,"sceKernelSetQTGP2",[this]{
        const auto src=arg(0);
        bool end=false;
        for(unsigned i=0;i<8;++i){const auto c=end?0:memory.load8(src+i);end|=!c;qtgp2[i]=std::uint8_t(c);}
        result(0);
    });
    bind("SysMemForKernel",0x22A114DC,"sceKernelMemset32",[this]{
        const auto dst=arg(0),value=arg(1),size=arg(2);
        // Word stores: callers pass aligned buffers and whole words (impose fills 16-bit pixel pairs).
        if((dst|size)&3)throw psprecomp::Error("Unaligned sceKernelMemset32");
        if(size&&!memory.contains(dst,size))throw psprecomp::Error("Invalid sceKernelMemset32 range");
        for(unsigned i=0;i<size;i+=4)memory.store32(dst+i,value);
        result(dst);
    });
    auto copy_memory=[this]{
        const auto dst=arg(0),src=arg(1),size=arg(2);
        if(size&&(!memory.contains(dst,size)||!memory.contains(src,size)))
            throw psprecomp::Error("Invalid sceKernelMemcpy range");
        // Preserve forward copy order for overlap, including mirrored eDRAM.
        const auto d=memory.canonical(dst),s=memory.canonical(src);
        const bool alias=(d>s&&d-s<size)||((d>>24)==4&&(s>>24)==4);
        std::array<std::uint8_t,1024> block;
        for(unsigned pos=0;pos<size;){
            const unsigned n=alias?(size-pos>=8?8:1):std::min(1024u,size-pos);
            auto part=std::span(block).first(n);
            memory.copy_out(src+pos,part);memory.copy_in(dst+pos,part);pos+=n;
        }
        result(dst);
    };
    bind("Kernel_Library",0x1839852A,"sceKernelMemcpy",copy_memory);
    bind("SysclibForKernel",0xAB7592FF,"memcpy",copy_memory);
    bind("SysMemForKernel",0x181065AB,"SysMemForKernel_181065AB",copy_memory);
    // sysclib's bcopy takes the source first; bzero has no value argument.
    bind("SysclibForKernel",0x097049BD,"bcopy",[this,copy_memory]{std::swap(machine.cpu().gpr[4],machine.cpu().gpr[5]);copy_memory();});
    bind("SysclibForKernel",0x86FEFCE9,"bzero",[this,fill_memory]{machine.cpu().gpr[6]=arg(1);machine.cpu().gpr[5]=0;fill_memory();});
    tm(0x17C1684E,"sceKernelReferThreadStatus",[this]{
        const auto it=threads_.find(arg(0)?arg(0):current_);
        if(it==threads_.end()){result(bad_thread);return;}
        const auto& t=it->second;
        const auto out=arg(1);
        if((out&3)||!memory.contains(out,4)){result(0x80000023);return;}
        std::array<unsigned,26> info{};
        const auto size=std::min<unsigned>(memory.load32(out),sizeof(info));
        if(!memory.contains(out,size)){result(0x80000023);return;}
        info[0]=sizeof(info);std::memcpy(info.data()+1,t.name.data(),std::min<std::size_t>(31,t.name.size()));
        info[9]=t.attributes;
        info[10]=t.state==State::Running?1:t.state==State::Ready?2:t.state==State::Waiting?(t.suspended?12:4):t.state==State::Suspended?8:16;
        info[11]=t.entry;info[12]=t.stack;info[13]=t.stack_size;info[14]=t.gp;
        info[15]=t.initial_priority;info[16]=t.priority;
        if(t.state==State::Waiting) {
            info[17]=static_cast<unsigned>(t.wait==Wait::Device?Wait::Event:t.wait);
            if(t.wait!=Wait::Delay&&t.wait!=Wait::Sleep)info[18]=t.wait_id;
        }
        info[19]=t.wakeups;info[20]=static_cast<unsigned>(t.exit_status);
        const auto clocks=t.run_us+(t.state==State::Running?now()-t.scheduled_at:0);
        info[21]=static_cast<unsigned>(clocks);info[22]=static_cast<unsigned>(clocks>>32);
        info[24]=t.preemptions;info[25]=t.releases;
        if(size)memory.copy_in(out,{reinterpret_cast<const std::uint8_t*>(info.data()),size});
        result(0);
    });
    tm(0x94AA61EE,"sceKernelGetThreadCurrentPriority",[this]{result(threads_.at(current_).priority);});
    // Only the VFPU attribute (0x4000) of the calling thread can be cleared or set.
    tm(0xEA748E31,"sceKernelChangeCurrentThreadAttr",[this]{
        if(interrupt_thread_){result(0x80020064);return;}
        const auto clear=arg(0),set=arg(1);
        if((clear|set)&~0x4000u){result(0x8002006a);return;}
        auto& t=threads_.at(current_);t.attributes=(t.attributes&~clear)|set;result(0);
    });
    tm(0x71BC9871,"sceKernelChangeThreadPriority",[this]{const auto id=arg(0)?arg(0):current_;auto it=threads_.find(id);if(it==threads_.end()){result(bad_thread);return;}if(arg(1)<8||arg(1)>119){result(bad_priority);return;}it->second.priority=arg(1);result(0);});
    tm(0x3AD58B8C,"sceKernelSuspendDispatchThread",[this]{
        if(!interrupts_enabled){result(0x80000031);return;}
        result(dispatch_enabled_);dispatch_enabled_=false;
    });
    tm(0x27E22EC2,"sceKernelResumeDispatchThread",[this]{
        if(!interrupts_enabled){result(0x80000031);return;}
        dispatch_enabled_=arg(0)!=0;result(0);
    });
    tm(0x912354A7,"sceKernelRotateThreadReadyQueue",[this]{if(!dispatch_enabled_){result(0x800201a7);return;}result(0);machine.cpu().pc=machine.cpu().gpr[31];schedule(true);});
    tm(0x9FA03CD3,"sceKernelDeleteThread",[this]{auto it=threads_.find(arg(0));if(it==threads_.end()){result(bad_thread);return;}if(it->second.state!=State::Dormant && it->second.state!=State::Dead){result(not_dormant);return;}release(it->second.stack,it->second.stack_size);threads_.erase(it);result(0);});
    tm(0x383F7BCC,"sceKernelTerminateDeleteThread",[this]{auto it=threads_.find(arg(0));if(it==threads_.end()){result(bad_thread);return;}if(it->first==current_){result(illegal);return;}release(it->second.stack,it->second.stack_size);threads_.erase(it);result(0);});
    tm(0x3B183E26,"sceKernelGetThreadExitStatus",[this]{
        const auto it=threads_.find(arg(0));result(it==threads_.end()?bad_thread:static_cast<unsigned>(it->second.exit_status));
    });
    // threadman+0x14C20: the wait of another thread ends with RELEASE_WAIT.
    tm(0x2C34E053,"sceKernelReleaseWaitThread",[this]{
        const auto it=threads_.find(arg(0));
        if(!arg(0)||arg(0)==current_){result(0x80020197);return;}
        if(it==threads_.end()){result(bad_thread);return;}
        if(it->second.state!=State::Waiting){result(0x800201a6);return;}
        wake(it->second,0x800201aa);result(0);
    });
    // threadman+0x3AD0: a thread that ended, or was never started, answers at once with its exit status.
    tm(0x278C0DF5,"sceKernelWaitThreadEnd",[this]{
        auto it=threads_.find(arg(0));
        if(!arg(0)||arg(0)==current_){result(0x80020197);return;}
        if(it==threads_.end()){result(bad_thread);return;}
        if(it->second.state==State::Dead||it->second.state==State::Dormant){result(static_cast<unsigned>(it->second.exit_status));return;}
        wait(Wait::ThreadEnd,arg(0),0,0,0,arg(1),false);});
    tm(0xCEADEB47,"sceKernelDelayThread",[this]{delay(arg(0));});
    tm(0x68DA9E36,"sceKernelDelayThreadCB",[this]{delay(arg(0),true);});
    auto sleep=[this](bool callbacks){auto& t=threads_.at(current_);if(t.wakeups){--t.wakeups;result(0);}else wait(Wait::Sleep,0,0,0,0,0,callbacks);};
    tm(0x9ACE131E,"sceKernelSleepThread",[sleep]{sleep(false);});
    tm(0x82826F70,"sceKernelSleepThreadCB",[sleep]{sleep(true);});
    // threadman.prx: id 0 or the caller 0x80020197; READY becomes SUSPEND and WAIT becomes WAIT|SUSPEND;
    // an already suspended thread 0x800201A3; DORMANT or DEAD 0x800201A2. Resume undoes exactly those two
    // states and returns 0x800201A5 for any other.
    const auto suspension=[this](bool suspend){
        const auto id=arg(0);if(!id||id==current_){result(0x80020197);return;}
        const auto it=threads_.find(id);if(it==threads_.end()){result(bad_thread);return;}
        auto& t=it->second;
        if(suspend){
            if(t.suspended){result(0x800201a3);return;}
            if(t.state==State::Dormant||t.state==State::Dead){result(dormant);return;}
            if(t.state!=State::Ready&&t.state!=State::Waiting)throw psprecomp::Error("Suspension of a running non-current thread");
            t.suspended=true;if(t.state==State::Ready)t.state=State::Suspended;
        }else{
            if(!t.suspended){result(0x800201a5);return;}
            t.suspended=false;if(t.state==State::Suspended){t.state=State::Ready;t.order=++order_;}
        }
        result(0);
    };
    // threadman+0x17230/+0x1727C return the hardware profiler registers only in profiler modes 1/2, which its
    // initialization selects from debug DIP switch 22; on a retail console both return NULL.
    tm(0x64D4540E,"sceKernelReferThreadProfiler",[this]{result(0);});
    tm(0x8218B4DD,"sceKernelReferGlobalProfiler",[this]{result(0);});
    tm(0x9944F31F,"sceKernelSuspendThread",[suspension]{suspension(true);});
    tm(0x75156E8F,"sceKernelResumeThread",[suspension]{suspension(false);});
    tm(0xD59EAD2F,"sceKernelWakeupThread",[this]{auto it=threads_.find(arg(0));if(it==threads_.end()){result(bad_thread);return;}if(it->second.wait==Wait::Sleep)wake(it->second,0);else ++it->second.wakeups;result(0);});
    tm(0x369ED59D,"sceKernelGetSystemTimeLow",[this]{result(static_cast<unsigned>(now()));});
    tm(0x82BC5777,"sceKernelGetSystemTimeWide",[this]{result(now());});
    tm(0xDB738F35,"sceKernelGetSystemTime",[this]{const auto time=now();memory.store32(arg(0),static_cast<unsigned>(time));memory.store32(arg(0)+4,static_cast<unsigned>(time>>32));result(0);});
    // The 64-bit clock arrives in a0:a1; the outputs follow in a2/a3.
    tm(0xE1619D7C,"sceKernelSysClock2USecWide",[this]{const auto time=std::uint64_t(arg(0))|(std::uint64_t(arg(1))<<32);if(arg(2))memory.store32(arg(2),static_cast<unsigned>(time/1000000));if(arg(3))memory.store32(arg(3),static_cast<unsigned>(time%1000000));result(0);});
    tm(0xBA6B92E2,"sceKernelSysClock2USec",[this]{const auto time=std::uint64_t(memory.load32(arg(0)))|(std::uint64_t(memory.load32(arg(0)+4))<<32);if(arg(1))memory.store32(arg(1),static_cast<unsigned>(time/1000000));if(arg(2))memory.store32(arg(2),static_cast<unsigned>(time%1000000));result(0);});
    tm(0xE81CAF8F,"sceKernelCreateCallback",[this]{const auto id=next_id_++;callbacks_[id]={current_,arg(1),arg(2),0,0};result(id);});
    tm(0xEDBA5844,"sceKernelDeleteCallback",[this]{const auto id=arg(0);if(!callbacks_.erase(id)){result(0x800201a1);return;}if(exit_callback==id)exit_callback=0;result(0);});
    tm(0x349D6D6C,"sceKernelCheckCallback",[this]{check_callbacks();});
    tm(0xC11BA8C4,"sceKernelNotifyCallback",[this]{if(!callbacks_.contains(arg(0))){result(0x800201a1);return;}notify(arg(0),arg(1));result(0);});
    tm(0x6652B8CA,"sceKernelSetAlarm",[this]{
        if(!machine.has_function(arg(1))){result(0x800200d3);return;}
        const auto id=next_id_++;timers_[id]={true,true,arg(1),arg(2),machine.cpu().gpr[28],0,now()+arg(0)};result(id);
    });
    tm(0x7E65B999,"sceKernelCancelAlarm",[this]{
        const auto it=timers_.find(arg(0));
        if(it==timers_.end()||!it->second.alarm||running_timer_==arg(0)){result(bad_alarm);return;}
        timers_.erase(it);result(0);
    });
    auto vtimer=[this]{const auto it=timers_.find(arg(0));return it==timers_.end()||it->second.alarm?nullptr:&it->second;};
    // A timer whose handler is running cannot be started, stopped or given another handler.
    auto idle_vtimer=[this,vtimer]()->Timer*{
        if(running_timer_&&running_timer_==arg(0)){result(busy_vtimer);return nullptr;}
        auto* timer=vtimer();if(!timer)result(bad_vtimer);return timer;
    };
    tm(0x20FFF560,"sceKernelCreateVTimer",[this]{
        if(interrupt_thread_){result(0x80020064);return;}
        const auto id=next_id_++;timers_[id]={};result(id);
    });
    tm(0x328F9E52,"sceKernelDeleteVTimer",[this,vtimer]{if(!vtimer()){result(bad_vtimer);return;}timers_.erase(arg(0));result(0);});
    tm(0xC68D9437,"sceKernelStartVTimer",[this,idle_vtimer]{
        if(auto* t=idle_vtimer()){const bool active=t->active;if(!active){t->base-=now();t->active=true;}result(active);}
    });
    tm(0xD0AEEE87,"sceKernelStopVTimer",[this,idle_vtimer]{
        if(auto* t=idle_vtimer()){const bool active=t->active;if(active){t->base+=now();t->active=false;}result(active);}
    });
    tm(0xC0B3FFD2,"sceKernelGetVTimerTimeWide",[this,vtimer]{const auto* t=vtimer();result(!t?~std::uint64_t{}:t->active?t->base+now():t->base);});
    tm(0x53B00E9A,"sceKernelSetVTimerHandlerWide",[this,idle_vtimer]{
        if(auto* t=idle_vtimer()){
            const auto handler=arg(4);if(handler&&!machine.has_function(handler)){result(0x800200d3);return;}
            t->handler=handler;
            if(handler){t->schedule=std::uint64_t(arg(3))<<32|arg(2);t->argument=arg(5);t->gp=machine.cpu().gpr[28];}
            result(0);
        }
    });
    tm(0xD2D615EF,"sceKernelCancelVTimerHandler",[this,idle_vtimer]{if(auto* t=idle_vtimer()){t->handler=0;result(0);}});
    tm(0xD6DA4BA1,"sceKernelCreateSema",[this]{if(int(arg(2))<0||!arg(3)||arg(2)>arg(3)){result(illegal);return;}const auto id=next_id_++;semaphores_[id]={int(arg(2)),int(arg(3)),arg(1),int(arg(2)),object_name(arg(0))};result(id);});
    tm(0x3F53E640,"sceKernelSignalSema",[this]{auto it=semaphores_.find(arg(0));if(it==semaphores_.end()){result(bad_sema);return;}if(!arg(1)||std::uint64_t(it->second.count)+arg(1)>unsigned(it->second.maximum)){result(0x800201ae);return;}it->second.count+=arg(1);result(0);});
    // The CB form also runs the waiting thread's callbacks.
    auto wait_sema=[this](bool cb){auto it=semaphores_.find(arg(0));if(it==semaphores_.end()){result(bad_sema);return;}if(!arg(1)||arg(1)>unsigned(it->second.maximum)){result(illegal);return;}if(it->second.count>=int(arg(1))){it->second.count-=arg(1);result(0);}else wait(Wait::Semaphore,arg(0),arg(1),0,0,arg(2),cb);};
    tm(0x4E3A1105,"sceKernelWaitSema",[wait_sema]{wait_sema(false);});
    tm(0x6D212BAC,"sceKernelWaitSemaCB",[wait_sema]{wait_sema(true);});
    tm(0x58B1F937,"sceKernelPollSema",[this]{auto it=semaphores_.find(arg(0));if(it==semaphores_.end()){result(bad_sema);return;}if(it->second.count<int(arg(1))){result(0x800201ad);return;}it->second.count-=arg(1);result(0);});
    // Waiters return the cancel error; a negative count restores the creation count, one above the
    // maximum is illegal.
    tm(0x8FFDF9A2,"sceKernelCancelSema",[this]{
        auto it=semaphores_.find(arg(0));if(it==semaphores_.end()){result(bad_sema);return;}
        const int count=static_cast<int>(arg(1));if(count>it->second.maximum){result(bad_count);return;}
        unsigned woken=0;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Semaphore&&t.wait_id==arg(0)){wake(t,wait_cancel);++woken;}
        if(arg(2))memory.store32(arg(2),woken);
        it->second.count=count<0?it->second.initial:count;result(0);
    });
    // threadman+0x16784: the object type of a UID, in the order of SceKernelIdListType.
    bind("ThreadManForKernel",0x57CF62DD,"sceKernelGetThreadmanIdType",[this]{
        const auto type=object_type(arg(0));result(type?type:0x800200d2);
    });
    // sysmem+0xBB54: the UID's control block. Drivers read its identity and, for a user caller, the ownership bits
    // at +22, which are set because the shared kernel does not separate objects by creator.
    bind("SysMemForKernel",0xC90B0992,"sceKernelGetUIDcontrolBlock",[this]{
        const auto id=arg(0),out=arg(1);
        if(!object_type(id)){result(0x800200cb);return;}
        if(!object_records_)object_records_=allocate_kernel(16*32);
        const auto block=object_records_+32*(object_record_++&15);
        memory.zero(block,32);memory.store32(block+12,id);memory.store8(block+22,0xff);
        memory.store32(out,block);result(0);
    });
    tm(0xBC6FEBC5,"sceKernelReferSemaStatus",[this]{
        const auto id=arg(0),out=arg(1);const auto it=semaphores_.find(id);if(it==semaphores_.end()){result(bad_sema);return;}
        if(!memory.contains(out,56)){result(0x800200d3);return;}
        std::array<unsigned,14> info{};const auto size=std::min<unsigned>(memory.load32(out),sizeof(info));const auto& s=it->second;
        info[0]=sizeof(info);std::memcpy(info.data()+1,s.name.data(),std::min<std::size_t>(31,s.name.size()));
        info[9]=s.attributes;info[10]=unsigned(s.initial);info[11]=unsigned(s.count);info[12]=unsigned(s.maximum);
        for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Semaphore&&t.wait_id==id)++info[13];
        if(size)memory.copy_in(out,{reinterpret_cast<const std::uint8_t*>(info.data()),size});
        result(0);
    });
    tm(0x28B6489C,"sceKernelDeleteSema",[this]{const auto id=arg(0);if(!semaphores_.erase(id)){result(bad_sema);return;}for(auto& [uid,t]:threads_)if(t.wait==Wait::Semaphore&&t.wait_id==id)wake(t,deleted);result(0);});
    tm(0x55C20A00,"sceKernelCreateEventFlag",[this]{result(create_event(object_name(arg(0)),arg(1),arg(2)));});
    tm(0xA66B0120,"sceKernelReferEventFlagStatus",[this]{
        const auto id=arg(0),out=arg(1);
        const auto it=events_.find(id);if(it==events_.end()){result(bad_event);return;}
        if((out&3)||!memory.contains(out,4)){result(0x80000023);return;}
        std::array<unsigned,13> info{};
        const auto size=std::min<unsigned>(memory.load32(out),sizeof(info));
        if(!memory.contains(out,size)){result(0x80000023);return;}
        const auto& e=it->second;
        info[0]=sizeof(info);std::memcpy(info.data()+1,e.name.data(),std::min<std::size_t>(31,e.name.size()));
        info[9]=e.attributes;info[10]=e.initial;info[11]=e.bits;
        for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait_id==id&&(t.wait==Wait::Event||t.wait==Wait::Device))++info[12];
        if(size)memory.copy_in(out,{reinterpret_cast<const std::uint8_t*>(info.data()),size});
        result(0);
    });
    tm(0x1FB15A32,"sceKernelSetEventFlag",[this]{auto it=events_.find(arg(0));if(it==events_.end()){result(bad_event);return;}it->second.bits|=arg(1);result(0);});
    tm(0x812346E4,"sceKernelClearEventFlag",[this]{auto it=events_.find(arg(0));if(it==events_.end()){result(bad_event);return;}it->second.bits&=arg(1);result(0);});
    tm(0x30FD48F0,"sceKernelPollEventFlag",[this]{
        auto it=events_.find(arg(0));
        if(it==events_.end()){result(bad_event);return;}
        Thread probe;
        probe.count=arg(1);probe.mode=arg(2);probe.out=arg(3);
        if(!probe.count){result(0x800201b1);return;}
        if((probe.mode&~0x31u)||(probe.mode&0x30)==0x30){result(0x80020195);return;}
        if(probe.out&&!memory.contains(probe.out,4)){result(0x800200d3);return;}
        if(event_match(it->second,probe)){result(0);return;}
        if(probe.out)memory.store32(probe.out,it->second.bits);
        result(0x800201af);
    });
    tm(0x402FCF22,"sceKernelWaitEventFlag",[this]{auto it=events_.find(arg(0));if(it==events_.end()){result(bad_event);return;}Thread probe;probe.count=arg(1);probe.mode=arg(2);probe.out=arg(3);if(event_match(it->second,probe))result(0);else wait(Wait::Event,arg(0),arg(1),arg(2),arg(3),arg(4),false);});
    tm(0xEF9E4C70,"sceKernelDeleteEventFlag",[this]{const auto id=arg(0);if(!events_.erase(id)){result(bad_event);return;}for(auto& [uid,t]:threads_)if(t.wait==Wait::Event&&t.wait_id==id)wake(t,deleted);result(0);});
    // Waiters return the cancel error, and the count of them goes to an optional pointer.
    auto cancel=[this](Wait type,unsigned count){
        unsigned woken=0;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==type&&t.wait_id==arg(0)){wake(t,wait_cancel);++woken;}
        if(count)memory.store32(count,woken);
        result(0);
    };
    tm(0xCD203292,"sceKernelCancelEventFlag",[this,cancel]{
        const auto it=events_.find(arg(0));if(it==events_.end()){result(bad_event);return;}
        it->second.bits=arg(1);cancel(Wait::Event,arg(2));
    });
    tm(0x87D4DD36,"sceKernelCancelReceiveMbx",[this,cancel]{
        if(!mailboxes_.contains(arg(0))){result(bad_mbx);return;}
        cancel(Wait::Mailbox,arg(1));
    });
    tm(0x8125221D,"sceKernelCreateMbx",[this]{const auto id=next_id_++;mailboxes_[id].attributes=arg(1);result(id);});
    tm(0x86255ADA,"sceKernelDeleteMbx",[this]{const auto id=arg(0);if(!mailboxes_.erase(id)){result(bad_mbx);return;}for(auto& [uid,t]:threads_)if(t.wait==Wait::Mailbox&&t.wait_id==id)wake(t,deleted);result(0);});
    tm(0xE9B3061E,"sceKernelSendMbx",[this]{auto it=mailboxes_.find(arg(0));if(it==mailboxes_.end()){result(bad_mbx);return;}it->second.messages.push_back(arg(1));result(0);});
    tm(0x18260574,"sceKernelReceiveMbx",[this]{auto it=mailboxes_.find(arg(0));if(it==mailboxes_.end()){result(bad_mbx);return;}if(it->second.messages.empty())wait(Wait::Mailbox,arg(0),0,0,arg(1),arg(2),false);else{memory.store32(arg(1),it->second.messages.front());it->second.messages.pop_front();result(0);}});
    tm(0x0D81716A,"sceKernelPollMbx",[this]{auto it=mailboxes_.find(arg(0));if(it==mailboxes_.end()){result(bad_mbx);return;}if(it->second.messages.empty()){result(0x800201b2);return;}memory.store32(arg(1),it->second.messages.front());it->second.messages.pop_front();result(0);});
    tm(0x7C0DC2A0,"sceKernelCreateMsgPipe",[this]{
        const auto part=arg(1),size=arg(3);
        if(interrupt_thread_){result(0x80020064);return;}
        if(!arg(0)){result(0x80020001);return;}
        if(arg(2)&~0x51ffu){result(bad_attr);return;}
        if(const auto error=partition_error(part)){result(error);return;}
        const bool high=(arg(2)&0x4000)!=0;
        const auto base=!size?0:part==2?allocate(size,256,high):allocate_firmware(part,size,256,high);
        if(size&&!base){result(no_memory);return;}
        const auto id=next_id_++;pipes_[id]={object_name(arg(0)),base,size,arg(2)};result(id);
    });
    tm(0xF0B7DA1C,"sceKernelDeleteMsgPipe",[this]{
        const auto id=arg(0);auto it=pipes_.find(id);if(it==pipes_.end()){result(bad_pipe);return;}
        if(it->second.size)release(it->second.base,it->second.size);
        pipes_.erase(it);
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::MessagePipe&&t.wait_id==id)wake(t,deleted);result(0);
    });
    tm(0x876DBFAD,"sceKernelSendMsgPipe",[this]{use_pipe(false,true,false);});
    tm(0x7C41F2C2,"sceKernelSendMsgPipeCB",[this]{use_pipe(false,true,true);});
    tm(0x884C9F90,"sceKernelTrySendMsgPipe",[this]{use_pipe(false,false,false);});
    tm(0x74829B76,"sceKernelReceiveMsgPipe",[this]{use_pipe(true,true,false);});
    tm(0xFBFA697D,"sceKernelReceiveMsgPipeCB",[this]{use_pipe(true,true,true);});
    tm(0xDF52098F,"sceKernelTryReceiveMsgPipe",[this]{use_pipe(true,false,false);});
    tm(0x349B864D,"sceKernelCancelMsgPipe",[this]{
        const auto senders=arg(1),receivers=arg(2);
        if((senders&&!memory.contains(senders,4))||(receivers&&!memory.contains(receivers,4))){result(0x800200d3);return;}
        const auto it=pipes_.find(arg(0));if(it==pipes_.end()){result(bad_pipe);return;}
        unsigned woken[2]{};
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::MessagePipe&&t.wait_id==arg(0)){++woken[(t.mode&2)!=0];wake(t,wait_cancel);}
        if(senders)memory.store32(senders,woken[0]);
        if(receivers)memory.store32(receivers,woken[1]);
        it->second.read=it->second.used=0;result(0);
    });
    tm(0x33BE4024,"sceKernelReferMsgPipeStatus",[this]{
        const auto id=arg(0),out=arg(1);
        if(!memory.contains(out,56)){result(0x800200d3);return;}
        const auto it=pipes_.find(id);if(it==pipes_.end()){result(bad_pipe);return;}
        std::array<unsigned,14> info{};const auto size=std::min<unsigned>(memory.load32(out),sizeof(info));const auto& pipe=it->second;
        info[0]=sizeof(info);std::memcpy(info.data()+1,pipe.name.data(),std::min<std::size_t>(31,pipe.name.size()));
        info[9]=pipe.attributes;info[10]=pipe.size;info[11]=pipe.size-pipe.used;
        for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::MessagePipe&&t.wait_id==id)++info[(t.mode&2)?13:12];
        if(size)memory.copy_in(out,{reinterpret_cast<const std::uint8_t*>(info.data()),size});
        result(0);
    });
    tm(0x56C039B5,"sceKernelCreateVpl",[this]{
        if(!arg(0)){result(0x80020001);return;}
        const auto part=arg(1);
        // Kernel partition pools are available to callers executing in kernel memory.
        if(const auto error=partition_error(part)){result(error);return;}
        if(arg(2)&~0x43ffu){result(bad_attr);return;}
        const auto size=static_cast<unsigned>(align_up(arg(3),8));
        if(!arg(3)||size<arg(3)){result(bad_memsize);return;}
        const bool high=(arg(2)&0x4000)!=0;
        const auto base=part==2?allocate(size,256,high):allocate_firmware(part,size,256,high);
        if(!base){result(no_memory);return;}
        const auto id=next_id_++;auto& pool=vpls_[id];
        pool.name=object_name(arg(0));pool.base=base;pool.size=size;pool.attributes=arg(2);pool.free[base]=size;
        result(id);
    });
    tm(0x89B3D48C,"sceKernelDeleteVpl",[this]{
        const auto id=arg(0);auto it=vpls_.find(id);if(it==vpls_.end()){result(bad_vpl);return;}
        release(it->second.base,it->second.size);vpls_.erase(it);
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::VarPool&&t.wait_id==id)wake(t,deleted);result(0);
    });
    tm(0xAF36D708,"sceKernelTryAllocateVpl",[this]{allocate_vpl(false,false);});
    tm(0xBED27435,"sceKernelAllocateVpl",[this]{allocate_vpl(true,false);});
    tm(0xEC0A693F,"sceKernelAllocateVplCB",[this]{allocate_vpl(true,true);});
    tm(0xB736E9FF,"sceKernelFreeVpl",[this]{
        auto it=vpls_.find(arg(0));if(it==vpls_.end()){result(bad_vpl);return;}
        auto& pool=it->second;auto used=pool.used.find(arg(1));if(used==pool.used.end()){result(bad_block);return;}
        auto start=used->first-8,length=used->second;pool.used.erase(used);
        // Coalesce with neighbouring free ranges.
        auto next=pool.free.lower_bound(start);
        if(next!=pool.free.end()&&next->first==start+length){length+=next->second;next=pool.free.erase(next);}
        if(next!=pool.free.begin()){auto prev=std::prev(next);if(prev->first+prev->second==start){start=prev->first;length+=prev->second;}}
        pool.free[start]=length;result(0);
    });
    tm(0x1D371B8A,"sceKernelCancelVpl",[this]{
        const auto id=arg(0);if(!vpls_.contains(id)){result(bad_vpl);return;}
        unsigned woken=0;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::VarPool&&t.wait_id==id){wake(t,wait_cancel);++woken;}
        if(arg(1))memory.store32(arg(1),woken);result(0);
    });
    tm(0x39810265,"sceKernelReferVplStatus",[this]{
        auto it=vpls_.find(arg(0));if(it==vpls_.end()){result(bad_vpl);return;}
        const auto info=arg(1);if(!memory.contains(info,4)){result(0x800200d3);return;}
        const auto& pool=it->second;unsigned free=0,waiting=0;
        for(auto [start,length]:pool.free)free=std::max(free,length>8?length-8:0u);
        for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::VarPool&&t.wait_id==arg(0))++waiting;
        const auto size=memory.load32(info);if(size<52||!memory.contains(info,52)){result(0x800200d3);return;}
        memory.zero(info+4,32);for(unsigned i=0;i<pool.name.size()&&i<31;++i)memory.store8(info+4+i,pool.name[i]);
        memory.store32(info+36,pool.attributes);memory.store32(info+40,pool.size);memory.store32(info+44,free);memory.store32(info+48,waiting);result(0);
    });
    tm(0xB7D098C6,"sceKernelCreateMutex",[this]{
        if(!arg(0)){result(0x80020001);return;}
        if(arg(1)&~0xbffu){result(bad_attr);return;}
        const int initial=static_cast<int>(arg(2));
        if(initial<0||(initial>1&&!(arg(1)&0x200))){result(bad_count);return;}
        const auto id=next_id_++;auto& mutex=mutexes_[id];
        mutex.name=object_name(arg(0));mutex.attributes=arg(1);mutex.initial=static_cast<unsigned>(initial);
        mutex.count=initial;mutex.owner=initial?current_:0;result(id);
    });
    tm(0xF8170FBE,"sceKernelDeleteMutex",[this]{
        const auto id=arg(0);if(!mutexes_.erase(id)){result(bad_mutex);return;}
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Mutex&&t.wait_id==id)wake(t,deleted);result(0);
    });
    tm(0xB011B11F,"sceKernelLockMutex",[this]{Kernel::lock_mutex(true,false);});
    tm(0x5BF4DD27,"sceKernelLockMutexCB",[this]{Kernel::lock_mutex(true,true);});
    tm(0x0DDCD2C9,"sceKernelTryLockMutex",[this]{Kernel::lock_mutex(false,false);});
    tm(0x6B30100F,"sceKernelUnlockMutex",[this]{
        auto it=mutexes_.find(arg(0));if(it==mutexes_.end()){result(bad_mutex);return;}
        auto& mutex=it->second;const int count=static_cast<int>(arg(1));
        if(count<=0||(count>1&&!(mutex.attributes&0x200))){result(bad_count);return;}
        if(mutex.owner!=current_||!mutex.count){result(mutex_unlocked);return;}
        if(count>mutex.count){result(mutex_underflow);return;}
        mutex.count-=count;
        if(!mutex.count){mutex.owner=0;if(grant_mutex(mutex,arg(0)))tick();}
        result(0);
    });
    tm(0x87D9223C,"sceKernelCancelMutex",[this]{
        auto it=mutexes_.find(arg(0));if(it==mutexes_.end()){result(bad_mutex);return;}
        auto& mutex=it->second;const int count=static_cast<int>(arg(1));
        if(count>1&&!(mutex.attributes&0x200)){result(bad_count);return;}
        unsigned woken=0;
        for(auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Mutex&&t.wait_id==arg(0)){wake(t,wait_cancel);++woken;}
        if(arg(2))memory.store32(arg(2),woken);
        if(count<=0){mutex.owner=0;mutex.count=0;}else{mutex.owner=current_;mutex.count=count;}
        result(0);
    });
    tm(0xA9C2CB9A,"sceKernelReferMutexStatus",[this]{
        auto it=mutexes_.find(arg(0));if(it==mutexes_.end()){result(bad_mutex);return;}
        const auto info=arg(1);if(!memory.contains(info,4)||memory.load32(info)<56||!memory.contains(info,56)){result(0x800200d3);return;}
        const auto& mutex=it->second;unsigned waiting=0;
        for(const auto& [uid,t]:threads_)if(t.state==State::Waiting&&t.wait==Wait::Mutex&&t.wait_id==arg(0))++waiting;
        memory.zero(info+4,32);for(unsigned i=0;i<mutex.name.size()&&i<31;++i)memory.store8(info+4+i,mutex.name[i]);
        memory.store32(info+36,mutex.attributes);memory.store32(info+40,mutex.initial);memory.store32(info+44,static_cast<unsigned>(mutex.count));
        memory.store32(info+48,mutex.owner);memory.store32(info+52,waiting);result(0);
    });
    tm(0xC07BB470,"sceKernelCreateFpl",[this]{
        if(!arg(0)){result(no_memory);return;}
        if(arg(1)==6){machine.stop("FPL partition 6 requires its original shared-memory contract");return;}
        if(const auto error=partition_error(arg(1))){result(error);return;}
        if(arg(2)&~0x41ffu){result(0x80020191);return;}
        unsigned alignment=4;
        if(arg(5)) {
            if(!memory.contains(arg(5),4)){result(0x800200d3);return;}
            if(memory.load32(arg(5))>=8){if(!memory.contains(arg(5),8)){result(0x800200d3);return;}alignment=memory.load32(arg(5)+4);}
            if(alignment&&(alignment&(alignment-1))){result(illegal);return;}alignment=std::max(4u,alignment);
        }
        const auto stride64=(std::uint64_t(arg(3))+alignment-1)&~std::uint64_t(alignment-1);
        if(!arg(3)||!arg(4)||stride64*arg(4)>UINT32_MAX){result(0x800201b7);return;}
        const auto stride=static_cast<unsigned>(stride64),size=stride*arg(4);
        const bool high=(arg(2)&0x4000)!=0;
        const auto base=arg(1)!=2?allocate_firmware(arg(1),size,std::max(256u,alignment),high):allocate(size,std::max(256u,alignment),high);
        if(!base){result(no_memory);return;}
        const auto id=next_id_++;auto& pool=pools_[id];pool.base=base;pool.stride=stride;pool.count=arg(4);pool.attributes=arg(2);
        for(unsigned i=0;i<pool.count;++i)pool.free.insert(base+i*stride);result(id);
    });
    tm(0x623AE665,"sceKernelTryAllocateFpl",[this]{allocate_fpl(false,false);});
    tm(0xD979E9BF,"sceKernelAllocateFpl",[this]{allocate_fpl(true,false);});
    tm(0xE7282CB6,"sceKernelAllocateFplCB",[this]{allocate_fpl(true,true);});
    tm(0xF6414A71,"sceKernelFreeFpl",[this]{
        auto it=pools_.find(arg(0));if(it==pools_.end()){result(bad_fpl);return;}auto& pool=it->second;const auto address=arg(1);
        if(address<pool.base||std::uint64_t(address)>=std::uint64_t(pool.base)+pool.stride*pool.count||(address-pool.base)%pool.stride||pool.free.contains(address)){result(0x800201b6);return;}
        pool.free.insert(address);result(0);
    });
    tm(0xED1410E0,"sceKernelDeleteFpl",[this]{
        const auto id=arg(0);auto it=pools_.find(id);if(it==pools_.end()){result(bad_fpl);return;}
        release(it->second.base,it->second.stride*it->second.count);pools_.erase(it);
        for(auto& [uid,t]:threads_)if(t.wait==Wait::FixedPool&&t.wait_id==id)wake(t,deleted);result(0);
    });
    bind("sceSysEventForKernel",0xCD9E4BB5,"sceKernelRegisterSysEventHandler",[this]{
        const auto area=arg(0);
        if(!memory.contains(area,64)||memory.load32(area)!=64||!machine.has_function(memory.load32(area+12)))
            throw psprecomp::Error("Unsupported system event handler descriptor");
        if(std::find(system_events_.begin(),system_events_.end(),area)!=system_events_.end())
            throw psprecomp::Error("Duplicate system event handler");
        memory.store32(area+16,machine.cpu().gpr[28]);
        memory.store32(area+20,0);
        memory.store32(area+24,system_events_.empty()?0:system_events_.front());
        system_events_.push_front(area);
        result(0);
    });
    bind("sceSysEventForKernel",0xD7D3FDCD,"sceKernelUnregisterSysEventHandler",[this]{
        const auto area=arg(0);
        auto it=std::find(system_events_.begin(),system_events_.end(),area);
        if(it==system_events_.end()||memory.load32(area+20))
            throw psprecomp::Error("Missing or busy system event handler");
        if(it!=system_events_.begin())memory.store32(*(it-1)+24,it+1==system_events_.end()?0:*(it+1));
        system_events_.erase(it);
        result(0);
    });
    // Interrupt 9 belongs to the MagicGate engine (mgr.prx). It only raises it for
    // engine commands, which a console without IdStorage keys never reaches.
    bind("InterruptManagerForKernel",0x58DD8978,"sceKernelRegisterIntrHandler",[this]{
        const auto source=arg(0),entry=arg(2),options=arg(4);
        if(interrupt_thread_){result(0x80020064);return;}
        if(source>=0x44){result(0x80020065);return;}
        if(options&&memory.load32(options)!=12){result(0x8002006b);return;}
        if(source!=9)throw psprecomp::Error("Unimplemented interrupt source "+psprecomp::hex32(source));
        if(main_interrupts.contains(source)){result(0x80020067);return;}
        if(!machine.has_function(entry)){machine.stop("Unprepared interrupt handler "+psprecomp::hex32(entry));return;}
        main_interrupts[source]={entry,arg(3),machine.cpu().gpr[28],false};result(0);
    });
    bind("InterruptManagerForKernel",0xF987B1F0,"sceKernelReleaseIntrHandler",[this]{
        if(arg(0)>=0x44){result(0x80020065);return;}
        result(main_interrupts.erase(arg(0))?0:0x80020068);
    });
    auto mask_interrupt=[this](bool enabled){
        if(arg(0)>=0x44){result(0x80020065);return;}
        const auto it=main_interrupts.find(arg(0));
        if(it==main_interrupts.end())throw psprecomp::Error("Unimplemented interrupt mask "+psprecomp::hex32(arg(0)));
        it->second.enabled=enabled;result(0);
    };
    bind("InterruptManagerForKernel",0x4D6E7305,"sceKernelEnableIntr",[mask_interrupt]{mask_interrupt(true);});
    bind("InterruptManagerForKernel",0xD774BA45,"sceKernelDisableIntr",[mask_interrupt]{mask_interrupt(false);});
    bind("InterruptManagerForKernel",0xFE28C6D9,"sceKernelIsIntrContext",[this]{result(interrupt_thread_?1:0);});
    bind("Kernel_Library",0xB55249D2,"sceKernelIsCpuIntrEnable",[this]{result(interrupts_enabled?1:0);});
    for(auto library:{"Kernel_Library","InterruptManagerForKernel"}){
        bind(library,0x092968F4,"sceKernelCpuSuspendIntr",[this]{result(interrupts_enabled?1:0);interrupts_enabled=false;memory.memory_barrier();});
        bind(library,0x5F10D406,"sceKernelCpuResumeIntr",[this]{interrupts_enabled=arg(0)!=0;memory.memory_barrier();result(0);});
    }
    // loadexec+0x1920 (sceKernelInvokeExitCallback, impose's "quit the game"): a registered exit callback
    // that is no longer a callback is forgotten; without one the exit request is kept (+0x9008) and
    // 0x8002014D returned. Otherwise sysmem's sceKernelPowerRebootStart (+0xCD44) calls the power
    // driver's hook, of which none is registered here (power is not an original module), and the
    // callback is notified with argument 0.
    const auto invoke_exit=[this]()->unsigned{
        if(exit_callback&&!callbacks_.contains(exit_callback))exit_callback=0;
        if(!exit_callback){exit_requested=true;return 0x8002014d;}
        notify(exit_callback,0);return 0;
    };
    bind("LoadExecForKernel",0x1F08547A,"sceKernelInvokeExitCallback",[this,invoke_exit]{result(invoke_exit());});
    // loadexec+0x1800: an id that is not a callback fails with 0x800200D2 for software built with an SDK
    // above 3.09.04FF (0 otherwise); a callback registered after a pending exit request is invoked at once.
    bind("LoadExecForUser",0x4AC57943,"sceKernelRegisterExitCallback",[this,invoke_exit]{
        const auto id=arg(0);
        if(!callbacks_.contains(id)){result(compiled_sdk>0x030904ffu?0x800200d2u:0u);return;}
        exit_callback=id;result(0);
        if(exit_requested)(void)invoke_exit();
    });
    // loadexec+0x2084: the exit callback the application registered (0 without one); impose shows its
    // HOME screen only for an application that has one.
    bind("LoadExecForKernel",0xB57D0DEC,"sceKernelGetExitCallback",[this]{result(exit_callback);});
    bind("LoadExecForUser",0x05572A5F,"sceKernelExitGame",[this]{exited=true;machine.stop("Original software requested ExitGame");});
    const auto load_exec_parameter=[this](LoadExecRequest request,unsigned param){
        if(param){
            const auto size=memory.load32(param),count=memory.load32(param+4),argp=memory.load32(param+8),key=memory.load32(param+12);
            const auto vsh_count=memory.load32(param+16),vsh_argp=memory.load32(param+20),configuration=memory.load32(param+24);
            if(size<0x24)throw psprecomp::Error("LoadExec parameter older than SceKernelLoadExecVSHParam is not modelled");
            auto bytes=[&](unsigned address,unsigned length){
                if(!length)return std::vector<std::uint8_t>{};
                if(!address||length>0x10000||!memory.contains(address,length))throw psprecomp::Error("LoadExec argument outside guest memory");
                std::vector<std::uint8_t> out(length);memory.copy_out(address,out);return out;
            };
            request.arguments=bytes(argp,count);request.vshmain_arguments=bytes(vsh_argp,vsh_count);
            if(key)request.key=memory.read_c_string(key,256);
            if(configuration)request.configuration=memory.read_c_string(configuration,256);
        }
        request.game_info=carried_game_info();
        load_exec=std::move(request);
        machine.stop("LoadExec reboot requested");
    };
    // loadexec+0x1674 (api 0x220) reboots into the VSH with the same checks, no path and the key "vsh";
    // vshmain hands its own arguments back, e.g. to restart after Restore Default Settings.
    bind("LoadExecForKernel",0x08F7166C,"sceKernelExitVSHVSH",[this,load_exec_parameter]{
        if(interrupt_thread_||!interrupts_enabled){result(0x80020064);return;}
        if(user_level()!=4){result(0x80020149);return;}
        load_exec_parameter({0x220,{},"vsh"},arg(0));
    });
    // loadexec+0x1AF4 calls +0x2384 with api 0x120. +0x2384: interrupts disabled 0x80020064; a user-mode
    // caller or a user level other than VSH (4) 0x80020149; a null path 0x800200D3 (a null parameter is allowed).
    // +0x21E0: '%' in the path 0x8002014C; a device name of 0x1F characters or more 0x80020001; then
    // sceIoDevctl(device, 0x208811) must permit booting (0) before +0x29A4 copies the parameter and the
    // kernel reboots into the game.
    bind("LoadExecForKernel",0xD8320A28,"sceKernelLoadExecVSHDisc",[this,load_exec_parameter]{
        if(interrupt_thread_||!interrupts_enabled){result(0x80020064);return;}
        if(user_level()!=4){result(0x80020149);return;}
        const auto path_address=arg(0),param=arg(1);
        if(!path_address){result(0x800200d3);return;}
        LoadExecRequest request{0x120,memory.read_c_string(path_address,1024)};
        if(request.path.find('%')!=std::string::npos){result(0x8002014c);return;}
        const auto colon=request.path.find(':');
        if(colon==std::string::npos)throw psprecomp::Error("LoadExec from a path without a device is not modelled");
        if(colon>=0x1f){result(0x80020001);return;}
        if(!device_permission)throw psprecomp::Error("LoadExec without a boot device service");
        const auto permission=device_permission(request.path.substr(0,colon+1),0x208811);
        if(permission!=0)throw psprecomp::Error("LoadExec device permission "+psprecomp::hex32(unsigned(permission))+" needs the file ioctl path");
        request.key="game";
        load_exec_parameter(std::move(request),param);
    });
}
}
