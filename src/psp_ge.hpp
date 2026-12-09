#pragma once
#include "psp_kernel.hpp"
#include "psp_ge_workers.hpp"
#include "psp_device_reads.hpp"
#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <cstring>
#include "psp_pixels.hpp"
#include <type_traits>
#include <bit>
#include <utility>

namespace pspnative {
// Exact inline forms of std::isfinite/std::floor for per-pixel paths (MSVC calls the CRT for both).
inline bool finite(float value){return (std::bit_cast<std::uint32_t>(value)&0x7f800000u)!=0x7f800000u;}
// Exact for finite |value| < 2^31; callers bound coordinates first.
inline int floor_int(float value){const int truncated=int(value);return truncated-int(float(truncated)>value);}
// Bilinear texel below coordinate-0.5 and its four fraction bits. Scaling by 16 is exact, so one floor gives both
// where s>=0 (s-texel is exact there too); below zero s-texel rounds like 1-|fraction| and keeps that subtraction.
PSP_NATIVE_FORCEINLINE std::pair<int,unsigned> bilinear_split(float coordinate){
    const float s=coordinate-0.5f;const int scaled=floor_int(s*16),texel=scaled>>4;
    return {texel,unsigned(s>=0?scaled&15:std::min(std::max(floor_int((s-texel)*16),0),15))};
}
// Skinned position and normal: each bone's weighted 3x4 matrix (12 floats, translation last) accumulates into both,
// truncating to 24 bits after every multiply and add in the GE's per-row order.
void skin(const float* bones,const float* weights,unsigned count,const std::array<float,3>& position,const std::array<float,3>& normal,
    std::array<float,3>& skinned_position,std::array<float,3>& skinned_normal);
class GeServices {
public:
    explicit GeServices(Kernel& kernel,bool direct_memory=false,unsigned raster_threads=1);
    void pump();
    std::uint64_t commands{},clears{},draws{};
    std::uint64_t pixels{},colored_pixels{};
    std::uint64_t triangles{},culled_triangles{},fragment_inputs{},colored_inputs{};
    std::uint64_t parallel_jobs{},parallel_pixels{},completed_lists{},pump_nanoseconds{},pumps{},stall_breaks{};
    bool parallel_enabled()const{return parallel_enabled_;}
    // A queued list has executable commands now (not paused or waiting at its stall address).
    bool busy()const{if(queue_.empty())return false;const auto& list=lists_.at(queue_.front());return !list.paused&&!(list.stall&&list.pc==list.stall);}
    void toggle_parallel(){parallel_enabled_=!parallel_enabled_;}
    unsigned raster_lanes() const {return workers_?workers_->lanes():1;}
private:
    struct List {unsigned pc{},stall{},callback{},status{1},finish{};bool finished{},paused{},started{};std::vector<std::pair<unsigned,unsigned>> stack;};
    struct Callback {unsigned signal{},signal_arg{},finish{},finish_arg{},gp{};};
    struct Pending {unsigned entry{},value{},argument{},gp{};};
    struct Vertex {float x{},y{},z{},u{},v{},nx{},ny{},nz{};unsigned color{};};
    // Attribute offsets of the vertex type in register 0x12, recomputed only when that register changes.
    struct VertexLayout {unsigned type{~0u},stride{},weight{},uv{},color{},normal{},position{};};
    VertexLayout vertex_layout_;
    Kernel& kernel_;
    DeviceReads reads_;
    bool parallel_enabled_{true};
    struct ReadView {const std::uint8_t* bytes{};unsigned address{},size{};};
    struct WriteView {std::uint8_t* bytes{};unsigned address{},size{};};
    // Register snapshots for one primitive; registers cannot change while it rasterizes.
    struct FragmentState {
        unsigned format{},width{},depth_width{},bytes{},color_base{},depth_base{};
        std::uint8_t* color{};std::uint8_t* depth{};  // live views covering every pixel of the primitive, or null
        bool color_test{},alpha_test{},stencil_test{},depth_test{},depth_write{},blend{},dither{},logic{};
        unsigned color_fn{},color_ref{},color_mask{},alpha_test_register{};
        unsigned stencil_bits{},stencil_shift{},stencil_max{},stencil_ref{},stencil_mask{},stencil_protected{},stencil_test_register{},stencil_ops{};
        unsigned depth_fn{},fog_color{},blend_register{},fixed_source{},fixed_destination{},logic_op{},write_mask{},rgb_bits{};
        std::array<int,16> dither_offsets{};
    };
    struct TextureState {
        bool invalid{},swizzle{},clamp_u{},clamp_v{},rgba{};
        unsigned base{},width{},height{},format{},bits{},row_bytes{},mode{},palette_format{},palette_bytes{},function{},scale{},environment{};
        const std::uint8_t* direct{};  // live view covering every texel, or null
        unsigned palette_size{};  // decoded CLUT entries when the primitive was set up
        const unsigned* palette{};  // the colors decoded for that setup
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
    float carried_u_{},carried_v_{};
    std::array<float,3> carried_normal_{};
    float zero_normal_sign_{1};
    unsigned relative(unsigned value) const;
    void prepare_raster_memory();
    bool independent_rows(int first,int last,int left,int right)const;
    // Row-independent draws rasterize together when the GE next touches overlapping memory or pump() returns.
    struct Span {std::uintptr_t first{},last{};};
    struct RasterJob {int first{},last{};std::function<void(int,int,RasterCounters&)> body;};
    std::vector<RasterJob> batch_;
    Span batch_color_,batch_depth_,batch_textures_;
    std::array<std::uintptr_t,5> batch_layout_{};
    int batch_first_{},batch_last_{};std::uint64_t batch_work_{};
    // A batch the lanes rasterize while this thread decodes the next draws. It lands before the GE reads memory it
    // writes and with every flush; its triangles and columns stay in the other of two arenas.
    std::vector<RasterJob> running_;Span running_color_,running_depth_;unsigned arena_{};
    static void run_jobs(void* jobs,int begin,int end,RasterCounters& counts);
    void start_raster();
    void land_running();
    static bool overlaps(Span a,Span b){return a.first<b.last&&b.first<a.last;}
    void batch(int first,int last,int left,int right,std::uint64_t work,std::function<void(int,int,RasterCounters&)> body);
    void flush_raster();
    // The GE's own reads see batched writes first; mirrors resolve to the same host bytes, unresolved ranges flush.
    void hazard(unsigned address,unsigned size){
        if(batch_.empty()&&running_.empty())return;
        const auto* p=std::as_const(kernel_.memory).raw_pointer(psprecomp::GuestMemory::canonical(address)|0x40000000u,size);
        const Span read{reinterpret_cast<std::uintptr_t>(p),reinterpret_cast<std::uintptr_t>(p)+size};
        if(!p||overlaps(read,batch_color_)||overlaps(read,batch_depth_))flush_raster();
        else if(overlaps(read,running_color_)||overlaps(read,running_depth_))land_running();
    }
    // Bodies own their state (captured by value); the batch may run them after this draw's locals are gone.
    template<class Body>void raster_rows(int first,int last,int left,int right,Body&& body,std::uint64_t work=0){
        if(!work&&right>left&&last>first)work=std::uint64_t(right-left)*(last-first);
        if(parallel_enabled_&&parallel_raster_&&raster_threads_!=1&&right>left&&last>first&&independent_rows(first,last,left,right)){batch(first,last,left,right,work,std::forward<Body>(body));return;}
        flush_raster();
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
    void enqueue(bool head);
    void primitive(unsigned value);
    void rectangles(unsigned count);
    void geometry(unsigned type,unsigned count);
    // Lighting vectors that depend only on registers and matrices, normalized at their first use in a draw (where
    // they may throw) and reused for its later vertices.
    struct LightCache {std::array<float,3> view{};std::array<std::array<float,3>,4> direction{},halfway{},spot{};unsigned ready{};};
    std::pair<unsigned,unsigned> light(const Vertex& vertex,LightCache& cache) const;
    FragmentState fragment_state() const;
    TextureState texture_state() const;
    void fragment(const FragmentState& state,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog=255);
    unsigned texture(const TextureState& state,float u,float v,bool linear) const;
    PSP_NATIVE_FORCEINLINE unsigned texel(const TextureState& state,unsigned row,unsigned x) const;
    unsigned shade(const TextureState& state,unsigned color,float u,float v,bool linear) const;
    [[noreturn]] void unsupported(const std::string& reason) const;
    void transfer(unsigned value);
    const VertexLayout& vertex_layout();
    // raw, when given, holds this vertex's bytes inside a run the caller already range- and hazard-checked.
    Vertex vertex(unsigned address,unsigned& stride,unsigned index=0,const std::uint8_t* raw=nullptr);
};
}
