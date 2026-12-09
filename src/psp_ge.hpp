#pragma once
#include "psp_kernel.hpp"
#include "psp_ge_workers.hpp"
#include "psp_device_reads.hpp"
#include <array>
#include <deque>
#include <map>
#include <cstring>
#include "psp_pixels.hpp"
#include <type_traits>
#include <bit>

namespace pspnative {
// Exact inline forms of std::isfinite/std::floor for per-pixel paths (MSVC calls the CRT for both).
inline bool finite(float value){return (std::bit_cast<std::uint32_t>(value)&0x7f800000u)!=0x7f800000u;}
// Exact for finite |value| < 2^31; callers bound coordinates first.
inline int floor_int(float value){const int truncated=int(value);return truncated-int(float(truncated)>value);}
class GeServices {
public:
    explicit GeServices(Kernel& kernel,bool direct_memory=false,unsigned raster_threads=1);
    void pump();
    std::uint64_t commands{},clears{},draws{};
    std::uint64_t pixels{},colored_pixels{};
    std::uint64_t triangles{},culled_triangles{},fragment_inputs{},colored_inputs{};
    std::uint64_t parallel_jobs{},completed_lists{},pump_nanoseconds{},pumps{},stall_breaks{};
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
    };
    ReadView texture_memory_;
    WriteView color_memory_,depth_memory_;
    bool direct_memory_{};
    bool parallel_raster_{};
    unsigned raster_threads_{};
    std::unique_ptr<RasterWorkers> workers_;
    std::array<unsigned,512> decoded_palette_{};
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
    template<class Body>void raster_rows(int first,int last,int left,int right,Body&& body,std::uint64_t work=0){
        RasterCounters counts{};
        if(!work&&right>left&&last>first)work=std::uint64_t(right-left)*(last-first);
        if(parallel_enabled_&&parallel_raster_&&raster_threads_!=1&&right>left&&last-first>=8&&work>=16384&&independent_rows(first,last,left,right)){
            if(!workers_)workers_=std::make_unique<RasterWorkers>(raster_threads_);
            ++parallel_jobs;
            counts=workers_->run(first,last,&body,[](void* context,int begin,int end,RasterCounters& counters){(*static_cast<std::remove_reference_t<Body>*>(context))(begin,end,counters);});
        }else body(first,last,counts);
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
    std::pair<unsigned,unsigned> light(const Vertex& vertex) const;
    FragmentState fragment_state() const;
    TextureState texture_state() const;
    void fragment(const FragmentState& state,RasterCounters& counts,int x,int y,float z,unsigned color,unsigned fog=255);
    unsigned texture(const TextureState& state,float u,float v,bool linear) const;
    PSP_NATIVE_FORCEINLINE unsigned texel(const TextureState& state,unsigned row,unsigned x) const;
    unsigned shade(const TextureState& state,unsigned color,float u,float v,bool linear) const;
    [[noreturn]] void unsupported(const std::string& reason) const;
    void transfer(unsigned value);
    Vertex vertex(unsigned address,unsigned& stride,unsigned index=0);
};
}
