#pragma once
#include "psp_kernel.hpp"
#include "psprecomp/common.hpp"
#include "psp_ge_workers.hpp"
#include "psp_device_reads.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <cstring>
#include "psp_pixels.hpp"
#include <type_traits>
#include <bit>
#include <utility>
#include <memory>
#include <new>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

namespace pspnative {
// Exact inline forms of std::isfinite/std::floor for per-pixel paths (MSVC calls the CRT for both).
inline bool finite(float value){return (std::bit_cast<std::uint32_t>(value)&0x7f800000u)!=0x7f800000u;}
// Exact for finite |value| < 2^31; callers bound coordinates first.
inline int floor_int(float value){const int truncated=int(value);return truncated-int(float(truncated)>value);}
// Reduce distant finite projections before converting to fixed point. A whole
// texture period preserves the bilinear fraction and both neighbor addresses.
inline float bounded_texel(float coordinate,unsigned size,bool clamp){
    if(std::abs(coordinate)<=1048576.0f)return coordinate;
    if(!finite(coordinate))throw psprecomp::Error("Nonfinite GE projected texture coordinate");
    if(clamp)return coordinate<0?-1.0f:float(size)+1.0f;
    return std::fmod(coordinate,float(size));
}
// Bilinear texel below coordinate-0.5 and its four fraction bits. Scaling by 16 is exact, so one floor gives both
// where s>=0 (s-texel is exact there too); below zero s-texel rounds like 1-|fraction| and keeps that subtraction.
PSP_NATIVE_FORCEINLINE std::pair<int,unsigned> bilinear_split(float coordinate){
    const float s=coordinate-0.5f;const int scaled=floor_int(s*16),texel=scaled>>4;
    return {texel,unsigned(s>=0?scaled&15:std::min(std::max(floor_int((s-texel)*16),0),15))};
}
// Whether a texture level register (0xc8) fixes the level at zero or below: level mode 1 with no positive offset.
PSP_NATIVE_FORCEINLINE bool magnifies(unsigned level){return (level&3)==1&&std::int8_t(level>>16)<=0;}
// Byte of the 2 MiB eDRAM image that a VRAM window address (any of its four mirrors) reaches with translation width
// `width`: GuestMemory's bit routing, compared with device reads for every mirror, width and offset in ge_edram_tests.
PSP_NATIVE_FORCEINLINE std::uint32_t edram_offset(std::uint32_t address,std::uint32_t width){
    const auto relative=(address&0x1fffffffu)-0x04000000u,mirror=(relative>>21)&3u;auto offset=relative&0x1fffffu;
    if(!(mirror&1u))return offset;
    if(mirror==3u){
        if(!width){const auto different=((offset>>9u)^(offset>>10u))&1u;offset^=different*0x600u;}
        else{const auto mask=width-32u;const auto wrapped=(offset&(width>>1u))>>(std::countr_zero(width)-6u);offset=(offset&~mask)|(((offset&mask)<<1u)&mask)|wrapped;}
    }
    return offset^(width?(width<<3u)|0x40u:0x600u);
}
// Skinned position and normal: each bone's weighted 3x4 matrix (12 floats, translation last) accumulates into both,
// truncating to 24 bits after every multiply and add in the GE's per-row order.
void skin(const float* bones,const float* weights,unsigned count,const std::array<float,3>& position,const std::array<float,3>& normal,
    std::array<float,3>& skinned_position,std::array<float,3>& skinned_normal);
class GeServices {
public:
    // threaded runs display lists on a GE host thread beside the guest (A6); otherwise pump() executes them.
    explicit GeServices(Kernel& kernel,bool direct_memory=false,unsigned raster_threads=1,bool threaded=false);
    ~GeServices();
    GeServices(const GeServices&)=delete;
    GeServices& operator=(const GeServices&)=delete;
    // Machine thread: executes queued commands (synchronous mode), then delivers one pending FINISH callback
    // and reports a GE thread failure.
    void pump();
    // pump(), waiting first until the GE thread has executed every command it was given (tests).
    void drain();
    // The GE thread's cost totals as of its last executed batch of commands.
    CostClock::Totals thread_costs() const{CostClock::Totals totals{};for(unsigned i=0;i<totals.size();++i)totals[i]=thread_costs_[i].load(std::memory_order_relaxed);return totals;}
    bool threaded() const{return threaded_;}
    // Queued lists (id, status, pc, stall) and pending callbacks, for reports of threads blocked on the GE.
    std::string queue_summary();
    std::uint64_t commands{},clears{},draws{};
    std::uint64_t pixels{},colored_pixels{};
    std::uint64_t triangles{},culled_triangles{},fragment_inputs{},colored_inputs{};  // colored inputs exclude triangle pixels the depth test rejected before shading
    std::uint64_t deferred_draws{};  // draws whose geometry the raster lanes computed
    std::uint64_t parallel_jobs{},parallel_pixels{},completed_lists{},pump_nanoseconds{},pumps{},stall_breaks{};
#ifdef PSP_NATIVE_VULKAN
    std::uint64_t vulkan_batches()const;
#endif
    bool parallel_enabled()const{return parallel_enabled_;}
    // A queued list has executable commands for pump() now (not paused or waiting at its stall address).
    bool busy()const{if(threaded_||queue_.empty())return false;const auto& list=lists_.at(queue_.front());return !list.paused&&!(list.stall&&list.pc==list.stall);}
    void toggle_parallel(){parallel_enabled_=!parallel_enabled_;}
    unsigned raster_lanes() const {return workers_?workers_->lanes():1;}
    // GE state as a list starts, for local list captures (PSP_NATIVE_GE_CAPTURE=directory|first list|count[|draws]) that
    // tests/ge_replay.cpp replays; captures hold game data and stay local diagnostics, never in Git or releases.
    struct ReplayState {
        std::array<unsigned,256> registers{};std::array<float,148> matrices{};std::array<std::uint8_t,1024> palette{};
        unsigned vertex_address{},index_address{},pc{},translation_width{};float carry_u{},carry_v{};std::array<float,3> carry_normal{};float zero_normal_sign{1};
    };
    // Replay only: an idle GE takes a captured state before its list is enqueued.
    static constexpr std::size_t max_replay_commands=8u*1024u*1024u;  // 64 MiB at eight bytes per command
    struct ReplayCommand {std::uint32_t pc,word;};
    void restore(const ReplayState& state,const std::vector<ReplayCommand>& trace={});
    std::size_t replay_word_changes()const;  // read after drain only
    // Diagnostic replay only. execute(1) lands every draw, changing batch boundaries.
    struct ReplayStep {unsigned pc,word,vertex,texture;};
    ReplayStep replay_step(){
        if(!busy())throw psprecomp::Error("GE step needs a runnable synchronous list");
        const auto vertex=vertex_address_;
        const auto texture=uses_texture()?(registers_[0xa0]&0xfffff0u)|((registers_[0xa8]&0xff0000u)<<8):0u;
        const auto before=commands;
        execute(1);
        if(commands!=before+1)throw psprecomp::Error("GE replay made no progress");
        const auto [pc,word]=recent_commands_[(recent_count_-1)%recent_commands_.size()];
        return {pc,word,vertex,texture};
    }
private:
    struct Capture;
    std::unique_ptr<Capture> capture_;
    void capture_start(unsigned pc);
    void capture_end();
    // The guest thread writes stall, status and paused (under mutex_); the executing thread owns the rest once queued.
    struct List {unsigned pc{},callback{},finish{};std::atomic<unsigned> stall{},status{1};bool finished{},started{},callback_pending{};std::atomic<bool> paused{};std::vector<std::pair<unsigned,unsigned>> stack;};
    struct Callback {unsigned signal{},signal_arg{},finish{},finish_arg{},gp{};};
    struct Pending {unsigned entry{},value{},argument{},gp{},list{};};
    struct Vertex {float x{},y{},z{},u{},v{},nx{},ny{},nz{};unsigned color{};};
    // Attribute offsets of the vertex type in register 0x12, recomputed only when that register changes.
    // A morphed type stores `morphs` consecutive vertices of `single` bytes each; stride spans them all.
    struct VertexLayout {unsigned type{~0u},stride{},weight{},uv{},color{},normal{},position{},morphs{1},single{};};
    VertexLayout vertex_layout_;
    Kernel& kernel_;
    DeviceReads reads_;
    // mutex_ guards lists_ insertion, queue_, callbacks_, callbacks_pending_ and error_ between the guest and GE
    // threads. kicked_ asks the GE thread to execute (commands were queued, the stall moved or a list continued).
    const bool threaded_;
    mutable std::mutex mutex_;
    std::mutex translation_mutex_;
    std::condition_variable work_,idle_;
    bool kicked_{},executing_{};
    std::atomic<bool> stopping_{},attention_{};  // attention_: a callback or error waits for the machine thread
    std::exception_ptr error_;
    std::array<std::atomic<std::uint64_t>,unsigned(Cost::Count)> thread_costs_{};
    std::thread thread_;
    void kick(){{std::lock_guard lock(mutex_);kicked_=true;}work_.notify_one();}
    void run();
    template<bool Observe> bool execute_commands(unsigned budget);
    bool execute(unsigned budget);  // true when it stopped at the budget with commands possibly left
    void service();
    bool parallel_enabled_{true};
    struct ReadView {const std::uint8_t* bytes{};unsigned address{},size{};};
    struct WriteView {std::uint8_t* bytes{};unsigned address{},size{};};
    // Register snapshots for one primitive; registers cannot change while it rasterizes.
    struct FragmentState {
        unsigned format{},width{},depth_width{},bytes{},color_base{},depth_base{};
        std::uint8_t* color{};std::uint8_t* depth{};  // live views covering every pixel of the primitive, or null
        // A depth view through a translated eDRAM mirror: the image and the translation width, fixed while lists execute.
        std::uint8_t* edram{};unsigned translation{};
        // Color in a live view without logic operations or operations that stop rendering: fragment_live applies.
        bool fast{};
        bool color_test{},alpha_test{},stencil_test{},depth_test{},depth_write{},blend{},dither{},logic{};
        unsigned color_fn{},color_ref{},color_mask{},alpha_test_register{};
        unsigned stencil_bits{},stencil_shift{},stencil_max{},stencil_ref{},stencil_mask{},stencil_protected{},stencil_test_register{},stencil_ops{};
        unsigned depth_fn{},fog_color{},blend_register{},fixed_source{},fixed_destination{},logic_op{},write_mask{},rgb_bits{};
        bool hides{};  // a fragment the depth test rejects changes nothing, so it needs no color (hidden())
        std::array<unsigned,4> dither_rows{};
    };
    struct TextureState {
        bool invalid{},swizzle{},clamp_u{},clamp_v{},rgba{};
        unsigned base{},width{},height{},format{},bits{},row_bytes{},mode{},palette_format{},palette_bytes{},function{},scale{},environment{};
        const std::uint8_t* direct{};  // live view covering every texel, or null
        unsigned palette_size{};  // decoded CLUT entries when the primitive was set up
        const unsigned* palette{};  // the colors decoded for that setup
        // Mip levels 1..max_level (TMODE bits 16-18), each with its own base, stride and size registers
        // (0xA0+n, 0xA8+n, 0xB8+n); level 0 is the fields above.
        struct Level {unsigned base{},width{},height{},row_bytes{};const std::uint8_t* direct{};};
        std::array<Level,8> levels{};
        unsigned max_level{},level_mode{},min_filter{},mag_filter{};
        bool clut_per_level{};  // TMODE bit 8: indexed levels above 0 select their own CLUT entries
        float bias{};  // TEXLEVEL bits 16-23: signed level offset in sixteenths
        float slope{};  // TEXLODSLOPE (0xD0), the 24-bit float used by the slope level mode
        // Level choice depends on the screen-space texel step (mip levels, a level mode or a bias).
        bool lod{};
        TextureState level(unsigned n) const {
            auto state=*this;const auto& l=levels[n];
            state.base=l.base;state.width=l.width;state.height=l.height;state.row_bytes=l.row_bytes;state.direct=l.direct;return state;
        }
    };
    ReadView texture_memory_;
    WriteView color_memory_,depth_memory_;
    bool direct_memory_{};
    bool parallel_raster_{};
    unsigned raster_threads_{};
    std::unique_ptr<RasterWorkers> workers_;
    // Decoded CLUT colors, newest last. Queued draws keep sampling the version decoded for them, so a CLUT
    // reload does not land the queue; older versions are dropped when it lands.
    std::deque<std::array<unsigned,512>> decoded_palettes_=std::deque<std::array<unsigned,512>>(1);
    unsigned decoded_palette_format_{UINT32_MAX},decoded_palette_size_{};
    unsigned palette_dirty_bytes_{1024};  // CLUT loads rewrite a prefix of palette_
    std::array<unsigned,256> registers_{};
    std::array<float,148> matrices_{};
    std::array<std::uint8_t,1024> palette_{};
    std::map<unsigned,List> lists_;
    std::map<unsigned,Callback> callbacks_;
    std::deque<unsigned> queue_;
    std::deque<Pending> callbacks_pending_;
    std::array<std::pair<unsigned,unsigned>,16> recent_commands_{};
    std::uint64_t recent_count_{};
    unsigned next_id_{1},vertex_address_{},index_address_{},offset_{};
    // Texture coordinates and normal a vertex without them takes from the last decoded vertex.
    struct Carry {float u{},v{};std::array<float,3> normal{};};
    Carry carry_;
    // Registers, matrices and vertex layout one draw's geometry reads: the live ones on this thread, or the
    // copies of a deferred draw that a raster lane transforms.
    struct DrawContext {const unsigned* r;const float* m;VertexLayout layout;bool live;};
    DrawContext live_context(){return {registers_.data(),matrices_.data(),vertex_layout(),true};}
    struct Transformed {
        std::array<float,4> position{},color{};
        std::array<float,3> secondary{};
        float u{},v{},q{1},fog{255};
        static constexpr unsigned invalid_position=1u<<6;
        unsigned outside{};  // six clip-plane bits plus invalid_position
    };
    struct Screen {
        std::int64_t x{},y{};
        float z{},invw{},u{},v{},q{},fog{255};
        std::array<float,4> color{};
        std::array<float,3> secondary{};
    };
    struct RasterTriangle {Screen a,b,c;std::int64_t area;std::array<int,4> bounds;std::array<float,4> flat_color;std::array<float,3> flat_secondary;};
    // A projected line segment from a to b; flat shading takes the second vertex's colors.
    struct RasterLine {Screen a,b;std::array<float,4> flat_color;std::array<float,3> flat_secondary;};
    // Per-thread working storage of build(); the machine thread keeps a separate one for serial draws, because
    // a serial draw's hazard can land a batch whose deferred geometry this thread then helps compute.
    struct Scratch {
        std::vector<Transformed> vertices;std::vector<unsigned> order,stamps=std::vector<unsigned>(65536),slots=std::vector<unsigned>(65536);unsigned generation{};
        std::vector<Screen> screens;std::vector<std::uint8_t> screen_states;
    };
    std::unique_ptr<Scratch> serial_scratch_=std::make_unique<Scratch>();
    struct Bounds {int x0,y0,x1,y1;std::uint64_t work;};
    // Transforms one draw's vertices and appends its visible triangles (types 3-5) or, into lines, its visible
    // segments (types 1-2). indices (count entries) is null for non-indexed draws; run, when given, holds every
    // referenced vertex from index `lowest` on.
    Bounds build(const DrawContext& c,Carry& carry,unsigned type,unsigned count,const std::uint16_t* indices,const std::uint8_t* run,unsigned run_stride,
        unsigned lowest,unsigned vertex_address,Scratch& scratch,std::vector<RasterTriangle>& out,std::uint64_t& triangle_count,std::uint64_t& culled,
        std::vector<RasterLine>* lines=nullptr,const Vertex* mesh=nullptr,std::vector<std::uint32_t>* rows=nullptr);
    // Row range of each triangle a draw keeps, packed first|last<<16 beside its triangles: a lane job scans these words
    // and reads a triangle only when its rows meet the job's, in primitive order.
    static std::uint32_t packed_rows(int first,int last){return std::uint32_t(first)|std::uint32_t(last)<<16;}
    // The registers a draw reads and their snapshots. Consecutive draws with the same values share one; like the
    // triangles, each lives in the arena of its batch.
    struct DrawState {std::array<unsigned,256> registers;FragmentState fragments;TextureState textures;};
    std::array<std::deque<DrawState>,2> draw_states_;std::array<std::size_t,2> draw_states_used_{};
    bool draw_state_changed_{true};
    const DrawState& draw_state();
    // Vertex and index addresses, list control and matrix loads reach a draw outside its register copy.
    static constexpr bool draw_register(unsigned op){return op>=0x12&&!(op>=0x2a&&op<0x2c)&&!(op>=0x3a&&op<0x42);}
    // A batched draw whose geometry the lanes compute when its batch starts or flushes.
    struct DeferredDraw {
#ifdef PSP_NATIVE_VULKAN
        unsigned texture_bytes{};
#endif
        const DrawState* state{};std::array<float,148> matrices;VertexLayout layout;Carry carry;
        const std::uint8_t* run{};unsigned run_stride{},lowest{},type{},count{};
        std::vector<std::uint8_t> bytes;  // the draw's own copy of a checked run
        std::vector<std::uint16_t> indices;std::vector<RasterTriangle> triangles;std::vector<std::uint32_t> rows;std::uint64_t triangle_count{},culled{};Bounds bounds{};
        std::size_t job{};  // index of its raster job in the batch, whose rows narrow to the draw's once known
    };
    // Like triangles, deferred draws live in the arena of their batch; [pending, used) still need geometry.
    std::array<std::deque<DeferredDraw>,2> deferred_;std::array<std::size_t,2> deferred_used_{},deferred_pending_{};
    struct RasterJob;
#ifdef PSP_NATIVE_VULKAN
    struct Compute;
    std::shared_ptr<Compute> compute_;
    void init_compute();
    bool compute_batch(std::vector<RasterJob>& jobs,RasterCounters& counts);
#endif
    unsigned geometry_arena_{};std::size_t geometry_first_{},geometry_count_{};  // the draws geometry_jobs() indexes
    static void geometry_jobs(void* context,int begin,int end,RasterCounters&);
    static void geometry_rows(void* context,int& first,int& last);
    // The pending draws of `arena` as the first phase of a lane job.
    RasterWorkers::Prelude geometry_prelude(unsigned arena,std::vector<RasterJob>* jobs);
    // Adds the computed draws' triangle counters and returns their row hull and raster work; marks them done.
    Bounds finish_geometry(unsigned arena);
    float zero_normal_sign_{1};
    static unsigned relative(unsigned base,unsigned value,unsigned offset);
    unsigned relative(unsigned value) const;
    void prepare_raster_memory();
    // The views above and the two register snapshots stand while no register they read changes; loads of the CLUT an
    // indexed texture uses renew them too. Guest code may move the eDRAM translation between executions.
    void resolve_raster_memory();
    bool raster_state_changed_{true};
    FragmentState fragments_;TextureState textures_;
    static constexpr bool raster_register(unsigned op){return op==0x16||(op>=0x1e&&op<=0x28)||(op>=0x9c&&op<0xea&&op!=0xb0&&op!=0xb1&&op!=0xc4);}
    // Clear mode overrides the regular depth and texture enables.
    bool uses_depth()const{return (registers_[0xd3]&1)?(registers_[0xd3]&0x400):(registers_[0x23]&1);}
    bool uses_texture()const{return !(registers_[0xd3]&1)&&(registers_[0x1e]&1);}
    struct Span;
    bool independent_rows(int first,int last,int left,int right,const Span* sampled=nullptr)const;
    // Row-independent draws rasterize together when the GE next touches overlapping memory or pump() returns.
    struct Span {std::uintptr_t first{},last{};};
    // The textures a batch reads, as separate ranges: one hull of a VRAM and a main RAM texture would cover all the
    // memory between them, and every later transfer or draw target in it would wait for the batch.
    struct Spans {
        std::vector<Span> ranges;
        void add(Span span){
            if(span.first==span.last)return;
            for(auto& range:ranges)if(span.first<=range.last&&range.first<=span.last){range={std::min(range.first,span.first),std::max(range.last,span.last)};return;}
            ranges.push_back(span);
        }
        void clear(){ranges.clear();}
    };
    Span depth_span(int first,int last,int left,int right) const;
    // Batched bodies live in the arena of their batch (like its triangles) until it lands; they are trivially
    // destructible, so resetting the arena releases them.
    struct RasterJob {int first{},last{};void(*call)(const void*,int,int,RasterCounters&){};const void* body{};};
    std::vector<RasterJob>* geometry_batch_{};  // the batch of the draws geometry_jobs() indexes
    void narrow_deferred_rows();  // each of their jobs takes the rows of its transformed draw
    struct BodyArena {
        static constexpr std::size_t capacity=1<<16;
        std::vector<std::unique_ptr<std::byte[]>> chunks;std::size_t chunk{},used{};
        void* allocate(std::size_t size,std::size_t alignment){
            used=(used+alignment-1)&~(alignment-1);
            if(chunk>=chunks.size()||used+size>capacity){if(chunk<chunks.size())++chunk;used=0;if(chunk==chunks.size())chunks.push_back(std::make_unique<std::byte[]>(capacity));}
            auto* p=chunks[chunk].get()+used;used+=size;return p;
        }
        void clear(){chunk=0;used=0;}
    };
    std::array<BodyArena,2> body_arenas_;
    std::vector<RasterJob> batch_;
    Span batch_color_,batch_depth_;Spans batch_textures_;
    // Live vertices of deferred draws, which the lanes decode only when the job runs: a GE transfer over them lands
    // the draws first. geometry() sets deferred_vertices_ for the draw it is about to queue.
    Span batch_vertices_,running_vertices_,deferred_vertices_;
    std::array<std::uintptr_t,5> batch_layout_{};
    int batch_first_{},batch_last_{};std::uint64_t batch_work_{};
    // A batch the lanes rasterize while this thread decodes the next draws. It lands before the GE reads memory it
    // writes and with every flush; its triangles and columns stay in the other of two arenas.
    std::vector<RasterJob> running_;Span running_color_,running_depth_;Spans running_textures_;unsigned arena_{};
    unsigned running_arena_{};
    static void run_jobs(void* jobs,int begin,int end,RasterCounters& counts);
    void start_raster();
    void land_running();
    static bool overlaps(Span a,Span b){return a.first<b.last&&b.first<a.last;}
    static bool overlaps(Span a,const Spans& b){for(const auto& range:b.ranges)if(overlaps(a,range))return true;return false;}
    // Deferred jobs cover their scissor rectangle; their rows and work count once their geometry is known.
    void batch(int first,int last,int left,int right,std::uint64_t work,RasterJob job,bool deferred=false,const Span* sampled=nullptr);
    void flush_raster();
    void pace_raster();  // lands the running group, then starts the queued one on the lanes
    // A draw's vertex or index run, hazard-checked at its place in the list: live bytes in direct mode, otherwise one
    // device copy taken now (the values the per-word device reads would return here). Null above the copy limit.
    std::vector<std::uint8_t> vertex_snapshot_,index_snapshot_;
    // The front list's published commands in execution order, read ahead of the drawing. The PSP's GE is through a
    // list's commands long before this one has rasterized them, and games rely on that: LEGO Batman writes the next
    // frame's camera over the matrix a running list calls near its end. latch() follows jumps, calls and returns up
    // to the stall, END or SIGNAL, and stops before commands in VRAM and after a draw or transfer into main memory,
    // which the GE itself may write; execution then reads on from there.
    static constexpr std::size_t max_latched_commands=256u*1024u;  // also ends the walk of a list that waits in a loop
    std::vector<ReplayCommand> latched_;std::size_t latched_next_{};
    void latch(const List& list,unsigned stall);
    // Commands in VRAM, which draws may write, are read one 128-byte block at a time: the block's bytes land first,
    // and any later draw, copy or list that may write or replace them drops it. host is where the block lives.
    std::array<std::uint8_t,128> command_block_;unsigned command_block_first_{},command_block_size_{};std::uintptr_t command_block_host_{};
    void read_command_block(unsigned address,unsigned stall);
    void drop_command_block(std::uintptr_t first,std::uintptr_t last){if(first<command_block_host_+command_block_size_&&command_block_host_<last)command_block_size_=0;}
    const std::uint8_t* checked_run(std::vector<std::uint8_t>& snapshot,unsigned address,unsigned size){
        if(const auto* live=reads_.pointer(address,size)){hazard(address,size);return live;}
        if(size>0x10000)return nullptr;
        hazard(address,size);snapshot.resize(size);kernel_.memory.device_copy_out(address,snapshot);return snapshot.data();
    }
    // The GE's own reads see batched writes first; mirrors resolve to the same host bytes, unresolved ranges flush.
    void hazard(unsigned address,unsigned size){
        if(batch_.empty()&&running_.empty())return;
        const auto* p=std::as_const(kernel_.memory).raw_pointer(psprecomp::GuestMemory::canonical(address)|0x40000000u,size);
        const Span read{reinterpret_cast<std::uintptr_t>(p),reinterpret_cast<std::uintptr_t>(p)+size};
        if(!p||overlaps(read,batch_color_)||overlaps(read,batch_depth_))flush_raster();
        else if(overlaps(read,running_color_)||overlaps(read,running_depth_))land_running();
    }
    // hazard() for bytes already resolved to live host storage.
    void hazard_bytes(const std::uint8_t* p,unsigned size){
        if(batch_.empty()&&running_.empty())return;
        const Span read{reinterpret_cast<std::uintptr_t>(p),reinterpret_cast<std::uintptr_t>(p)+size};
        if(overlaps(read,batch_color_)||overlaps(read,batch_depth_))flush_raster();
        else if(overlaps(read,running_color_)||overlaps(read,running_depth_))land_running();
    }
    // Bodies own their state (captured by value); the batch may run them after this draw's locals are gone.
    // `sampled`, when given, holds the texture bytes the draw can read (texture_rows); otherwise the whole texture.
    bool batchable(int first,int last,int left,int right,const Span* sampled=nullptr)const{return parallel_enabled_&&parallel_raster_&&raster_threads_!=1&&right>left&&last>first&&independent_rows(first,last,left,right,sampled);}
    Span texture_span(const Span* sampled)const{if(sampled)return *sampled;const auto base=reinterpret_cast<std::uintptr_t>(texture_memory_.bytes);return {base,base+texture_memory_.size};}
    // The bytes of the texture rows that texel coordinates within [low, high] can sample, nearest or bilinear, after
    // wrapping or clamping; none when the coordinates are not finite or within range.
    std::optional<Span> texture_rows(float low,float high)const;
    template<class Body>void queue(int first,int last,int left,int right,std::uint64_t work,Body&& body,bool deferred=false,const Span* sampled=nullptr){
        using Stored=std::decay_t<Body>;static_assert(std::is_trivially_destructible_v<Stored>&&alignof(Stored)<=16);
        auto& arena=body_arenas_[arena_];if(batch_.empty())arena.clear();
        const auto* stored=new(arena.allocate(sizeof(Stored),alignof(Stored))) Stored(std::forward<Body>(body));
        batch(first,last,left,right,work,{first,last,[](const void* item,int begin,int end,RasterCounters& counts){(*static_cast<const Stored*>(item))(begin,end,counts);},stored},deferred,sampled);
    }
    template<class Body>void raster_rows(int first,int last,int left,int right,Body&& body,std::uint64_t work=0,const Span* sampled=nullptr){
        if(!work&&right>left&&last>first)work=std::uint64_t(right-left)*(last-first);
        if(batchable(first,last,left,right,sampled)){queue(first,last,left,right,work,std::forward<Body>(body),false,sampled);return;}
        flush_raster();command_block_size_=0;
        RasterCounters counts{};body(first,last,counts);
        fragment_inputs+=counts.inputs;colored_inputs+=counts.colored_inputs;pixels+=counts.pixels;colored_pixels+=counts.colored_pixels;
    }
    const std::uint8_t* read_pointer(unsigned address,unsigned size) const {
        const auto physical=psprecomp::GuestMemory::canonical(address);
        auto pointer=[&](const auto& view)->const std::uint8_t*{const auto offset=physical-view.address;return view.bytes&&view.size>=size&&offset<=view.size-size?view.bytes+offset:nullptr;};
        if(const auto* p=pointer(texture_memory_))return p;if(const auto* p=pointer(color_memory_))return p;return pointer(depth_memory_);
    }
    std::uint8_t* write_pointer(unsigned address,unsigned size) {
        const auto physical=psprecomp::GuestMemory::canonical(address);
        auto pointer=[&](auto& view)->std::uint8_t*{const auto offset=physical-view.address;return view.bytes&&view.size>=size&&offset<=view.size-size?view.bytes+offset:nullptr;};
        if(auto* p=pointer(color_memory_))return p;return pointer(depth_memory_);
    }
    std::uint8_t read8(unsigned address) const {if(const auto* p=read_pointer(address,1))return *p;return reads_.load8(address);}
    // Keep device_load16's narrow type: widening makes signed vertex ternaries unsigned.
    std::uint16_t read16(unsigned address) const {
        if(const auto* p=read_pointer(address,2))return unsigned(p[0])|(unsigned(p[1])<<8);
        return reads_.load16(address);
    }
    unsigned read32(unsigned address) const {
        if(const auto* p=read_pointer(address,4))return unsigned(p[0])|(unsigned(p[1])<<8)|(unsigned(p[2])<<16)|(unsigned(p[3])<<24);
        return reads_.load32(address);
    }
    void write16(unsigned address,unsigned value) {
        const std::array<std::uint8_t,2> bytes{std::uint8_t(value),std::uint8_t(value>>8)};if(auto* p=write_pointer(address,2)){std::memcpy(p,bytes.data(),2);return;}kernel_.memory.device_store16(address,static_cast<std::uint16_t>(value));
    }
    void write32(unsigned address,unsigned value) {
        const std::array<std::uint8_t,4> bytes{std::uint8_t(value),std::uint8_t(value>>8),std::uint8_t(value>>16),std::uint8_t(value>>24)};if(auto* p=write_pointer(address,4)){std::memcpy(p,bytes.data(),4);return;}kernel_.memory.device_store32(address,value);
    }
    unsigned framebuffer(unsigned pointer,unsigned width) const;
    unsigned depthbuffer(unsigned pointer,unsigned width,unsigned format) const;
    void enqueue(bool head);
    void primitive(unsigned value);
    void rectangles(unsigned count);
    void geometry(unsigned type,unsigned count,const Vertex* mesh=nullptr);
    void bezier(unsigned value);
    void spline(unsigned value);
    // Control points of a patch, read in order or through the index buffer.
    std::vector<Vertex> patch_controls(unsigned count);
    // Tessellates a grid of evaluated patch points (row-major, columns x rows) into triangle strips.
    void patch_mesh(const std::vector<Vertex>& grid,unsigned columns,unsigned rows);
    // 0 unlit, else +1 or -1 by patch facing (register 0x38): the sign of generated patch normals.
    int patch_normals() const {return (registers_[0x17]&1)&&!(registers_[0x12]&(1u<<23))?((registers_[0x38]&1)?-1:1):0;}
    void check_patch(const char* kind);
    void draw_line(const RasterLine& line,const FragmentState& fragments,const TextureState& textures,int min_x,int min_y,int max_x,int max_y,RasterCounters& counts);
    // Lighting vectors that depend only on registers and matrices, normalized at their first use in a draw (where
    // they may throw) and reused for its later vertices.
    struct LightCache {std::array<float,3> view{};std::array<std::array<float,3>,4> direction{},halfway{},spot{};unsigned ready{};};
    std::pair<unsigned,unsigned> light(const DrawContext& draw,const Vertex& vertex,LightCache& cache,Transformed* shade) const;
    // Snapshots of the registers for the current primitive, renewed by prepare_raster_memory().
    const FragmentState& fragment_state() const{return fragments_;}
    const TextureState& texture_state() const{return textures_;}
    FragmentState read_fragment_state() const;
    TextureState read_texture_state() const;
    void fragment(const FragmentState& state,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog=255);
    // fragment() for states marked fast, with the same tests, arithmetic, writes and counters.
    template<unsigned Format,bool Blend,bool DepthTest>void fragment_live(const FragmentState& state,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog);
    using Fragment=void(GeServices::*)(const FragmentState&,RasterCounters&,int,int,float,unsigned,unsigned);
    // The fragment function for a state: fragment_live's variant when it is fast, otherwise fragment().
    static Fragment fragment_function(const FragmentState& state);
    bool hidden(const FragmentState& state,int x,int y,float z)const;
    template<unsigned Format>static Fragment fragment_variant(const FragmentState& state);
#if defined(_M_X64) || defined(__x86_64__)
    // The state most 3D pixels share: an 8888 target without alpha or color test, and no texture or one bilinear
    // level that modulates or replaces the color. Its loop keeps a pixel's channels in one register from the texels
    // to the framebuffer, with the general loop's arithmetic, order, writes and counters.
    struct SpanState {const FragmentState& fragments;const TextureState& textures;float near_z,far_z;unsigned flat,multiplier;bool through,gouraud,secondary,fogged;};
    // Draws rows [first,last) of a triangle; false, before any pixel, when its attributes need the general loop.
    using TriangleSpans=bool(*)(const SpanState&,const RasterTriangle&,int first,int last,RasterCounters&);
    // The loop for a draw, or null. A textured draw has settled on the bilinear filter of level 0.
    static TriangleSpans triangle_spans(const FragmentState& fragments,const TextureState& textures,bool textured);
    template<unsigned Texels,unsigned Blend>static bool spans(const SpanState&,const RasterTriangle&,int first,int last,RasterCounters&);
    template<unsigned Texels,unsigned Blend>static bool spans_avx2(const SpanState&,const RasterTriangle&,int first,int last,RasterCounters&);
    template<unsigned Texels>static TriangleSpans blended_spans(const FragmentState& fragments);
#endif
    unsigned texture(const TextureState& state,float u,float v,bool linear) const;
    PSP_NATIVE_FORCEINLINE unsigned texel(const TextureState& state,unsigned row,unsigned x) const;
    unsigned shade(const TextureState& state,unsigned color,float u,float v,bool linear) const;
    // Texture function of a sampled texel with the primitive color.
    PSP_NATIVE_FORCEINLINE unsigned combine(const TextureState& state,unsigned color,unsigned tex) const;
    // Chooses the filter and mip level(s) from `step`, the largest level-0 texel change per screen pixel, or in
    // slope mode from the pixel's clip-space `w` (1 in through mode).
    unsigned shade_lod(const TextureState& state,unsigned color,float u,float v,float step,float w) const;
    [[noreturn]] void unsupported(const std::string& reason) const;
    // unsupported() for live draws; a deferred draw reports its own register copies instead of the live state.
    [[noreturn]] void fail(const DrawContext& c,const std::string& reason) const;
    void transfer(unsigned value);
    const VertexLayout& vertex_layout();
    // raw, when given, holds this vertex's bytes inside a run the caller already range- and hazard-checked.
    // Without raw (live contexts only) the vertex is range- and hazard-checked and read through the device path.
    // carry_only stops after the uv and normal that the next vertex may carry.
    Vertex vertex(const DrawContext& c,Carry& carry,unsigned address,unsigned& stride,unsigned index=0,const std::uint8_t* raw=nullptr,bool carry_only=false);
};
}
