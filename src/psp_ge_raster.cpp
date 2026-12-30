#include "psp_ge.hpp"
#include "psp_pixels.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <bit>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <iostream>
#include <utility>
#include <vector>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pspnative {
namespace {
// Bytes between texture rows for a buffer width in texels. Swizzled textures are read in 16-byte block columns: the GE
// drops the rest of a width and reads at least one column (the browser stores 2-texel wide gradients that way).
unsigned texture_row_bytes(unsigned stride,unsigned bits,bool swizzle){
    return swizzle?std::max(stride*bits/8&~15u,16u):(stride*bits+7)/8;
}
// Bytes from a texture level's base to the byte after its last texel, or 0 for a swizzled stride that is not a
// whole number of 16-byte block columns.
std::uint64_t texture_extent(unsigned width,unsigned height,unsigned row_bytes,unsigned bits,bool swizzle){
    const unsigned last_byte=(width*bits+7)/8-1,last_row=height-1;
    if(!swizzle)return std::uint64_t(last_row)*row_bytes+last_byte+1;
    if(row_bytes<16||(row_bytes&15))return 0;
    return std::uint64_t(last_row/8)*(row_bytes/16)*128+(last_byte/16)*128+(last_row&7)*16+(last_byte&15)+1;
}
// `width` bytes every `stride` bytes, `rows` times from `start`: the rows of a framebuffer or texture rectangle.
struct Strided {std::uintptr_t start{};std::size_t stride{},width{},rows{};};
// True when two such areas with one stride share no byte. In address space cut into rows of `stride` bytes, each
// area is a column range over consecutive rows (two ranges when its pieces cross a row boundary). Other strides,
// or pieces wider than a row, are not compared: the caller keeps the linear answer.
bool apart(const Strided& a,const Strided& b){
    if(a.stride!=b.stride||!a.stride||a.width>a.stride||b.width>b.stride)return false;
    const auto stride=a.stride;
    struct Rect {std::uintptr_t first,last;std::size_t left,right;};
    auto rects=[stride](const Strided& area,std::array<Rect,2>& out){
        const std::uintptr_t row=area.start/stride;const std::size_t column=area.start%stride;
        if(column+area.width<=stride){out[0]={row,row+area.rows,column,column+area.width};return 1;}
        out[0]={row,row+area.rows,column,stride};out[1]={row+1,row+1+area.rows,0,column+area.width-stride};return 2;
    };
    std::array<Rect,2> x,y;const int nx=rects(a,x),ny=rects(b,y);
    for(int i=0;i<nx;++i)for(int j=0;j<ny;++j)
        if(x[i].first<y[j].last&&y[j].first<x[i].last&&x[i].left<y[j].right&&y[j].left<x[i].right)return false;
    return true;
}
}
void GeServices::prepare_raster_memory() {
    if(!raster_state_changed_&&!(palette_dirty_bytes_&&uses_texture()&&(registers_[0xc3]&15)>=4))return;
    resolve_raster_memory();
    fragments_=read_fragment_state();textures_=read_texture_state();raster_state_changed_=false;draw_state_changed_=true;
}
const GeServices::DrawState& GeServices::draw_state() {
    auto& states=draw_states_[arena_];auto& used=draw_states_used_[arena_];
    if(batch_.empty())used=0;
    if(!used||draw_state_changed_){
        if(used==states.size())states.emplace_back();
        auto& state=states[used++];state.registers=registers_;state.fragments=fragments_;state.textures=textures_;draw_state_changed_=false;
    }
    return states[used-1];
}
void GeServices::resolve_raster_memory() {
    texture_memory_={};color_memory_={};depth_memory_={};decoded_palette_size_=0;parallel_raster_=false;
    if(!direct_memory_)return;
    auto& memory=kernel_.memory;
    const auto height=std::min(((registers_[0xd5]>>10)&1023)+1,((registers_[0x16]>>10)&1023)+1);
    const auto width=registers_[0x9d]&0x7ff,depth_width=registers_[0x9f]&0x7ff;
    auto writable=[&](unsigned address,std::uint64_t length){WriteView view{};if(length&&length<=UINT32_MAX){address=psprecomp::GuestMemory::canonical(address);if(auto* p=memory.raw_pointer(address|0x40000000u,static_cast<unsigned>(length)))view={p,address,static_cast<unsigned>(length)};}return view;};
    color_memory_=writable(framebuffer(registers_[0x9c],registers_[0x9d]),std::uint64_t(width)*height*((registers_[0xd2]&3)==3?4:2));
    const auto zbase=depthbuffer(registers_[0x9e],registers_[0x9f],registers_[0xd2]&3);
    const auto zsize=(std::uint64_t(height-1)*depth_width+width)*2;
    depth_memory_=writable(zbase,zsize);
    // A translated mirror permutes bytes within one 2 MiB image. Distinct rows
    // remain disjoint unless the view wraps. Workers still use checked device I/O.
    if(!depth_memory_.bytes && memory.vram_size()==0x200000 && zbase>=0x04000000 && zbase<0x04800000 &&
       zsize && (zbase&0x1fffff)+zsize<=0x200000)
        depth_memory_={nullptr,zbase,unsigned(zsize)};
    // Lanes may run beside the decoder, so draws whose pixels could stop at an unsupported operation stay serial.
    const auto stencil_ops=registers_[0xdd];
    const bool stoppable=((registers_[0x21]&1)&&((registers_[0xdf]>>8)&7)>5)||((registers_[0x24]&1)&&((stencil_ops&7)>5||((stencil_ops>>8)&7)>5||((stencil_ops>>16)&7)>5));
    const bool independent=!stoppable&&color_memory_.bytes&&(!uses_depth()||depth_memory_.size);
    parallel_raster_=independent;
    if(!uses_texture())return;
    parallel_raster_=false;
    const auto texture_width=1u<<(registers_[0xb8]&15),texture_height=1u<<((registers_[0xb8]>>8)&15),stride=registers_[0xa8]&0x7ff,format=registers_[0xc3]&15;
    if(texture_width>512||texture_height>512||!stride||format>7||(registers_[0xc2]&0xf80000)||(registers_[0xc9]&7)>4)return;
    const unsigned bits=format<=2?16:format==3?32:format==4?4:format==5?8:format==6?16:32;
    // One view spans every mip level, from the lowest base to the end of the highest level; texture_state points
    // each level into it. A level that does not fit a view leaves the texture to checked device loads.
    std::uint64_t first=UINT64_MAX,end=0;
    for(unsigned n=0;n<=((registers_[0xc2]>>16)&7);++n){
        const auto level_size=registers_[0xb8+n],level_stride=registers_[0xa8+n]&0x7ff;
        const unsigned width=1u<<(level_size&15),height=1u<<((level_size>>8)&15);
        if(width>512||height>512||!level_stride)return;
        const auto extent=texture_extent(width,height,(level_stride*bits+7)/8,bits,registers_[0xc2]&1);if(!extent)return;
        const std::uint64_t base=psprecomp::GuestMemory::canonical((registers_[0xa0+n]&0xfffff0)|((registers_[0xa8+n]&0xff0000)<<8));
        first=std::min(first,base);end=std::max(end,base+extent);
    }
    const auto address=static_cast<unsigned>(first);const auto length=end-first;
    if(length<=UINT32_MAX)if(const auto* p=std::as_const(memory).raw_pointer(address|0x40000000u,static_cast<unsigned>(length)))texture_memory_={p,address,static_cast<unsigned>(length)};
    parallel_raster_=independent&&texture_memory_.bytes;
    if(format<4)return;
    const auto palette_format=registers_[0xc5]&3;
    if(palette_dirty_bytes_||decoded_palette_format_!=palette_format){
        // Queued draws keep sampling the current version, so the new colors go into a copy.
        if(!batch_.empty()||!running_.empty()){const auto queued=decoded_palettes_.back();decoded_palettes_.push_back(queued);}
        auto& decoded=decoded_palettes_.back();
        // Entries beyond the reloaded prefix keep their bytes, so with an unchanged format their decoded colors stand.
        const unsigned bytes=palette_format==3?4:2,dirty=decoded_palette_format_!=palette_format?unsigned(palette_.size()):palette_dirty_bytes_;
        for(unsigned i=0;i<(dirty+bytes-1)/bytes;++i){unsigned color=0;for(unsigned j=0;j<bytes;++j)color|=unsigned(palette_[i*bytes+j])<<(8*j);decoded[i]=rgba_from_pixel(color,palette_format);}
        palette_dirty_bytes_=0;decoded_palette_format_=palette_format;
    }
    decoded_palette_size_=palette_format==3?256:512;
    if((((registers_[0xc5]>>8)&255)|(((registers_[0xc5]>>16)&31)<<4))>=decoded_palette_size_)parallel_raster_=false;
}
GeServices::Span GeServices::depth_span(int first,int last,int left,int right) const {
    const auto stride=registers_[0x9f]&0x7ff;
    const auto begin=(first*stride+left)*2,end=((last-1)*stride+right)*2;
    if(depth_memory_.bytes){
        const auto base=reinterpret_cast<std::uintptr_t>(depth_memory_.bytes);
        return {base+begin,base+end};
    }
    // Round out to the blocks preserved by both the bit rotation and XOR.
    // The highest toggled bit is width << 3, or bit 10 for width zero.
    const auto width=kernel_.memory.vram_translation_width();
    const auto mask=(width?width<<4:0x800u)-1;
    const auto base=reinterpret_cast<std::uintptr_t>(kernel_.memory.vram_bytes().data());
    const auto offset=depth_memory_.address&0x1fffff;
    return {base+((offset+begin)&~mask),base+((offset+end+mask)&~mask)};
}
std::optional<GeServices::Span> GeServices::texture_rows(float low,float high)const{
    // Mip levels sample other memory than level 0's rows: their draws keep the whole view.
    if(!texture_memory_.bytes||(registers_[0xc2]&0x70000)||!(low>=-1048576.0f&&high<=1048576.0f&&low<=high))return std::nullopt;
    const unsigned height=1u<<((registers_[0xb8]>>8)&15),bits=std::array<unsigned,8>{16,16,16,32,4,8,16,32}[registers_[0xc3]&7];
    const unsigned row_bytes=texture_row_bytes(registers_[0xa8]&0x7ff,bits,registers_[0xc2]&1);
    // Nearest sampling reads row floor(v), bilinear rows floor(v-0.5) and the next; one more row each way is margin.
    std::int64_t first=std::int64_t(std::floor(low))-2,last=std::int64_t(std::floor(high))+2;
    if(first<0||last>=std::int64_t(height)){
        if(!(registers_[0xc7]&0x100)){first=0;last=height-1;}  // wrapping reaches every row
        else{first=std::max<std::int64_t>(first,0);last=std::min<std::int64_t>(last,height-1);}
    }
    std::uint64_t begin=std::uint64_t(first)*row_bytes,end=std::uint64_t(last+1)*row_bytes;
    if(registers_[0xc2]&1){begin=std::uint64_t(first/8)*(row_bytes/16)*128;end=std::uint64_t(last/8+1)*(row_bytes/16)*128;}
    const auto base=reinterpret_cast<std::uintptr_t>(texture_memory_.bytes);
    return Span{base+std::min<std::uint64_t>(begin,texture_memory_.size),base+std::min<std::uint64_t>(end,texture_memory_.size)};
}
bool GeServices::independent_rows(int first,int last,int left,int right,const Span* sampled)const{
    const auto width=registers_[0x9d]&0x7ff,depth_width=registers_[0x9f]&0x7ff;
    if(first<0||left<0||last<=first||unsigned(right)>width)return false;
    auto rows=[&](const WriteView& view,unsigned stride,unsigned bytes){const auto base=reinterpret_cast<std::uintptr_t>(view.bytes);return Span{base+(std::size_t(first)*stride+left)*bytes,base+(std::size_t(last-1)*stride+right)*bytes};};
    const auto color=rows(color_memory_,width,(registers_[0xd2]&3)==3?4:2);
    Span depth{};
    if(uses_depth()){if(unsigned(right)>depth_width)return false;depth=depth_span(first,last,left,right);if(overlaps(color,depth))return false;}
    if(uses_texture()){
        const auto texture=texture_span(sampled);
        const bool color_hit=overlaps(texture,color),depth_hit=uses_depth()&&overlaps(texture,depth);
        if(color_hit||depth_hit){
            // Rows of a texture and a target may interleave without sharing a byte: a pass beside its source in the
            // same buffer rows. Texel coordinates wrap or clamp inside the texture's width, so every texel it reads
            // lies in the columns [0, width) of the texture rows it reaches.
            const unsigned format=registers_[0xc3]&7,stride=registers_[0xa8]&0x7ff;
            const unsigned bits=std::array<unsigned,8>{16,16,16,32,4,8,16,32}[format];
            if((registers_[0xc2]&0x70001)||(stride*bits)%8)return false;
            const std::size_t row_bytes=stride*bits/8,texture_bytes=((std::size_t(1)<<(registers_[0xb8]&15))*bits+7)/8;
            const Strided read{texture.first,row_bytes,texture_bytes,(texture.last-texture.first+row_bytes-1)/row_bytes};
            const std::size_t bytes=(registers_[0xd2]&3)==3?4:2;
            const auto color_base=reinterpret_cast<std::uintptr_t>(color_memory_.bytes);
            if(color_hit&&!apart(read,{color_base+(std::size_t(first)*width+left)*bytes,std::size_t(width)*bytes,std::size_t(right-left)*bytes,std::size_t(last-first)}))return false;
            const auto depth_base=reinterpret_cast<std::uintptr_t>(depth_memory_.bytes);
            if(depth_hit&&!(depth_memory_.bytes&&apart(read,{depth_base+(std::size_t(first)*depth_width+left)*2,std::size_t(depth_width)*2,std::size_t(right-left)*2,std::size_t(last-first)})))return false;
        }
    }
    return true;
}
void GeServices::batch(int first,int last,int left,int right,std::uint64_t work,RasterJob job,bool deferred,const Span* sampled){
    const unsigned width=registers_[0x9d]&0x7ff,depth_width=registers_[0x9f]&0x7ff,bytes=(registers_[0xd2]&3)==3?4:2;
    const bool depth=uses_depth();
    auto rows=[&](const WriteView& view,unsigned stride,unsigned size){const auto base=reinterpret_cast<std::uintptr_t>(view.bytes);return Span{base+(std::size_t(first)*stride+left)*size,base+(std::size_t(last-1)*stride+right)*size};};
    const Span color=rows(color_memory_,width,bytes),depth_rows=depth?depth_span(first,last,left,right):Span{};
    const Span texture=uses_texture()?texture_span(sampled):Span{};
    drop_command_block(color.first,color.last);drop_command_block(depth_rows.first,depth_rows.last);
    // Equal layouts map a row to the same bytes in every job, so the lane owning a row makes all its writes in order.
    const std::array<std::uintptr_t,5> layout{reinterpret_cast<std::uintptr_t>(color_memory_.bytes),width,bytes,depth?depth_memory_.address:0,depth?depth_width:0};
    // Rows of different jobs may also meet through color/depth aliasing or a texture another job writes or reads.
    if(!batch_.empty()&&(!std::equal(layout.begin(),layout.begin()+3,batch_layout_.begin())||(depth&&batch_layout_[3]&&(batch_layout_[3]!=layout[3]||batch_layout_[4]!=layout[4]))
        ||overlaps(texture,batch_color_)||overlaps(texture,batch_depth_)||overlaps(color,batch_textures_)||overlaps(depth_rows,batch_textures_)
        ||overlaps(color,batch_depth_)||overlaps(depth_rows,batch_color_)))flush_raster();
    auto hull=[](Span a,Span b){return a.first==a.last?b:b.first==b.last?a:Span{std::min(a.first,b.first),std::max(a.last,b.last)};};
    if(batch_.empty()){batch_layout_=layout;batch_color_=batch_depth_=batch_vertices_={};batch_textures_.clear();batch_first_=INT_MAX;batch_last_=INT_MIN;batch_work_=0;}
    else if(depth&&!batch_layout_[3]){batch_layout_[3]=layout[3];batch_layout_[4]=layout[4];}
    batch_color_=hull(batch_color_,color);batch_depth_=hull(batch_depth_,depth_rows);batch_textures_.add(texture);
    if(deferred)batch_vertices_=hull(batch_vertices_,deferred_vertices_);
    if(deferred)deferred_[arena_][deferred_used_[arena_]++].job=batch_.size();
    else {batch_first_=std::min(batch_first_,first);batch_last_=std::max(batch_last_,last);batch_work_+=work;}
    batch_.push_back(job);
#ifdef PSP_NATIVE_VULKAN
    // Keep triangle groups together until a real memory dependency or list boundary.
    if(compute_&&deferred&&batch_.size()<=2048)return;
#endif
    // Free lanes take the batch while this thread decodes the next draws.
    if(!running_.empty()&&workers_->idle())land_running();
    // shortcut: a fixed count of deferred draws starts a batch; tune it against lane wake-up cost per machine.
    if(running_.empty()&&((std::int64_t(batch_last_)-batch_first_>=8&&batch_work_>=4096)||deferred_used_[arena_]-deferred_pending_[arena_]>=32))start_raster();
}
void GeServices::run_jobs(void* jobs,int begin,int end,RasterCounters& counts){
    // Lanes claim row chunks of a whole batch; within each row, jobs keep primitive order.
    for(auto& job:*static_cast<std::vector<RasterJob>*>(jobs)){const int first=std::max(begin,job.first),last=std::min(end,job.last);if(first<last)job.call(job.body,first,last,counts);}
}
RasterWorkers::Prelude GeServices::geometry_prelude(unsigned arena,std::vector<RasterJob>* jobs){
    geometry_arena_=arena;geometry_first_=deferred_pending_[arena];geometry_count_=deferred_used_[arena]-geometry_first_;geometry_batch_=jobs;
    return {int(geometry_count_),this,geometry_jobs,geometry_rows};
}
void GeServices::start_raster(){
    if(!workers_)workers_=std::make_unique<RasterWorkers>(raster_threads_);
    running_.swap(batch_);running_color_=batch_color_;running_depth_=batch_depth_;std::swap(running_textures_,batch_textures_);running_vertices_=batch_vertices_;batch_color_=batch_depth_=batch_vertices_={};batch_textures_.clear();
    running_arena_=arena_;++parallel_jobs;arena_^=1;draw_states_used_[arena_]=0;  // the next batch may open with a sprite, which takes no draw state
    // The lanes transform the batch's deferred draws, then rasterize its rows, while this thread decodes on.
    workers_->start(batch_first_,batch_last_,&running_,run_jobs,geometry_prelude(running_arena_,&running_));
}
void GeServices::land_running(){
    if(running_.empty())return;
    RasterCounters counts;
    try{counts=workers_->finish();}catch(...){running_.clear();batch_.clear();deferred_pending_=deferred_used_;throw;}  // a throwing job leaves no stale batch
    finish_geometry(running_arena_);
    running_.clear();running_color_=running_depth_=running_vertices_={};running_textures_.clear();
    fragment_inputs+=counts.inputs;colored_inputs+=counts.colored_inputs;pixels+=counts.pixels;colored_pixels+=counts.colored_pixels;parallel_pixels+=counts.pixels;
}
void GeServices::pace_raster(){
#ifdef PSP_NATIVE_VULKAN
    if(compute_){flush_raster();return;}  // compute batches keep their own grouping
#endif
    // Lanes still holding the previous group keep it: this thread decodes on rather than waiting for their last chunks,
    // and the queued draws start once a later draw or pace point finds the lanes done.
    if(!running_.empty()&&!workers_->idle())return;
    land_running();
    if(!batch_.empty())start_raster();
}
void GeServices::flush_raster(){
    land_running();
    if(!batch_.empty()){
        auto jobs=std::move(batch_);batch_.clear();  // a throwing job leaves no stale batch
        RasterCounters counts{};
        try{
            const auto pending=deferred_used_[arena_]-deferred_pending_[arena_];
#ifdef PSP_NATIVE_VULKAN
            if(compute_&&pending==jobs.size()&&pending>=4){
                if(!workers_)workers_=std::make_unique<RasterWorkers>(raster_threads_);
                auto prelude=geometry_prelude(arena_,nullptr);
                prelude.rows=nullptr;
                workers_->run(0,0,&jobs,run_jobs,prelude);
                const auto rows=finish_geometry(arena_);
                if(rows.y0<rows.y1){
                    ++parallel_jobs;
                    if(rows.work<16384||!compute_batch(jobs,counts))
                        counts=workers_->run(rows.y0,rows.y1,&jobs,run_jobs);
                    parallel_pixels+=counts.pixels;
                }
            }else
#endif
            if(pending>=4){
                if(!workers_)workers_=std::make_unique<RasterWorkers>(raster_threads_);
                ++parallel_jobs;counts=workers_->run(batch_first_,batch_last_,&jobs,run_jobs,geometry_prelude(arena_,&jobs));parallel_pixels+=counts.pixels;
                finish_geometry(arena_);
            }else{
                if(pending){RasterCounters unused;geometry_prelude(arena_,&jobs);geometry_jobs(this,0,int(pending),unused);narrow_deferred_rows();const auto rows=finish_geometry(arena_);
                    batch_first_=std::min(batch_first_,rows.y0);batch_last_=std::max(batch_last_,rows.y1);batch_work_+=rows.work;}
                if(std::int64_t(batch_last_)-batch_first_>=8&&batch_work_>=4096){
                    if(!workers_)workers_=std::make_unique<RasterWorkers>(raster_threads_);
                    ++parallel_jobs;counts=workers_->run(batch_first_,batch_last_,&jobs,run_jobs);parallel_pixels+=counts.pixels;
                }else if(batch_first_<batch_last_)run_jobs(&jobs,batch_first_,batch_last_,counts);
            }
        }catch(...){deferred_pending_=deferred_used_;throw;}
        fragment_inputs+=counts.inputs;colored_inputs+=counts.colored_inputs;pixels+=counts.pixels;colored_pixels+=counts.colored_pixels;
        jobs.clear();batch_=std::move(jobs);  // keeps capacity for the next batch
    }
    while(decoded_palettes_.size()>1)decoded_palettes_.pop_front();
}
GeServices::TextureState GeServices::read_texture_state() const {
    TextureState s;
    const auto size=registers_[0xb8],stride=registers_[0xa8]&0x7ff;
    s.width=1u<<(size&15);s.height=1u<<((size>>8)&15);s.format=registers_[0xc3]&15;
    // Checked lazily per texel, so primitives without textured pixels keep their previous behavior.
    s.invalid=s.width>512||s.height>512||!stride||s.format>7||(registers_[0xc2]&0xf80000);
    s.base=(registers_[0xa0]&0xfffff0)|((registers_[0xa8]&0xff0000)<<8);
    s.bits=s.format<=2?16:s.format==3?32:s.format==4?4:s.format==5?8:s.format==6?16:32;s.row_bytes=texture_row_bytes(stride,s.bits,registers_[0xc2]&1);
    s.max_level=(registers_[0xc2]>>16)&7;s.level_mode=registers_[0xc8]&3;s.bias=float(std::int8_t(registers_[0xc8]>>16))/16;
    s.min_filter=registers_[0xc6]&7;s.mag_filter=(registers_[0xc6]>>8)&7;s.lod=s.max_level||(registers_[0xc8]&0xff0003);
    s.clut_per_level=s.format>=4&&(registers_[0xc2]&0x100);s.slope=std::bit_cast<float>(registers_[0xd0]<<8);
    s.levels[0]={s.base,s.width,s.height,s.row_bytes};
    for(unsigned n=1;n<=s.max_level;++n){
        const auto level_size=registers_[0xb8+n],level_stride=registers_[0xa8+n]&0x7ff;
        auto& l=s.levels[n];l.base=(registers_[0xa0+n]&0xfffff0)|((registers_[0xa8+n]&0xff0000)<<8);
        l.width=1u<<(level_size&15);l.height=1u<<((level_size>>8)&15);l.row_bytes=texture_row_bytes(level_stride,s.bits,registers_[0xc2]&1);
        if(l.width>512||l.height>512||!level_stride)s.invalid=true;
    }
    s.swizzle=registers_[0xc2]&1;s.clamp_u=registers_[0xc7]&1;s.clamp_v=registers_[0xc7]&0x100;
    s.mode=registers_[0xc5];s.palette_format=s.mode&3;s.palette_bytes=s.palette_format==3?4:2;
    s.function=registers_[0xc9]&7;s.rgba=registers_[0xc9]&0x100;s.scale=(registers_[0xc9]&0x10000)?2:1;s.environment=registers_[0xca];
    // prepare_raster_memory sizes the view to the last texel of this exact layout.
    if(!s.invalid&&texture_memory_.bytes){
        // The view was sized for these registers' levels; a base outside it (another layout) reads checked.
        for(unsigned n=0;n<=s.max_level;++n){
            auto& l=s.levels[n];const auto offset=std::uint64_t(psprecomp::GuestMemory::canonical(l.base))-texture_memory_.address;
            const auto extent=texture_extent(l.width,l.height,l.row_bytes,s.bits,s.swizzle);
            if(extent&&offset<=texture_memory_.size&&extent<=texture_memory_.size-offset)l.direct=texture_memory_.bytes+offset;
        }
        s.direct=s.levels[0].direct;
    }
    s.palette_size=decoded_palette_size_;s.palette=decoded_palettes_.back().data();
    return s;
}
static_assert(std::endian::native==std::endian::little,"Direct texel loads assume little-endian host memory");
// `row` is the byte offset of a wrapped texel row; texel offsets split into row and column terms, also when swizzled.
PSP_NATIVE_FORCEINLINE unsigned GeServices::texel(const TextureState& s,unsigned row,unsigned x) const {
    const unsigned bits=s.bits,byte_x=x*bits/8,offset=row+(s.swizzle?(byte_x/16)*128+(byte_x&15):byte_x);
    unsigned value;
    if(const auto* p=s.direct?s.direct+offset:nullptr) {
        if(bits==32){std::uint32_t word;std::memcpy(&word,p,4);value=word;}
        else if(bits==16){std::uint16_t half;std::memcpy(&half,p,2);value=half;}
        else value=p[0];
    }
    else{const auto address=s.base+offset;value=bits==32?read32(address):bits==16?read16(address):read8(address);}
    if(s.format<4)return rgba_from_pixel(value,s.format);
    if(bits==4)value=(value>>((x&1)*4))&15;
    const auto mode=s.mode;
    const unsigned index=((value>>((mode>>2)&31))&((mode>>8)&255))|(((mode>>16)&31)<<4);
    const unsigned palette_offset=index*s.palette_bytes,bytes=s.palette_bytes;
    if(palette_offset+bytes>palette_.size())unsupported("GE CLUT index exceeds loaded palette storage");
    if(index<s.palette_size)return s.palette[index];
    unsigned color=0;for(unsigned i=0;i<bytes;++i)color|=unsigned(palette_[palette_offset+i])<<(8*i);
    return rgba_from_pixel(color,s.palette_format);
}
unsigned GeServices::texture(const TextureState& s,float u,float v,bool linear) const {
    if(s.invalid)unsupported("Unsupported GE texture dimensions/format/mips");
    u=bounded_texel(u,s.width,s.clamp_u);
    v=bounded_texel(v,s.height,s.clamp_v);
    if(s.swizzle&&(s.row_bytes<16||(s.row_bytes&15)))unsupported("Unsupported GE swizzled texture row layout");
    // Value clamps keep the coordinates in registers; std::clamp's references spilled them to the stack.
    auto wrap=[](int c,unsigned size,bool clamp){return clamp?unsigned(std::min(std::max(c,0),int(size)-1)):unsigned(c)&(size-1);};
    auto row=[&s](unsigned y){return s.swizzle?(y/8)*(s.row_bytes/16)*128+(y&7)*16:y*s.row_bytes;};
    if(!linear)return texel(s,row(wrap(floor_int(v),s.height,s.clamp_v)),wrap(floor_int(u),s.width,s.clamp_u));
    // GE bilinear interpolation uses four fractional bits, with texel centers at half coordinates.
    const auto split_u=bilinear_split(u),split_v=bilinear_split(v);
    const int x=split_u.first,y=split_v.first;const unsigned fx=split_u.second,fy=split_v.second;
    const unsigned x0=wrap(x,s.width,s.clamp_u),x1=wrap(x+1,s.width,s.clamp_u),r0=row(wrap(y,s.height,s.clamp_v)),r1=row(wrap(y+1,s.height,s.clamp_v));
    unsigned t0,t1,t2,t3;
    // Resolve layout once for the four samples. Only bypass CLUT bounds
    // checks when the entire index domain is already decoded.
    if(s.direct&&s.format==5&&(s.mode&0x1ffffc)==0xff00&&s.palette_size>=256){
        auto column=[&](unsigned i){return s.swizzle?(i/16)*128+(i&15):i;};
        const unsigned a=column(x0),b=column(x1);
        t0=s.palette[s.direct[r0+a]];t1=s.palette[s.direct[r0+b]];
        t2=s.palette[s.direct[r1+a]];t3=s.palette[s.direct[r1+b]];
    }else if(s.direct&&s.format==3){
        auto column=[&](unsigned i){return s.swizzle?(i/4)*128+(i&3)*4:i*4;};
        const unsigned a=column(x0),b=column(x1);
        std::memcpy(&t0,s.direct+r0+a,4);std::memcpy(&t1,s.direct+r0+b,4);
        std::memcpy(&t2,s.direct+r1+a,4);std::memcpy(&t3,s.direct+r1+b,4);
    }else if(s.direct&&s.format==4&&(s.mode&0x1ffffc)==0xff00&&s.palette_size>=256){
        // 4-bit indices: texel x is the low (even x) or high nibble of byte x/2, the decoded entry itself.
        auto column=[&](unsigned i){const unsigned b=i/2;return s.swizzle?(b/16)*128+(b&15):b;};
        auto entry=[&](unsigned r,unsigned i){return s.palette[(s.direct[r+column(i)]>>((i&1)*4))&15];};
        t0=entry(r0,x0);t1=entry(r0,x1);t2=entry(r1,x0);t3=entry(r1,x1);
    }else if(s.direct&&s.format==0){
        auto column=[&](unsigned i){const unsigned b=i*2;return s.swizzle?(b/16)*128+(b&15):b;};
        auto load=[&](unsigned r,unsigned i){const auto* p=s.direct+r+column(i);return rgba_from_565_bytes(p[0],p[1]);};
        t0=load(r0,x0);t1=load(r0,x1);t2=load(r1,x0);t3=load(r1,x1);
    }else if(s.direct&&s.format<3){
        auto column=[&](unsigned i){const unsigned b=i*2;return s.swizzle?(b/16)*128+(b&15):b;};
        auto load=[&](unsigned r,unsigned i){std::uint16_t half;std::memcpy(&half,s.direct+r+column(i),2);return rgba_from_pixel(half,s.format);};
        t0=load(r0,x0);t1=load(r0,x1);t2=load(r1,x0);t3=load(r1,x1);
    }else{
        t0=texel(s,r0,x0);t1=texel(s,r0,x1);t2=texel(s,r1,x0);t3=texel(s,r1,x1);
    }
    return bilinear_rgba(t0,t1,t2,t3,fx,fy);
}
unsigned GeServices::shade(const TextureState& s,unsigned color,float u,float v,bool linear) const {
    return combine(s,color,texture(s,u,v,linear));
}
unsigned GeServices::shade_lod(const TextureState& s,unsigned color,float u,float v,float step,float w) const {
    // sceGuTexLevelMode: mode 0 derives the level from the texel step, 1 uses the offset alone, 2 (slope, with
    // sceGuTexSlope) from the slope times the pixel's w. The level is the base-2 logarithm of that plus the
    // offset; a positive level minifies. Mode 3 is undefined.
    if(s.level_mode==3)unsupported("GE texture level mode 3 is undefined");
    const float detail=(s.level_mode==1?0.0f:std::log2(s.level_mode==2?s.slope*w:step))+s.bias;
    if(!(detail>0))return shade(s,color,u,v,s.mag_filter&1);
    const unsigned filter=s.min_filter;const bool linear=filter&1;
    // A minifying filter without mip selection (0/1) samples level 0.
    if(!(filter&4)||!s.max_level)return shade(s,color,u,v,linear);
    // Mip-linear filters (6/7) blend the two nearest levels in sixteenths; mip-nearest (4/5) takes the closer.
    unsigned level,fraction=0;
    if(detail>=float(s.max_level))level=s.max_level;
    else{level=unsigned(detail);fraction=unsigned((detail-float(level))*16);if(!(filter&2)){if(fraction>=8)++level;fraction=0;}}
    auto sample=[&](unsigned n){
        if(!n)return texture(s,u,v,linear);
        if(s.clut_per_level)unsupported("GE per-level CLUT selection requires implementation");
        const auto state=s.level(n);
        return texture(state,u*float(state.width)/float(s.width),v*float(state.height)/float(s.height),linear);
    };
    unsigned tex=sample(level);
    if(fraction){
        const auto next=sample(level+1);unsigned blended=0;
        for(unsigned shift=0;shift<32;shift+=8)blended|=((((tex>>shift)&255)*(16-fraction)+((next>>shift)&255)*fraction)/16)<<shift;
        tex=blended;
    }
    return combine(s,color,tex);
}
unsigned GeServices::combine(const TextureState& s,unsigned color,unsigned tex) const {
    const auto function=s.function;
    if(function>4)unsupported("Unsupported GE texture function");
    unsigned output=0;const bool rgba=s.rgba;
    if(function==3&&s.scale==1)return rgba?tex:(tex&0xffffff)|(color&0xff000000);
#if defined(_M_X64) || defined(__x86_64__)
    if(function==0){
        // (channel+1)*texel fits unsigned 16 bits. Double RGB before
        // truncation by shifting one bit less, leaving alpha unscaled.
        const auto zero=_mm_setzero_si128();
        const auto p=_mm_unpacklo_epi8(_mm_cvtsi32_si128(color),zero);
        const auto t=_mm_unpacklo_epi8(_mm_cvtsi32_si128(tex),zero);
        const auto product=_mm_mullo_epi16(_mm_add_epi16(p,_mm_set1_epi16(1)),t);
        const auto rgb=s.scale==2?_mm_srli_epi16(product,7):_mm_srli_epi16(product,8);
        const unsigned packed=_mm_cvtsi128_si32(_mm_packus_epi16(rgb,zero));
        const unsigned alpha=rgba?unsigned(_mm_extract_epi16(product,3))>>8:color>>24;
        return (packed&0xffffff)|(alpha<<24);
    }
#endif
    for(unsigned shift=0;shift<32;shift+=8) {
        const unsigned p=(color>>shift)&255,t=(tex>>shift)&255;
        unsigned component=p;
        if(shift==24) {
            if(rgba&&function!=1)component=function==3?t:((p+1)*t)>>8;
        } else {
            const unsigned scale=s.scale;
            if(function==0)component=((p+1)*t*scale)>>8;
            else if(function==1)component=rgba?((p*(255-(tex>>24))+t*(tex>>24)+255)*scale)>>8:t*scale;
            else if(function==2)component=((p*(255-t)+((s.environment>>shift)&255)*t+255)*scale)>>8;
            else if(function==3)component=t*scale;
            else component=(p+t)*scale;
        }
        output|=std::min(component,255u)<<shift;
    }
    return output;
}
void GeServices::rectangles(unsigned count) {
    const bool textured=registers_[0x1e]&1;
    const unsigned width=registers_[0x9d]&0x7ff,format=registers_[0xd2]&3;
    if(!width)throw psprecomp::Error("GE rectangle has no framebuffer stride");
    const auto base=framebuffer(registers_[0x9c],registers_[0x9d]);
    const auto fragments=fragment_state();const auto textures=texture_state();
    for(unsigned i=0;i<count;i+=2) {
        unsigned stride{};const auto context=live_context();const auto a=vertex(context,carry_,vertex_address_,stride),b=vertex(context,carry_,vertex_address_+stride,stride);vertex_address_+=2*stride;
        if(!pixels)flush_raster();
        if(!pixels)std::cout<<"GE first rectangle: color="<<psprecomp::hex32(b.color)<<" uv="<<a.u<<','<<a.v<<" -> "<<b.u<<','<<b.v<<" xy="<<a.x<<','<<a.y<<" -> "<<b.x<<','<<b.y<<'\n';
        if(a.x==b.x||a.y==b.y)continue;
        if(std::abs(a.x)>65536||std::abs(a.y)>65536||std::abs(b.x)>65536||std::abs(b.y)>65536)throw psprecomp::Error("GE rectangle position exceeds supported fixed-point range");
        const auto clip1=registers_[0xd4],clip2=registers_[0xd5],region1=registers_[0x15],region2=registers_[0x16];
        const int x0=std::max(std::max(0,int(std::ceil(std::min(a.x,b.x)-0.5f))),std::max(int(clip1&1023),int(region1&1023)));
        const int y0=std::max(std::max(0,int(std::ceil(std::min(a.y,b.y)-0.5f))),std::max(int((clip1>>10)&1023),int((region1>>10)&1023)));
        const int x1=std::min(std::min(int(width),int(std::ceil(std::max(a.x,b.x)-0.5f))),std::min(int((clip2&1023)+1),int((region2&1023)+1)));
        const int y1=std::min(std::min(1024,int(std::ceil(std::max(a.y,b.y)-0.5f))),std::min(int(((clip2>>10)&1023)+1),int(((region2>>10)&1023)+1)));
        const float step=std::max(std::abs((b.u-a.u)/(b.x-a.x)),std::abs((b.v-a.v)/(b.y-a.y)));
        // With a single level both mip samples are level zero; with mip levels, a level mode or a bias shade_lod chooses.
        auto filter=(registers_[0xc6]>>(step>1?0:8))&7;
        if(step>1&&(filter&4)&&!(registers_[0xc2]&0x70000))filter&=1;
        bool lod=textured&&textures.lod;
        if(textured&&((!lod&&filter>1)||(registers_[0xc6]&6)==2||((registers_[0xc6]>>8)&7)>1))throw psprecomp::Error("GE rectangle texture filter is undefined");
        if(lod&&magnifies(registers_[0xc8])){lod=false;filter=(registers_[0xc6]>>8)&7;}
        // u depends only on the column and v only on the row: evaluate each expression once, unchanged.
        // Batched sprites keep their columns here until the batch rasterizes; jobs index it through a captured pointer.
        static thread_local std::array<std::vector<float>,2> column_arenas;auto& column_arena=column_arenas[arena_];if(batch_.empty())column_arena.clear();
        const auto first_column=column_arena.size();if(textured&&x1>x0)column_arena.resize(first_column+(x1-x0));
        for(int x=x0;textured&&x<x1;++x)column_arena[first_column+(x-x0)]=a.u+(x+0.5f-a.x)*(b.u-a.u)/(b.x-a.x);
        raster_rows(y0,y1,x0,x1,[=,this,columns=&column_arena](int first,int last,RasterCounters& counts){
        const auto pixel=fragment_function(fragments);
        for(int y=first;y<last;++y) {
            const float v=textured?a.v+(y+0.5f-a.y)*(b.v-a.v)/(b.y-a.y):0;
            for(int x=x0;x<x1;++x) {
                unsigned color=b.color;
                if(lod)color=shade_lod(textures,color,(*columns)[first_column+(x-x0)],v,step,1.0f);  // through mode: w is 1
                else if(textured)color=shade(textures,color,(*columns)[first_column+(x-x0)],v,filter==1);
                (this->*pixel)(fragments,counts,x,y,b.z,color,255);
            }
        }
        // Bilinear sprites sample four texels per pixel; weight their area so mid-sized strips use the row workers.
        },x1>x0&&y1>y0?std::uint64_t(x1-x0)*(y1-y0)*(textured?filter==1?4:2:1):0);
    }
}
}
