#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <sstream>
#include <fstream>
#include <string>
#include <cstdlib>
#include <string_view>
#include <chrono>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pspnative {
struct GeServices::Capture {
    std::uint64_t minimum_draws{},draws_before{};
    std::string directory;std::uint64_t first{},count{};
    std::vector<ReplayCommand> trace,expected;
    std::size_t next{},changes{};
    unsigned observe(unsigned pc,unsigned word){
        // Record the value actually fetched, including repeated calls to a mutable address.
        // On replay the recorded stream is authoritative, but control flow must still agree.
        if(!expected.empty()){
            if(next>=expected.size()||expected[next].pc!=pc)
                throw psprecomp::Error("GE replay command address mismatch at command "+std::to_string(next+1));
            const auto recorded=expected[next++].word;
            changes+=recorded!=word;
            word=recorded;
        }
        if(active){
            if(trace.size()>=max_replay_commands)throw psprecomp::Error("GE capture exceeds command limit");
            trace.push_back({pc,word});
        }
        return word;
    }
    // The word the recorded list executed `ahead` commands from now, which decides where a replay's list goes next.
    unsigned recorded(std::size_t ahead,unsigned word)const{return next+ahead<expected.size()?expected[next+ahead].word:word;}
    bool active{};ReplayState state;std::vector<std::uint8_t> vram;std::array<std::uint64_t,6> counters{};
};
void skin(const float* bones,const float* weights,unsigned count,const std::array<float,3>& position,const std::array<float,3>& normal,
    std::array<float,3>& skinned_position,std::array<float,3>& skinned_normal){
#if defined(_M_X64) || defined(__x86_64__)
    // The three rows run side by side; every lane repeats its row's scalar operations in the same order.
    const auto exponent=_mm_set1_epi32(0x7f800000),kept=_mm_set1_epi32(int(0xffffff00u)),sign=_mm_set1_epi32(int(0x80000000u));
    auto f24=[&](__m128 value){
        const auto bits=_mm_castps_si128(value),flushed=_mm_cmpeq_epi32(_mm_and_si128(bits,exponent),_mm_setzero_si128());
        return _mm_castsi128_ps(_mm_or_si128(_mm_andnot_si128(flushed,_mm_and_si128(bits,kept)),_mm_and_si128(flushed,_mm_and_si128(bits,sign))));
    };
    auto rows=[](const float* p){return _mm_setr_ps(p[0],p[1],p[2],0.0f);};
    __m128 p=_mm_setzero_ps(),n=_mm_setzero_ps();
    for(unsigned bone=0;bone<count;++bone) {
        const float* m=bones+bone*12;const auto weight=_mm_set1_ps(weights[bone]);
        p=f24(_mm_add_ps(p,f24(_mm_mul_ps(weight,rows(m+9)))));
        for(unsigned col=0;col<3;++col) {
            const auto matrix=f24(_mm_mul_ps(weight,rows(m+col*3)));
            p=f24(_mm_add_ps(p,f24(_mm_mul_ps(_mm_set1_ps(position[col]),matrix))));n=f24(_mm_add_ps(n,f24(_mm_mul_ps(_mm_set1_ps(normal[col]),matrix))));
        }
    }
    alignas(16) float out[4];_mm_store_ps(out,p);skinned_position={out[0],out[1],out[2]};_mm_store_ps(out,n);skinned_normal={out[0],out[1],out[2]};
#else
    auto f24=[](float value){const auto bits=std::bit_cast<unsigned>(value);return std::bit_cast<float>((bits&0x7f800000)?bits&0xffffff00u:bits&0x80000000u);};
    skinned_position={};skinned_normal={};
    for(unsigned bone=0;bone<count;++bone)for(unsigned row=0;row<3;++row) {
        const auto start=bone*12+row;const float weight=weights[bone];
        skinned_position[row]=f24(skinned_position[row]+f24(weight*bones[start+9]));
        for(unsigned col=0;col<3;++col){const auto matrix=f24(weight*bones[start+col*3]);skinned_position[row]=f24(skinned_position[row]+f24(position[col]*matrix));skinned_normal[row]=f24(skinned_normal[row]+f24(normal[col]*matrix));}
    }
#endif
}
unsigned GeServices::relative(unsigned base,unsigned value,unsigned offset) {return (((base&0x000f0000)<<8)+(value&0x00ffffff)+offset)&0x0fffffffu;}
unsigned GeServices::relative(unsigned value) const {return relative(registers_[0x10],value,offset_);}
void GeServices::latch(const List& list,unsigned stall) {
    latched_.clear();latched_next_=0;
    auto& memory=kernel_.memory;
    const auto in_vram=[](unsigned address){return (address&0x1f800000u)==0x04000000u;};
    auto pc=list.pc,offset=offset_;
    // Lists built by draws hold tens of thousands of commands in VRAM, each coming here: leave before the copies.
    if(in_vram(pc))return;
    auto stack=list.stack;auto registers=registers_;
    std::array<std::uint8_t,256> bytes;unsigned first=0,size=0;
    while(latched_.size()<max_latched_commands&&(!stall||pc!=stall)&&!(pc&3)&&!in_vram(pc)) {
        if(pc-first>=size){
            size=memory.contains(pc,unsigned(bytes.size()))?unsigned(bytes.size()):memory.contains(pc,4)?4u:0u;
            if(!size)return;  // execution reports the fetch
            first=pc;hazard(first,size);memory.device_copy_out(first,std::span(bytes).first(size));
        }
        unsigned word;std::memcpy(&word,bytes.data()+(pc-first),4);
        const auto executed=capture_?capture_->recorded(latched_.size(),word):word;
        latched_.push_back({pc,word});
        const auto op=executed>>24,value=executed&0x00ffffffu;pc+=4;registers[op]=value;
        switch(op) {
        // The GE may write main memory, and with it the commands that follow: those are read once it has.
        case 4:case 5:case 6:if(!in_vram(framebuffer(registers[0x9c],registers[0x9d]))||!in_vram(framebuffer(registers[0x9e],registers[0x9f])))return;break;
        case 0xea:if(!in_vram(framebuffer(registers[0xb4],registers[0xb5])))return;break;
        case 8:pc=relative(registers[0x10],value,offset)&~3u;break;
        case 10:if(stack.size()<2){stack.emplace_back(pc,offset);pc=relative(registers[0x10],value,offset)&~3u;}break;
        case 11:if(stack.empty())return;pc=stack.back().first;offset=stack.back().second;stack.pop_back();break;
        case 12:case 14:return;
        case 0x13:offset=value<<8;break;
        case 0x14:offset=pc-4;break;
        default:break;
        }
    }
}
void GeServices::read_command_block(unsigned address,unsigned stall) {
    command_block_size_=0;
    unsigned size=unsigned(command_block_.size())-address%unsigned(command_block_.size());
    if(stall>address)size=std::min(size,stall-address);
    if((address&0x1f800000u)!=0x04000000u||(address&3)||!kernel_.memory.contains(address,size))return;
    // A translated mirror scatters the block: its commands keep their own reads.
    const auto* host=std::as_const(kernel_.memory).raw_pointer(psprecomp::GuestMemory::canonical(address)|0x40000000u,size);
    if(!host)return;
    hazard(address,size);kernel_.memory.device_copy_out(address,std::span(command_block_).first(size));
    command_block_first_=address;command_block_size_=size;command_block_host_=reinterpret_cast<std::uintptr_t>(host);
}
unsigned GeServices::framebuffer(unsigned pointer,unsigned width) const {const auto address=(pointer&0x00fffff0)|((width&0x00ff0000)<<8);return address<kernel_.memory.vram_size()?address|0x04000000:address;}
unsigned GeServices::depthbuffer(unsigned pointer,unsigned width,unsigned format) const {
    const auto address=framebuffer(pointer,width);
    // With 4 MiB mapped the window has no mirrors to reach the depth buffer through, and how the GE arranges its
    // bytes is not established: they stay in address order, which only code that reads the buffer back could tell.
    if(kernel_.memory.vram_size()!=psprecomp::GuestMemory::kVramSize)return address;
    if(address>=0x04000000&&address<0x04800000)return (address&0x001fffff)|(format==3?0x04600000:0x04200000);
    return address;
}
void GeServices::unsupported(const std::string& message) const {
    std::ostringstream reason;reason<<message;
    for(unsigned op:{0x12,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,0x20,0x21,0x22,0x23,0x24,0x53,0x54,0x55,0x56,0x57,0x58,0x5c,0x5d,0x9b,0x9c,0x9d,0xa0,0xa8,0xb8,0xc0,0xc1,0xc2,0xc3,0xc5,0xc6,0xc7,0xc9,0xca,0xd2,0xd4,0xd5,0xd8,0xdb,0xdc,0xdd,0xde,0xdf,0xe0,0xe1,0xe7,0xe8,0xe9})reason<<" r"<<std::hex<<op<<'='<<psprecomp::hex32(registers_[op]);
    reason<<" recent GE commands:";for(auto i=recent_count_>16?recent_count_-16:0;i<recent_count_;++i){const auto [address,word]=recent_commands_[i%16];reason<<' '<<psprecomp::hex32(address)<<'='<<psprecomp::hex32(word);}
    throw psprecomp::Error(reason.str());
}
GeServices::GeServices(Kernel& kernel,bool direct_memory,unsigned raster_threads,bool threaded):kernel_(kernel),reads_(kernel.memory,[]{
    const auto* setting=std::getenv("PSP_NATIVE_GE_READS");
    if(!setting||std::string_view(setting)=="checked")return false;
    if(std::string_view(setting)=="direct")return true;
    throw psprecomp::Error("PSP_NATIVE_GE_READS must be checked or direct");
}()),threaded_(threaded),direct_memory_(direct_memory&&!std::getenv("PSPRECOMP_WATCH_WRITE")),raster_threads_(raster_threads) {
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("sceGe_user",nid,name,std::move(function));};
    bind(0xE47E40E4,"sceGeEdramGetAddr",[this]{kernel_.result(0x04000000);});
    // Idle GE context. The firmware stores a replayable register list at
    // byte 0x44, leaving the reserved words and tail in guest memory.
    auto context=[this](bool save){
        const auto p=kernel_.arg(0);
        auto& mem=kernel_.memory;
        if((p&3)||!mem.contains(p,2048)){kernel_.result(0x80000103);return;}
        std::lock_guard lock(mutex_);
        if(!queue_.empty()){kernel_.result(UINT32_MAX);return;}
        // Stateful command ranges in the original firmware's context mask.
        constexpr unsigned ranges[][2]={{0,2},{0x10,0x10},{0x12,0x28},{0x2c,0x33},{0x36,0x38},
            {0x42,0x4d},{0x50,0x51},{0x53,0x58},{0x5b,0xb5},{0xb8,0xc3},{0xc5,0xd0},
            {0xd2,0xe9},{0xeb,0xec},{0xee,0xee},{0xf0,0xf6},{0xf8,0xf9}};
        constexpr unsigned groups[][3]={{0x2a,0,96},{0x3a,96,12},{0x3c,108,12},{0x3e,120,16},{0x40,136,12}};
        auto reg=registers_;
        auto matrix=matrices_;
        unsigned cursor=p+0x44;
        auto word=[&](unsigned op,unsigned value){
            const auto addr=cursor;cursor+=4;
            if(save){mem.store32(addr,(op<<24)|(value&0xffffff));return value;}
            const auto encoded=mem.load32(addr);
            if((encoded>>24)!=op)throw psprecomp::Error("Unsupported modified GE context at "+psprecomp::hex32(addr));
            return encoded&0xffffffu;
        };
        for(auto [first,last]:ranges)for(unsigned op=first;op<=last;++op)reg[op]=word(op,reg[op]);
        const auto clut=(reg[0xb0]&0xfffff0)|((reg[0xb1]&0xff0000)<<8);
        const bool reload=mem.contains(clut,1);
        if(reload)reg[0xc4]=word(0xc4,reg[0xc4]);
        for(auto [op,start,count]:groups){
            if(word(op,0)!=0)throw psprecomp::Error("Unsupported GE context matrix index");
            for(unsigned i=start;i<start+count;++i)
                matrix[i]=std::bit_cast<float>(word(op+1,std::bit_cast<unsigned>(matrix[i])>>8)<<8);
        }
        for(const auto& group:groups)reg[group[0]]=word(group[0],reg[group[0]]);
        word(12,0);
        if(save){
            const unsigned pc=recent_count_?recent_commands_[(recent_count_-1)%16].first+4:0;
            const unsigned header[]={0,pc,0,0,0,vertex_address_,index_address_,offset_,0,0};
            for(unsigned i=0;i<10;++i)mem.store32(p+i*4,header[i]);
            mem.dcache_range(p,cursor-p,true,true);
        }else{
            if(mem.load32(p))throw psprecomp::Error("Cannot restore active GE context");
            if(reload){
                const auto bytes=(reg[0xc4]&63)*32;
                if(bytes>palette_.size()||!mem.contains(clut,bytes))throw psprecomp::Error("Invalid GE context CLUT");
                if(bytes)mem.device_copy_out(clut,std::span(palette_).first(bytes));
                palette_dirty_bytes_=std::max(palette_dirty_bytes_,bytes);
            }
            registers_=reg;matrices_=matrix;
            vertex_address_=mem.load32(p+20);index_address_=mem.load32(p+24);offset_=mem.load32(p+28);
        }
        kernel_.result(0);
    };
    bind(0x438A385A,"sceGeSaveContext",[context]{context(true);});
    bind(0x0BF608FB,"sceGeRestoreContext",[context]{context(false);});
    bind(0x1F6752AD,"sceGeEdramGetSize",[this]{kernel_.result(kernel_.memory.vram_size());});
    // ge+0x2AE0: the probed eDRAM size. A console starts with 2 MiB of it mapped; the browser maps all of it.
    kernel.bind("sceGe_driver",0x547EC5F0,"sceGeEdramGetHwSize",[this]{kernel_.result(kernel_.profile.edram_size);});
    kernel.bind("sceGe_driver",0xD8633888,"sceGeEdramSetSize",[this]{
        const auto size=kernel_.arg(0);
        if((size!=0x00200000&&size!=0x00400000)||size>kernel_.profile.edram_size){kernel_.result(0x80000104);return;}
        std::lock_guard lock(translation_mutex_);
        kernel_.memory.set_vram_size(size);kernel_.memory.memory_barrier();kernel_.result(0);
    });
    bind(0xB77905EA,"sceGeEdramSetAddrTranslation",[this]{
        const auto width=kernel_.arg(0);
        if(width&&width!=0x200&&width!=0x400&&width!=0x800&&width!=0x1000){kernel_.result(0x800001fe);return;}
        std::lock_guard lock(translation_mutex_);
        kernel_.result(kernel_.memory.set_vram_translation_width(width));
        kernel_.memory.memory_barrier();
    });
    bind(0xAB49E76A,"sceGeListEnQueue",[this]{enqueue(false);});bind(0x1C0D95A6,"sceGeListEnQueueHead",[this]{enqueue(true);});
    bind(0xE0D68148,"sceGeListUpdateStallAddr",[this]{
        auto it=lists_.find(kernel_.arg(0));if(it==lists_.end()){kernel_.result(0x80000100);return;}if(kernel_.arg(1)&3){kernel_.result(0x80000107);return;}
        {std::lock_guard lock(mutex_);it->second.stall.store(kernel_.arg(1)&0x0fffffffu,std::memory_order_release);if(it->second.status==3)it->second.status=2;}kick();kernel_.result(0);
    });
    bind(0x03444EB4,"sceGeListSync",[this]{
        const auto id=kernel_.arg(0),mode=kernel_.arg(1);auto it=lists_.find(id);
        if(it==lists_.end()){kernel_.result(0x80000100);return;}if(mode>1){kernel_.result(0x80000107);return;}
        if(mode){kernel_.result(it->second.status);return;}
        // As on the PSP, whose GE interrupt handler runs the FINISH callback before waking sync waiters.
        kernel_.wait_device([this,id]()->std::optional<unsigned>{std::lock_guard lock(mutex_);const auto& list=lists_.at(id);return list.status==0&&!list.callback_pending?std::optional<unsigned>{0}:std::optional<unsigned>{};});
    });
    bind(0xB287BD61,"sceGeDrawSync",[this]{
        const auto mode=kernel_.arg(0);if(mode>1){kernel_.result(0x80000107);return;}
        if(mode){std::lock_guard lock(mutex_);kernel_.result(queue_.empty()?0:lists_.at(queue_.front()).status.load());return;}
        kernel_.wait_device([this]()->std::optional<unsigned>{std::lock_guard lock(mutex_);return queue_.empty()&&callbacks_pending_.empty()?std::optional<unsigned>{0}:std::optional<unsigned>{};});
    });
    bind(0xA4FC06A4,"sceGeSetCallback",[this]{
        const auto pointer=kernel_.arg(0);Callback callback{kernel_.memory.load32(pointer),kernel_.memory.load32(pointer+4),kernel_.memory.load32(pointer+8),kernel_.memory.load32(pointer+12),kernel_.machine.cpu().gpr[28]};
        if((callback.signal&&!kernel_.machine.has_function(callback.signal))||(callback.finish&&!kernel_.machine.has_function(callback.finish))){kernel_.machine.stop("Unprepared GE callback");return;}
        std::lock_guard lock(mutex_);for(unsigned id=0;id<16;++id)if(!callbacks_.contains(id)){callbacks_[id]=callback;kernel_.result(id);return;}kernel_.result(0x80000022);
    });
    bind(0x05DB22CE,"sceGeUnsetCallback",[this]{std::lock_guard lock(mutex_);kernel_.result(callbacks_.erase(kernel_.arg(0))?0:0x80000100);});
    bind(0xB448EC0D,"sceGeBreak",[this]{
        if(kernel_.arg(0)!=0)throw psprecomp::Error("GE break-all contract requires implementation");
        std::lock_guard lock(mutex_);if(queue_.empty()){kernel_.result(0);return;}auto& list=lists_.at(queue_.front());list.paused=true;list.status=4;kernel_.result(queue_.front());
    });
    bind(0x4C06E472,"sceGeContinue",[this]{
        {std::lock_guard lock(mutex_);if(queue_.empty()){kernel_.result(0x80000100);return;}auto& list=lists_.at(queue_.front());list.paused=false;list.status=2;}kick();kernel_.result(0);
    });
    // A threaded read sees the register as the GE thread last wrote it, as the PSP reads its live GE registers.
    bind(0xDC93CFEF,"sceGeGetCmd",[this]{const auto command=kernel_.arg(0);kernel_.result(command<256?registers_[command]:0x80000107);});
    if(const char* v=std::getenv("PSP_NATIVE_VULKAN");v&&std::string_view(v)=="1"){
#ifdef PSP_NATIVE_VULKAN
        if(!reads_.direct()||!direct_memory_||raster_threads_<2)
            throw psprecomp::Error("Vulkan requires PSP_NATIVE_GE_READS=direct, direct raster memory and multiple lanes");
        init_compute();
#else
        throw psprecomp::Error("Vulkan was requested but this build has no Vulkan backend");
#endif
    }
    if(const char* v=std::getenv("PSP_NATIVE_GE_CAPTURE")){
        const std::string setting=v;const auto a=setting.find('|'),b=setting.find('|',a==std::string::npos?a:a+1);
        if(a==std::string::npos||b==std::string::npos)throw psprecomp::Error("PSP_NATIVE_GE_CAPTURE must be directory|first list|count[|draws]");
        capture_=std::make_unique<Capture>();capture_->directory=setting.substr(0,a);capture_->first=std::stoull(setting.substr(a+1,b-a-1));capture_->count=std::stoull(setting.substr(b+1));
        if(const auto d=setting.find('|',b+1);d!=std::string::npos)capture_->minimum_draws=std::stoull(setting.substr(d+1));
    }
    if(threaded_)thread_=std::thread([this]{run();});
}
void GeServices::capture_start(unsigned pc){
    auto& c=*capture_;const auto last=draws-c.draws_before;c.draws_before=draws;
    // With a draw threshold, the range starts at the first list that follows one with at least that many draws.
    if(c.minimum_draws&&completed_lists>=c.first&&last>=c.minimum_draws){c.first=completed_lists;c.minimum_draws=0;}
    if(c.minimum_draws||completed_lists<c.first||completed_lists>=c.first+c.count)return;
    auto& s=c.state;s.registers=registers_;s.matrices=matrices_;s.palette=palette_;s.vertex_address=vertex_address_;s.index_address=index_address_;s.pc=pc;
    s.translation_width=kernel_.memory.vram_translation_width();s.carry_u=carry_.u;s.carry_v=carry_.v;s.carry_normal=carry_.normal;s.zero_normal_sign=zero_normal_sign_;
    c.trace.clear();c.vram=kernel_.memory.vram_bytes();c.counters={commands,draws,triangles,pixels,colored_pixels,fragment_inputs};c.active=true;
}
void GeServices::capture_end(){
    auto& c=*capture_;
    if(c.next!=c.expected.size())throw psprecomp::Error("GE replay ended before the recorded command stream");
    if(!c.active)return;c.active=false;
    const std::array<std::uint64_t,6> now{commands,draws,triangles,pixels,colored_pixels,fragment_inputs};
    for(unsigned i=0;i<now.size();++i)c.counters[i]=now[i]-c.counters[i];
    std::vector<std::uint8_t> ram(kernel_.memory.size());kernel_.memory.device_copy_out(0x08000000,ram);
    const auto& vram=kernel_.memory.vram_bytes();
    std::ofstream out(c.directory+"/list-"+std::to_string(completed_lists-1)+".gecap",std::ios::binary);
    auto put=[&](const void* p,std::size_t n){out.write(static_cast<const char*>(p),std::streamsize(n));};
    const std::uint32_t header[]={0x50414347u,2u,unsigned(sizeof(ReplayState)),unsigned(vram.size()),unsigned(ram.size())};
    put(header,sizeof header);put(&c.state,sizeof c.state);put(c.counters.data(),sizeof c.counters);put(c.vram.data(),c.vram.size());put(vram.data(),vram.size());put(ram.data(),ram.size());
    static_assert(sizeof(ReplayCommand)==8);
    put(c.trace.data(),c.trace.size()*sizeof(ReplayCommand));
    if(!out)throw psprecomp::Error("GE capture write failed");
}
std::size_t GeServices::replay_word_changes()const{return capture_?capture_->changes:0;}
void GeServices::restore(const ReplayState& s,const std::vector<ReplayCommand>& trace){
    std::lock_guard lock(mutex_);if(!queue_.empty())throw psprecomp::Error("GE replay state needs an idle GE");
    if(!trace.empty()&&!capture_)capture_=std::make_unique<Capture>();
    if(capture_){capture_->expected=trace;capture_->next=0;capture_->changes=0;}
    registers_=s.registers;matrices_=s.matrices;palette_=s.palette;palette_dirty_bytes_=unsigned(palette_.size());decoded_palette_format_=UINT32_MAX;
    vertex_address_=s.vertex_address;index_address_=s.index_address;offset_=0;carry_.u=s.carry_u;carry_.v=s.carry_v;carry_.normal=s.carry_normal;
    raster_state_changed_=true;command_block_size_=0;
    latched_.clear();latched_next_=0;zero_normal_sign_=s.zero_normal_sign;vertex_layout_={};kernel_.memory.set_vram_translation_width(s.translation_width);
}
GeServices::~GeServices() {
    if(!thread_.joinable())return;
    {std::lock_guard lock(mutex_);stopping_=true;}work_.notify_one();thread_.join();
}
std::string GeServices::queue_summary() {
    std::lock_guard lock(mutex_);std::string out="GE queue:";
    for(const auto id:queue_){const auto& list=lists_.at(id);out+=" "+std::to_string(id)+"(status="+std::to_string(list.status.load())+" pc="+psprecomp::hex32(list.pc)
        +" stall="+psprecomp::hex32(list.stall.load())+(list.paused?" paused":"")+")";}
    out+=" callbacks_pending="+std::to_string(callbacks_pending_.size())+(kicked_?" kicked":"")+(executing_?" executing":"")+(error_?" error":"");
    return out;
}
void GeServices::run() {
    auto publish=[this]{const auto totals=CostClock::instance().snapshot();for(unsigned i=0;i<totals.size();++i)thread_costs_[i].store(totals[i],std::memory_order_relaxed);};
    std::unique_lock lock(mutex_);
    while(!stopping_) {
        if(!kicked_){executing_=false;idle_.notify_all();publish();CostScope idle(Cost::Idle);work_.wait(lock,[this]{return kicked_||stopping_;});continue;}
        kicked_=false;executing_=true;lock.unlock();
        // Every 4096 commands execute paces the batched work (register copies, triangles, CLUT versions) and decodes
        // on; it returns at a stall, an empty queue or shutdown.
        bool more=false;
        try{more=execute(4096);}
        catch(...){lock.lock();error_=std::current_exception();attention_=true;executing_=false;idle_.notify_all();lock.unlock();Kernel::wake_idle();return;}
        lock.lock();kicked_|=more;
    }
    executing_=false;idle_.notify_all();
}
void GeServices::drain() {
    if(threaded_){std::unique_lock lock(mutex_);idle_.wait(lock,[this]{return error_||(!kicked_&&!executing_);});}
    pump();
}
void GeServices::service() {
    if(!attention_.load(std::memory_order_acquire))return;
    std::unique_lock lock(mutex_);
    if(error_)std::rethrow_exception(error_);
    if(callbacks_pending_.empty()){attention_=false;return;}
    const auto callback=callbacks_pending_.front();lock.unlock();
    if(kernel_.interrupt(callback.entry,callback.value,callback.argument,callback.gp)){
        lock.lock();callbacks_pending_.pop_front();lists_.at(callback.list).callback_pending=false;if(callbacks_pending_.empty())attention_=false;
    }
}
void GeServices::enqueue(bool head) {
    const auto address=kernel_.arg(0),stall=kernel_.arg(1),callback=kernel_.arg(2),args=kernel_.arg(3);
    if((address&3)||(stall&3)||!kernel_.memory.contains(address,4)){kernel_.result(0x80000107);return;}
    if(args){if(kernel_.memory.load32(args)<16){kernel_.result(0x80000107);return;}if(kernel_.memory.load32(args+4))throw psprecomp::Error("GE per-list context contract requires implementation");}
    {
        std::lock_guard lock(mutex_);
        // A callback slot need not have a handler at enqueue time. FINISH resolves it.
        if(queue_.size()>=64){kernel_.result(0x80000022);return;}
        const auto id=next_id_++;auto& list=lists_[id];list.pc=address&0x0fffffffu;list.stall=stall&0x0fffffffu;list.callback=callback;
        if(head&&!queue_.empty())queue_.insert(queue_.begin()+1,id);else if(head)queue_.push_front(id);else queue_.push_back(id);kernel_.result(id);
    }
    kick();
}
void GeServices::pump() {
    if(!threaded_&&!queue_.empty())execute(4096);
    service();
}
bool GeServices::execute(unsigned budget) {
    // Select once per pump. Normal gameplay has no trace allocation or per-command observation.
    return capture_?execute_commands<true>(budget):execute_commands<false>(budget);
}
template<bool Observe> bool GeServices::execute_commands(unsigned budget) {
    CostScope scope(Cost::Ge);
    // Keep the row permutation stable until this bounded group lands, including on stalls.
    std::lock_guard translation(translation_mutex_);
    // A failing command still lands the batch the lanes are rasterizing; a second error yields to the first.
    struct Landing{GeServices& ge;~Landing(){try{ge.land_running();}catch(...){}}}const landing{*this};
    raster_state_changed_=true;command_block_size_=0;
    const auto started=std::chrono::steady_clock::now();const auto before=commands;
    // lists_ never erases entries, so the front list's node stays valid until this thread pops it from the queue
    // (the guest only inserts behind the front).
    List* front=nullptr;
    unsigned count=0;
    // The GE thread is a device: a runtime stop between guest runs (module loads, finished host calls) does not end
    // its queued work; only shutdown does. The synchronous pump runs on the guest thread and yields to the stop.
    for(;(threaded_||(count<budget&&!kernel_.machine.stopped()))&&!stopping_.load(std::memory_order_relaxed);++count) {
        // The GE thread goes on with its lists without landing the batch: every budget of commands it hands the
        // queued rows to the lanes once the previous group has landed, and decodes on.
        if(threaded_&&count==budget){count=0;pace_raster();}
        if(!front){std::lock_guard lock(mutex_);if(queue_.empty())break;front=&lists_.at(queue_.front());}
        auto& list=*front;
        if(list.paused.load(std::memory_order_relaxed)){std::lock_guard lock(mutex_);if(list.paused){latched_.clear();latched_next_=0;list.status=4;break;}}
        if(!list.started){offset_=0;list.started=true;if(capture_)capture_start(list.pc);}
        // Acquire: the guest wrote the commands below a new stall address before publishing it.
        const auto stall=list.stall.load(std::memory_order_acquire);
        if(stall&&list.pc==stall){list.status=3;++stall_breaks;break;}
        list.status=2;const auto address=list.pc;unsigned word{};
        if(address-command_block_first_>=command_block_size_){
            if(latched_next_==latched_.size())latch(list,stall);
            if(latched_next_==latched_.size())read_command_block(address,stall);
        }
        if(const auto offset=address-command_block_first_;offset<command_block_size_)std::memcpy(&word,command_block_.data()+offset,4);
        else if(latched_next_<latched_.size()&&latched_[latched_next_].pc==address)word=latched_[latched_next_++].word;
        else{
            hazard(address,4);
            try{word=read32(address);}catch(const psprecomp::Error& error){unsupported("GE command fetch at "+psprecomp::hex32(address)+" stall="+psprecomp::hex32(stall)+" offset="+psprecomp::hex32(offset_)+": "+error.what());}
        }
        if constexpr(Observe)word=capture_->observe(address,word);
        recent_commands_[recent_count_++%16]={address,word};const auto op=word>>24,value=word&0x00ffffff;list.pc+=4;++commands;
        if(registers_[op]!=value){registers_[op]=value;raster_state_changed_|=raster_register(op);draw_state_changed_|=draw_register(op);}
        try{switch(op) {
        case 0:case 0xff:break;
        case 1:vertex_address_=relative(value);break;
        case 2:index_address_=relative(value);break;
        case 4:primitive(value);break;
        case 5:bezier(value);break;
        case 6:spline(value);break;
        case 7:case 9:throw psprecomp::Error("Unsupported GE geometry command "+psprecomp::hex32(op)+" at "+psprecomp::hex32(address));
        case 8:list.pc=relative(value)&~3u;break;
        case 10:if(list.stack.size()<2){list.stack.emplace_back(list.pc,offset_);list.pc=relative(value)&~3u;}break;
        case 11:if(list.stack.empty())throw psprecomp::Error("GE return stack underflow");list.pc=list.stack.back().first;offset_=list.stack.back().second;list.stack.pop_back();break;
        case 12:{
            flush_raster();  // a list reports done only after every pixel it wrote has landed
            {
                std::lock_guard lock(mutex_);++completed_lists;list.status=0;
                if(list.finished&&callbacks_.contains(list.callback)){const auto& cb=callbacks_.at(list.callback);if(cb.finish){callbacks_pending_.push_back({cb.finish,list.finish,cb.finish_arg,cb.gp,queue_.front()});list.callback_pending=true;attention_=true;}}
                queue_.pop_front();front=nullptr;command_block_size_=0;
            }
            if(capture_)capture_end();
            if(threaded_)Kernel::wake_idle();
            break;
        }
        case 14:throw psprecomp::Error("GE signal behavior contract requires implementation");
        case 15:list.finish=value&0xffff;list.finished=true;break;
        case 0x13:offset_=value<<8;break;
        case 0x14:offset_=address;break;
        case 0x2b:case 0x3b:case 0x3d:case 0x3f:case 0x41:{
            const unsigned index_register=op-1,index=registers_[index_register];
            const unsigned start=op==0x2b?0:op==0x3b?96:op==0x3d?108:op==0x3f?120:136;
            const unsigned count=op==0x2b?96:op==0x3f?16:12;
            matrices_[start+(index%count)]=std::bit_cast<float>(value<<8);registers_[index_register]=(index+1)%count;break;
        }
        case 0xc4:{const unsigned bytes=(value&63)*32;if(bytes>palette_.size())throw psprecomp::Error("GE CLUT load exceeds palette capacity");palette_dirty_bytes_=std::max(palette_dirty_bytes_,bytes);if(bytes){const auto source=(registers_[0xb0]&0x00fffff0)|((registers_[0xb1]&0x00ff0000)<<8);hazard(source,bytes);kernel_.memory.device_copy_out(source,std::span(palette_).first(bytes));}break;}
        case 0xea:transfer(value);break;
        // Immediate vertex attributes are latched above. Only VAP submits a vertex.
        case 0xf0:case 0xf1:case 0xf2:case 0xf3:case 0xf4:case 0xf5:case 0xf6:case 0xf8:case 0xf9:break;
        case 0xf7:{
            if((value&0xffff00)||(registers_[0xd3]&1))throw psprecomp::Error("Unsupported GE immediate primitive or flags");
            const bool through=registers_[0x12]&(1u<<23);
            const int x=(int(registers_[0xf0]&65535)-(through?32768:int(registers_[0x4c]&65535)))>>4;
            const int y=(int(registers_[0xf1]&65535)-(through?32768:int(registers_[0x4d]&65535)))>>4;
            ++draws;
            const auto inside=[&](unsigned lo,unsigned hi){
                return x>=int(lo&1023)&&x<=int(hi&1023)&&y>=int((lo>>10)&1023)&&y<=int((hi>>10)&1023);
            };
            if(!inside(registers_[0x15],registers_[0x16])||!inside(registers_[0xd4],registers_[0xd5]))break;
            flush_raster();prepare_raster_memory();command_block_size_=0;
            auto state=fragment_state();state.dither=false;
            // A single point at the origin addresses the base even before a row stride is set.
            if(!state.width&&!x&&!y)state.width=1;
            if(x>=int(state.width))throw psprecomp::Error("Immediate point outside framebuffer stride");
            RasterCounters counts{};
            fragment(state,counts,x,y,float(registers_[0xf2]&65535),registers_[0xf6]|(value<<24));
            fragment_inputs+=counts.inputs;colored_inputs+=counts.colored_inputs;pixels+=counts.pixels;colored_pixels+=counts.colored_pixels;
            break;
        }
        default:if(op<0x10||op>0xee)throw psprecomp::Error("Unknown GE command "+psprecomp::hex32(op)+" at "+psprecomp::hex32(address));break;
        }}catch(const psprecomp::Error& error){unsupported("GE command "+psprecomp::hex32(op)+" at "+psprecomp::hex32(address)+" vertex="+psprecomp::hex32(vertex_address_)+" index="+psprecomp::hex32(index_address_)+": "+error.what());}
    }
    flush_raster();
    if(commands!=before)++pumps;
    pump_nanoseconds+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count();
    return count==budget;
}
const GeServices::VertexLayout& GeServices::vertex_layout() {
    const auto type=registers_[0x12];if(type==vertex_layout_.type)return vertex_layout_;
    unsigned offset=0,alignment=1;
    auto component=[&](unsigned count,unsigned kind){if(!kind)return 0u;const unsigned size=kind==3?4:kind;offset=(offset+size-1)&~(size-1);alignment=std::max(alignment,size);const auto start=offset;offset+=count*size;return start;};
    VertexLayout layout;layout.type=type;layout.weight=component(((type>>14)&7)+1,(type>>9)&3);layout.uv=component(2,type&3);
    if(const unsigned color_kind=(type>>2)&7){const unsigned size=color_kind==7?4:2;offset=(offset+size-1)&~(size-1);layout.color=offset;offset+=size;alignment=std::max(alignment,size);}
    layout.normal=component(3,(type>>5)&3);layout.position=component(3,(type>>7)&3);layout.stride=(offset+alignment-1)&~(alignment-1);
    if(!((type>>7)&3))throw psprecomp::Error("GE vertex has no position");
    layout.single=layout.stride;layout.morphs=((type>>18)&7)+1;layout.stride*=layout.morphs;
    if(layout.morphs>1&&((type>>9)&3))unsupported("GE morphed skinning requires implementation");
    return vertex_layout_=layout;
}
void GeServices::fail(const DrawContext& c,const std::string& message) const {
    if(c.live)unsupported(message);
    std::ostringstream reason;reason<<message<<" (deferred draw)";
    for(unsigned op:{0x12,0x17,0x1c,0x1d,0x1e,0x1f,0xb8,0xc0,0xc6})reason<<" r"<<std::hex<<op<<'='<<psprecomp::hex32(c.r[op]);
    throw psprecomp::Error(reason.str());
}
GeServices::Vertex GeServices::vertex(const DrawContext& c,Carry& carry,unsigned address,unsigned& stride,unsigned index,const std::uint8_t* raw,bool carry_only) {
    const auto& layout=c.layout;const auto type=layout.type;stride=layout.stride;
    if(layout.morphs>1){
        // Morph targets blend every attribute with the MW0-MW7 weights (float24 in 0x2c-0x33).
        DrawContext one=c;one.layout.morphs=1;one.layout.stride=layout.single;
        const auto base=raw?std::uint64_t(address):std::uint64_t(address)+std::uint64_t(index)*layout.stride;
        if(base+layout.stride-1>UINT32_MAX)throw psprecomp::Error("GE vertex range exceeds physical memory");
        Vertex out{};float color[4]{};const auto start=carry;
        for(unsigned k=0;k<layout.morphs;++k){
            const float w=std::bit_cast<float>(c.r[0x2c+k]<<8);
            auto local=start;unsigned single{};
            const auto t=vertex(one,local,unsigned(base)+k*layout.single,single,0,raw?raw+k*layout.single:nullptr,carry_only);
            out.x+=w*t.x;out.y+=w*t.y;out.z+=w*t.z;out.u+=w*t.u;out.v+=w*t.v;out.nx+=w*t.nx;out.ny+=w*t.ny;out.nz+=w*t.nz;
            for(unsigned ch=0;ch<4;++ch)color[ch]+=w*float((t.color>>(8*ch))&255);
        }
        if(type&3){carry.u=out.u;carry.v=out.v;}else{out.u=start.u;out.v=start.v;}
        if((type>>5)&3){carry.normal={out.nx,out.ny,out.nz};}else{out.nx=start.normal[0];out.ny=start.normal[1];out.nz=start.normal[2];}
        if((type>>2)&7){for(unsigned ch=0;ch<4;++ch)out.color|=unsigned(std::clamp(color[ch],0.0f,255.0f))<<(8*ch);}
        else out.color=c.r[0x55]|((c.r[0x58]&255)<<24);
        if(!finite(out.x)||!finite(out.y)||!finite(out.z))fail(c,"Nonfinite GE morphed vertex");
        return out;
    }
    const auto weight_kind=(type>>9)&3,weight_count=((type>>14)&7)+1,weight_offset=layout.weight;
    const auto uv_kind=type&3,uv_offset=layout.uv;const unsigned color_kind=(type>>2)&7,color_offset=layout.color;
    const auto normal_kind=(type>>5)&3,normal_offset=layout.normal;const auto position_kind=(type>>7)&3,position=layout.position;
    if(!raw) {
        const auto indexed_address=std::uint64_t(address)+std::uint64_t(index)*stride;
        if(indexed_address>UINT32_MAX||!kernel_.memory.contains(static_cast<unsigned>(indexed_address),stride))throw psprecomp::Error("GE vertex range exceeds physical memory");
        address=static_cast<unsigned>(indexed_address);hazard(address,stride);
        // Direct mode decodes the whole vertex from one live range; checked mode keeps per-component device reads.
        raw=reads_.pointer(address,stride);
    }
    auto read_u8=[&](unsigned p)->std::uint8_t{return raw?raw[p-address]:kernel_.memory.device_load8(p);};
    auto read_u16=[&](unsigned p)->std::uint16_t{return raw?std::uint16_t(raw[p-address]|(raw[p-address+1]<<8)):read16(p);};
    auto read_u32=[&](unsigned p)->unsigned{return raw?unsigned(raw[p-address])|(unsigned(raw[p-address+1])<<8)|(unsigned(raw[p-address+2])<<16)|(unsigned(raw[p-address+3])<<24):read32(p);};
    Vertex v;v.u=carry.u;v.v=carry.v;v.color=c.r[0x55]|((c.r[0x58]&255)<<24);
    if(uv_kind) {
        auto read=[&](unsigned i){const auto p=address+uv_offset+i*(uv_kind==3?4:uv_kind);return uv_kind==3?std::bit_cast<float>(read_u32(p)):uv_kind==2?float(read_u16(p)):float(read_u8(p));};
        // A degenerate strip connector may never sample its UVs. Preserve the
        // attributes for carry and validate at texture lookup before conversion.
        v.u=read(0);v.v=read(1);
        if(!(type&(1u<<23))&&uv_kind!=3){const auto scale=uv_kind==1?128.0f:32768.0f;v.u/=scale;v.v/=scale;}
        carry.u=v.u;carry.v=v.v;
    }
    if(normal_kind)for(unsigned i=0;i<3;++i) {
        const auto p=address+normal_offset+i*(normal_kind==3?4:normal_kind);
        const auto value=normal_kind==3?std::bit_cast<float>(read_u32(p)):normal_kind==2?float(static_cast<std::int16_t>(read_u16(p)))/32768.0f:float(static_cast<std::int8_t>(read_u8(p)))/128.0f;
        if(!finite(value))throw psprecomp::Error("Nonfinite GE vertex normal");carry.normal[i]=value;
    }
    v.nx=carry.normal[0];v.ny=carry.normal[1];v.nz=carry.normal[2];
    if(carry_only)return v;
    if(color_kind==7)v.color=read_u32(address+color_offset);
    else if(color_kind){if(color_kind<4||color_kind>6)throw psprecomp::Error("Invalid GE vertex color format");v.color=rgba_from_pixel(read_u16(address+color_offset),color_kind-4);}
    float values[3]{};
    for(unsigned i=0;i<3;++i){
        const auto p=address+position+i*(position_kind==3?4:position_kind);
        if(position_kind==3)values[i]=std::bit_cast<float>(read_u32(p));
        else if(position_kind==2)values[i]=(i==2&&(type&(1u<<23)))?read_u16(p):static_cast<std::int16_t>(read_u16(p));
        else values[i]=(i==2&&(type&(1u<<23)))?read_u8(p):static_cast<std::int8_t>(read_u8(p));
        if((type&(1u<<23))&&!finite(values[i]))fail(c,"Nonfinite GE through vertex position");
    }
    if(!(type&(1u<<23))&&position_kind!=3){const auto scale=position_kind==1?128.0f:32768.0f;for(auto& value:values)value/=scale;}
    v.x=values[0];v.y=values[1];v.z=values[2];
    if(weight_kind&&!(type&(1u<<23))) {
        std::array<float,8> weights;
        for(unsigned bone=0;bone<weight_count;++bone) {
            const auto p=address+weight_offset+bone*(weight_kind==3?4:weight_kind);
            weights[bone]=weight_kind==3?std::bit_cast<float>(read_u32(p)):weight_kind==2?float(read_u16(p))/32768.0f:float(read_u8(p))/128.0f;
            if(!finite(weights[bone]))fail(c,"Nonfinite GE skinning weight");
        }
        std::array<float,3> position,normal;skin(c.m,weights.data(),weight_count,{values[0],values[1],values[2]},{v.nx,v.ny,v.nz},position,normal);
        for(unsigned axis=0;axis<3;++axis)if(!finite(position[axis])||!finite(normal[axis]))fail(c,"Nonfinite GE skinned vertex");
        v.x=position[0];v.y=position[1];v.z=position[2];v.nx=normal[0];v.ny=normal[1];v.nz=normal[2];
    }
    return v;
}
void GeServices::primitive(unsigned value) {
    prepare_raster_memory();
    ++draws;const auto count=value&0xffff,type=(value>>16)&7;
    if(!(registers_[0xd3]&1)) {
        if(type==6&&!(count&1)&&(registers_[0x12]&(1u<<23))&&!((registers_[0x12]>>11)&3)){rectangles(count);return;}
        if((type>=1&&type<=5)||(type==6&&!(registers_[0x12]&(1u<<23)))){geometry(type,count);return;}
        unsupported("GE shaded primitive requires implementation: prim="+psprecomp::hex32(value));
    }
    if(registers_[0xe8]||registers_[0xe9])throw psprecomp::Error("GE masked-clear contract requires implementation");
    if(type>=3&&type<=5&&(registers_[0x12]&(1u<<23))){
        geometry(type,count);++clears;return;
    }
    if(type!=6||(count&1)||!(registers_[0x12]&(1u<<23))||((registers_[0x12]>>11)&3))throw psprecomp::Error("Unsupported GE clear geometry");
    const unsigned width=registers_[0x9d]&0x7ff,depth_width=registers_[0x9f]&0x7ff,format=registers_[0xd2]&3;
    // The GE does not validate strides: with stride 0 every row addresses the first one (base+x*bytes).
    const int row_limit=width?int(width):1024;
    const auto color_base=framebuffer(registers_[0x9c],registers_[0x9d]),depth_base=depthbuffer(registers_[0x9e],registers_[0x9f],format);
    for(unsigned i=0;i<count;i+=2) {
        unsigned stride{};const auto context=live_context();const auto first=vertex(context,carry_,vertex_address_,stride),second=vertex(context,carry_,vertex_address_+stride,stride);vertex_address_+=2*stride;
        const auto clip1=registers_[0xd4],clip2=registers_[0xd5],region1=registers_[0x15],region2=registers_[0x16];
        const int x0=std::max({0,int(std::floor(std::min(first.x,second.x))),int(clip1&1023),int(region1&1023)}),y0=std::max({0,int(std::floor(std::min(first.y,second.y))),int((clip1>>10)&1023),int((region1>>10)&1023)});
        const int x1=std::min({row_limit,int(std::ceil(std::max(first.x,second.x))),int((clip2&1023)+1),int((region2&1023)+1)}),y1=std::min({1024,int(std::ceil(std::max(first.y,second.y))),int(((clip2>>10)&1023)+1),int(((region2>>10)&1023)+1)});
        unsigned color=second.color,mask=0;
        if(format==3){if(registers_[0xd3]&0x100)mask|=0xffffff;if(registers_[0xd3]&0x200)mask|=0xff000000;}
        else if(format==0){color=((color&255)>>3)|((((color>>8)&255)>>2)<<5)|((((color>>16)&255)>>3)<<11);if(registers_[0xd3]&0x100)mask=0xffff;}
        else if(format==1){color=((color&255)>>3)|((((color>>8)&255)>>3)<<5)|((((color>>16)&255)>>3)<<10)|((color>>16)&0x8000);if(registers_[0xd3]&0x100)mask|=0x7fff;if(registers_[0xd3]&0x200)mask|=0x8000;}
        else {color=((color&255)>>4)|((((color>>8)&255)>>4)<<4)|((((color>>16)&255)>>4)<<8)|((color>>16)&0xf000);if(registers_[0xd3]&0x100)mask|=0xfff;if(registers_[0xd3]&0x200)mask|=0xf000;}
        // Live views from prepare_raster_memory cover the scissor/region rectangle that bounds this clear.
        const unsigned bytes=format==3?4:2,full=format==3?0xffffffffu:0xffffu;const bool clear_depth=registers_[0xd3]&0x400;
        const auto depth_value=static_cast<std::uint16_t>(std::clamp(second.z,0.0f,65535.0f));
        // Rows are independent fills of the current target: the lanes take them in primitive order like any draw, so
        // a clear no longer drains the queued draws. The views are this draw's, as later draws may move them.
        auto* const color_bytes=color_memory_.bytes;auto* const depth_bytes=depth_memory_.bytes;
        // A translated depth mirror keeps its translation width while lists execute, as in fragment_state.
        auto* const edram=!depth_bytes&&depth_memory_.size&&direct_memory_?kernel_.memory.raw_pointer(0x44000000u,0x200000u):nullptr;
        const auto translation=kernel_.memory.vram_translation_width();
        raster_rows(y0,y1,x0,x1,[=,this](int first,int last,RasterCounters&){
        for(int y=first;y<last;++y)for(int x=x0;x<x1;++x){
            const auto pixel=y*width+x;const auto address=color_base+pixel*bytes;
            if(mask){
                if(auto* p=color_bytes?color_bytes+std::size_t(pixel)*bytes:nullptr){
                    // A mask covering the whole pixel leaves nothing of the old value.
                    unsigned old=0;if(mask!=full){old=unsigned(p[0])|(unsigned(p[1])<<8);if(bytes==4)old|=(unsigned(p[2])<<16)|(unsigned(p[3])<<24);}
                    const auto value=(old&~mask)|(color&mask);p[0]=std::uint8_t(value);p[1]=std::uint8_t(value>>8);if(bytes==4){p[2]=std::uint8_t(value>>16);p[3]=std::uint8_t(value>>24);}
                }else if(format==3)write32(address,(read32(address)&~mask)|(color&mask));else write16(address,(read16(address)&~mask)|(color&mask));
            }
            if(clear_depth){
                const auto depth_pixel=y*depth_width+x;
                if(auto* p=depth_bytes?depth_bytes+std::size_t(depth_pixel)*2:nullptr){p[0]=std::uint8_t(depth_value);p[1]=std::uint8_t(depth_value>>8);}
                else if(edram)std::memcpy(edram+edram_offset(depth_base+depth_pixel*2,translation),&depth_value,2);
                else write16(depth_base+depth_pixel*2,depth_value);
            }
        }
        });
    }
    ++clears;
}
void GeServices::transfer(unsigned value) {
    const unsigned bytes=(value&1)?4:2,width=(registers_[0xee]&1023)+1,height=((registers_[0xee]>>10)&1023)+1;
    const auto source=framebuffer(registers_[0xb2],registers_[0xb3]),destination=framebuffer(registers_[0xb4],registers_[0xb5]);
    const auto source_width=registers_[0xb3]&0x7ff,destination_width=registers_[0xb5]&0x7ff;
    const unsigned sx=registers_[0xeb]&1023,sy=(registers_[0xeb]>>10)&1023,dx=registers_[0xec]&1023,dy=(registers_[0xec]>>10)&1023;
    // The copy follows every earlier draw. Queued rows land first only when they write either rectangle or read the
    // destination (texture uploads usually touch neither); rectangles without one live host range always flush.
    if(!batch_.empty()||!running_.empty()){
        auto rectangle=[&](unsigned base,unsigned stride,unsigned x,unsigned y)->std::optional<Span>{
            const auto first=base+(y*stride+x)*bytes,length=((height-1)*stride+width)*bytes;
            const auto* p=std::as_const(kernel_.memory).raw_pointer(psprecomp::GuestMemory::canonical(first)|0x40000000u,length);
            if(!p)return std::nullopt;
            return Span{reinterpret_cast<std::uintptr_t>(p),reinterpret_cast<std::uintptr_t>(p)+length};
        };
        const auto read=rectangle(source,source_width,sx,sy),written=rectangle(destination,destination_width,dx,dy);
        auto touches=[&](Span color,Span depth,const Spans& textures,Span vertices){
            return overlaps(*read,color)||overlaps(*read,depth)||overlaps(*written,color)||overlaps(*written,depth)||overlaps(*written,textures)
                ||overlaps(*written,vertices);
        };
        if(!read||!written||touches(batch_color_,batch_depth_,batch_textures_,batch_vertices_))flush_raster();
        else if(touches(running_color_,running_depth_,running_textures_,running_vertices_))land_running();
    }
    command_block_size_=0;
    std::vector<std::uint8_t> data(width*height*bytes);
    for(unsigned row=0;row<height;++row)kernel_.memory.device_copy_out(source+((sy+row)*source_width+sx)*bytes,std::span(data).subspan(row*width*bytes,width*bytes));
    for(unsigned row=0;row<height;++row)kernel_.memory.device_copy_in(destination+((dy+row)*destination_width+dx)*bytes,std::span(data).subspan(row*width*bytes,width*bytes));
}
}
