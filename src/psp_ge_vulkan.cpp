#include "psp_ge.hpp"
#include <vulkan/vulkan.hpp>
#include <iostream>
#include <cstring>
#include <cstdlib>
#include <unordered_map>
#include <chrono>

namespace pspnative {
namespace {
using U=std::uint32_t;
constexpr U shader_code[]=
#include "ge_compute.inc"
;
struct Buffer {
    vk::UniqueDeviceMemory memory;
    vk::UniqueBuffer handle;
    vk::Device device;
    U* mapped{};
    void init(vk::PhysicalDevice gpu,vk::Device d,U bytes,bool local){
        device=d;
        handle=d.createBufferUnique({{},bytes,vk::BufferUsageFlagBits::eStorageBuffer|vk::BufferUsageFlagBits::eTransferSrc|vk::BufferUsageFlagBits::eTransferDst});
        auto req=d.getBufferMemoryRequirements(*handle);
        auto props=gpu.getMemoryProperties();
        auto flags=local?vk::MemoryPropertyFlags(vk::MemoryPropertyFlagBits::eDeviceLocal):
            vk::MemoryPropertyFlagBits::eHostVisible|vk::MemoryPropertyFlagBits::eHostCoherent|vk::MemoryPropertyFlagBits::eHostCached;
        for(U i=0;i<props.memoryTypeCount;++i){
            if(!(req.memoryTypeBits&(1u<<i))||(props.memoryTypes[i].propertyFlags&flags)!=flags)continue;
            memory=d.allocateMemoryUnique({req.size,i});break;
        }
        if(!memory)throw psprecomp::Error("Vulkan GE requires coherent host-cached and device-local storage");
        d.bindBufferMemory(*handle,*memory,0);
        if(!local)mapped=static_cast<U*>(d.mapMemory(*memory,0,bytes));
    }
    ~Buffer(){if(mapped)device.unmapMemory(*memory);}
};
struct VertexData {
    int x,y;
    float z,u,v,q,fog,pad;
    std::array<float,4> color;
    std::array<float,3> secondary;
    float tail;
};
static_assert(sizeof(VertexData)==16*sizeof(U));
}

struct GeServices::Compute {
    vk::UniqueInstance instance;
    vk::UniqueDevice device;
    vk::Queue queue;
    Buffer upload,download,input,output;
    vk::UniqueDescriptorSetLayout bindings;
    vk::UniquePipelineLayout layout;
    vk::UniqueDescriptorPool pool;
    vk::DescriptorSet descriptors;
    vk::UniquePipeline pipeline;
    vk::UniqueCommandPool commands;
    vk::CommandBuffer cmd;
    vk::UniqueFence fence;
    static constexpr U capacity=8*1024*1024, max_tiles=8192, tile_words=132;
    std::vector<std::vector<U>> bins;
    std::unordered_map<const void*,std::pair<U,U>> snapshots;
    bool verify=std::getenv("PSP_NATIVE_VK_VERIFY")!=nullptr;
    std::uint64_t batches{},triangles{},inputs{},rejected{};
    using Clock=std::chrono::steady_clock;
    bool timing=std::getenv("PSP_NATIVE_VK_TIMES")!=nullptr;
    Clock::time_point since=Clock::now();
    double pack_ms{},dispatch_ms{},write_ms{};
    // With timing: host recording, submission and fence wait, and GPU timestamps around upload, shader and download.
    double record_ms{},submit_ms{},wait_ms{},gpu_upload_ms{},gpu_shader_ms{},gpu_download_ms{};
    vk::UniqueQueryPool stamps;double tick_ns{};
    unsigned calls{},words_sent{},tiles_sent{};

    Compute(){
        vk::ApplicationInfo app("psp-native",1,"GE",1,VK_API_VERSION_1_2);
        instance=vk::createInstanceUnique({{},&app});
        vk::PhysicalDevice gpu;
        U q=0;
        for(auto g:instance->enumeratePhysicalDevices()){
            auto features=g.getFeatures();
            if(!features.shaderInt64||!features.shaderFloat64||g.getProperties().apiVersion<VK_API_VERSION_1_2)continue;
            auto families=g.getQueueFamilyProperties();
            for(U i=0;i<families.size();++i)if(families[i].queueFlags&vk::QueueFlagBits::eCompute){gpu=g;q=i;break;}
            if(gpu&&gpu.getProperties().deviceType==vk::PhysicalDeviceType::eDiscreteGpu)break;
        }
        if(!gpu)throw psprecomp::Error("Vulkan GE requires Vulkan 1.2 compute with shaderInt64 and shaderFloat64");
        float priority=1;
        vk::DeviceQueueCreateInfo qi({},q,1,&priority);
        vk::PhysicalDeviceFeatures features;
        features.shaderInt64=true;features.shaderFloat64=true;
        device=gpu.createDeviceUnique({{},1,&qi,0,nullptr,0,nullptr,&features});
        auto d=*device;queue=d.getQueue(q,0);
        upload.init(gpu,d,capacity*4,false);input.init(gpu,d,capacity*4,true);
        download.init(gpu,d,max_tiles*tile_words*4,false);output.init(gpu,d,max_tiles*tile_words*4,true);
        auto comp=vk::ShaderStageFlagBits::eCompute;
        auto storage=vk::DescriptorType::eStorageBuffer;
        vk::DescriptorSetLayoutBinding slots[]={{0,storage,1,comp},{1,storage,1,comp}};
        bindings=d.createDescriptorSetLayoutUnique({{},2,slots});
        layout=d.createPipelineLayoutUnique({{},1,&*bindings});
        vk::DescriptorPoolSize ps(storage,2);
        pool=d.createDescriptorPoolUnique({{},1,1,&ps});
        descriptors=d.allocateDescriptorSets({*pool,1,&*bindings})[0];
        vk::DescriptorBufferInfo in(*input.handle,0,VK_WHOLE_SIZE),out(*output.handle,0,VK_WHOLE_SIZE);
        vk::WriteDescriptorSet writes[]={{descriptors,0,0,1,storage,nullptr,&in},{descriptors,1,0,1,storage,nullptr,&out}};
        d.updateDescriptorSets(writes,{});
        auto shader=d.createShaderModuleUnique({{},sizeof(shader_code),shader_code});
        pipeline=d.createComputePipelineUnique(nullptr,{{},{{},comp,*shader,"main"},*layout}).value;
        commands=d.createCommandPoolUnique({vk::CommandPoolCreateFlagBits::eResetCommandBuffer,q});
        cmd=d.allocateCommandBuffers({*commands,vk::CommandBufferLevel::ePrimary,1})[0];
        fence=d.createFenceUnique({});
        if(timing){stamps=d.createQueryPoolUnique({{},vk::QueryType::eTimestamp,4});tick_ns=gpu.getProperties().limits.timestampPeriod;}
        std::cout<<"Vulkan GE: "<<gpu.getProperties().deviceName.data()<<" verify="<<verify<<'\n';
    }
    ~Compute(){
        std::cout<<"Vulkan GE: batches="<<batches<<" triangles="<<triangles<<" inputs="<<inputs<<" software_batches="<<rejected<<'\n';
    }
    void dispatch(U words,U tiles){
        using S=vk::PipelineStageFlagBits;
        using A=vk::AccessFlagBits;
        auto barrier=[&](S before,S after,A from,A to){
            vk::MemoryBarrier m(from,to);
            cmd.pipelineBarrier(before,after,{},m,{},{});
        };
        using Ms=std::chrono::duration<double,std::milli>;
        const auto t0=Clock::now();
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        if(timing){cmd.resetQueryPool(*stamps,0,4);cmd.writeTimestamp(S::eTopOfPipe,*stamps,0);}
        cmd.copyBuffer(*upload.handle,*input.handle,vk::BufferCopy{0,0,words*4});
        barrier(S::eTransfer,S::eComputeShader,A::eTransferWrite,A::eShaderRead);
        if(timing)cmd.writeTimestamp(S::eTransfer,*stamps,1);
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute,*pipeline);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,*layout,0,descriptors,{});
        cmd.dispatch(tiles,1,1);
        barrier(S::eComputeShader,S::eTransfer,A::eShaderWrite,A::eTransferRead);
        if(timing)cmd.writeTimestamp(S::eComputeShader,*stamps,2);
        cmd.copyBuffer(*output.handle,*download.handle,vk::BufferCopy{0,0,tiles*tile_words*4});
        barrier(S::eTransfer,S::eHost,A::eTransferWrite,A::eHostRead);
        if(timing)cmd.writeTimestamp(S::eTransfer,*stamps,3);
        cmd.end();
        device->resetFences(*fence);
        vk::SubmitInfo sub;sub.setCommandBuffers(cmd);
        const auto t1=Clock::now();
        queue.submit(sub,*fence);
        const auto t2=Clock::now();
        if(device->waitForFences(*fence,true,5000000000ULL)!=vk::Result::eSuccess){
            device->waitIdle();
            throw psprecomp::Error("Vulkan GE dispatch timed out");
        }
        if(timing){
            const auto t3=Clock::now();
            record_ms+=Ms(t1-t0).count();submit_ms+=Ms(t2-t1).count();wait_ms+=Ms(t3-t2).count();
            std::uint64_t ticks[4]{};
            if(device->getQueryPoolResults(*stamps,0,4,sizeof(ticks),ticks,8,vk::QueryResultFlagBits::e64)==vk::Result::eSuccess){
                gpu_upload_ms+=double(ticks[1]-ticks[0])*tick_ns/1e6;gpu_shader_ms+=double(ticks[2]-ticks[1])*tick_ns/1e6;gpu_download_ms+=double(ticks[3]-ticks[2])*tick_ns/1e6;
            }
        }
    }
};

void GeServices::init_compute(){compute_=std::make_shared<Compute>();}
std::uint64_t GeServices::vulkan_batches()const{return compute_?compute_->batches:0;}

// Snapshot only a batch already proven independent by the GE's alias checks.
// A tile never straddles two queues. All lanes see one ordered primitive list.
bool GeServices::compute_batch(std::vector<RasterJob>& jobs,RasterCounters& counts){
    auto& gpu=*compute_;
    auto stamp=[&]{return gpu.timing?Compute::Clock::now():Compute::Clock::time_point{};};
    const auto begin_pack=stamp();
    ++gpu.rejected;
    const auto& draws=deferred_[geometry_arena_];
    const U width=U(batch_layout_[1]),depth=U(batch_layout_[3]);
    if(!width||width%8||batch_layout_[2]!=4||(depth&&(batch_layout_[4]!=width||depth<0x04000000||depth>=0x04800000)))return false;
    U y0=1024,y1=0,total=0;
    for(auto i=geometry_first_;i<geometry_first_+geometry_count_;++i){
        const auto& draw=draws[i];
        if(draw.triangles.empty())continue;
        y0=std::min(y0,U(draw.bounds.y0)&~7u);
        y1=std::max(y1,(U(draw.bounds.y1)+7)&~7u);
        total+=U(draw.triangles.size());
    }
    if(!total||width*(y1-y0)>64*Compute::max_tiles)return false;
    auto& memory=kernel_.memory;
    const auto& first=draws[geometry_first_].state->registers;
    auto* color=memory.raw_pointer(framebuffer(first[0x9c],first[0x9d])|0x40000000u,width*y1*4);
    if(!color||reinterpret_cast<std::uintptr_t>(color)!=batch_layout_[0])return false;
    if(depth&&memory.vram_size()!=0x200000)return false;  // the shader addresses depth through the 2 MiB mirrors
    if(depth&&(depth&0x1fffff)+width*y1*2>0x200000)return false;
    const U area=width*(y1-y0);
    U* data=gpu.upload.mapped;
    data[0]=width;data[1]=y0;data[2]=8;data[3]=8+area;
    U used=8+area+area/2;
    auto& bins=gpu.bins;
    const U bin_count=area/64;
    if(bins.size()<bin_count)bins.resize(bin_count);
    for(U i=0;i<bin_count;++i)bins[i].clear();
    gpu.snapshots.clear();
    auto snapshot=[&](const void* p,U bytes)->U{
        auto& slot=gpu.snapshots[p];
        if(slot.second>=bytes)return slot.first;
        const U words=(bytes+3)/4;
        if(!bytes||words>Compute::capacity-used)return 0;
        std::memcpy(data+used,p,bytes);
        slot={used,bytes};used+=words;
        return slot.first;
    };
    U references=0;
    for(auto i=geometry_first_;i<geometry_first_+geometry_count_;++i){
        const auto& draw=draws[i];
        if(draw.triangles.empty())continue;
        const auto& r=draw.state->registers;
        const bool clear=r[0xd3]&1,through=r[0x12]&(1<<23),textured=!clear&&(r[0x1e]&1);
        const bool blend=!clear&&(r[0x21]&1),test=clear?(r[0xd3]&0x400):(r[0x23]&1);
        if(!clear&&((r[0x27]&1)||(r[0x28]&1)||(blend&&((r[0xdf]>>8)&7)>5)))return false;
        const auto& texture=draw.state->textures;
        U tex=0,clut=0;
        if(textured){
            if(!texture.direct||texture.invalid||texture.lod||texture.format>5||
                texture.function>4||((r[0xc6]^(r[0xc6]>>8))&1))return false;
            tex=snapshot(texture.direct,draw.texture_bytes);
            if(!tex)return false;
            if(texture.format>=4){
                if((texture.mode&0x1ffffc)!=0xff00||texture.palette_size<256)return false;
                clut=snapshot(texture.palette,texture.format==4?64:1024);
                if(!clut)return false;
            }
        }
        const U flags=U(through)|U(!clear&&(r[0x50]&1))*2|U(textured)*4|
            U(!through&&(r[0x17]&1)&&(r[0x5e]&1))*8|U(!through&&(r[0x1f]&1))*16|
            U(!clear&&(r[0x22]&1))*32|U(!clear&&(r[0x24]&1))*64|U(test)*128|
            U(clear||!(r[0xe7]&1))*256|U(blend)*512|(r[0xc6]&1)*1024;
        const U mask=clear?((r[0xd3]&0x100?0u:0xffffffu)|(r[0xd3]&0x200?0u:0xff000000u)):(r[0xe8]|0xff000000u);
        const U state[]={flags,tex,clut,texture.width,texture.height,texture.row_bytes,texture.format,
            U(texture.swizzle)|U(texture.clamp_u)*2|U(texture.clamp_v)*4,r[0xc9],r[0xd6]&65535,r[0xd7]&65535,
            r[0xcf],r[0xdb],r[0xdc],r[0xdd],clear?1u:r[0xde],r[0xdf],r[0xe0],r[0xe1],mask,r[0xe9],r[0xca]};
        if(used+std::size(state)+draw.triangles.size()*56>Compute::capacity)return false;
        const U state_at=used;
        std::memcpy(data+used,state,sizeof(state));used+=std::size(state);
        for(const auto& t:draw.triangles){
            const auto [x,y,right,bottom]=t.bounds;
            const U tri=used;
            data[tri]=state_at;data[tri+1]=x;data[tri+2]=y;data[tri+3]=right;data[tri+4]=bottom;
            used+=8;
            for(auto* v:{&t.a,&t.b,&t.c}){
                if(!finite(v->z))return false;
                VertexData vertex{int(v->x),int(v->y),v->z,v->u,v->v,v->q,v->fog,0,
                    (flags&2)?v->color:t.flat_color,(flags&2)?v->secondary:t.flat_secondary,0};
                std::memcpy(data+used,&vertex,sizeof(vertex));used+=16;
            }
            for(int row=y&~7;row<bottom;row+=8)for(int col=x&~7;col<right;col+=8){
                if(++references>1024*1024)return false;
                bins[((U(row)-y0)*width/8+col)/8].push_back(tri);
            }
        }
    }
    if(used+bin_count*4+references>Compute::capacity)return false;
    U tiles=0;
    data[4]=used;
    used+=bin_count*4;
    for(U i=0;i<bin_count;++i){
        const auto& bin=bins[i];if(bin.empty())continue;
        auto* header=data+data[4]+4*tiles++;
        header[0]=i*8%width;header[1]=y0+(i*8/width)*8;header[2]=used;header[3]=U(bin.size());
        std::memcpy(data+used,bin.data(),bin.size()*4);used+=U(bin.size());
    }
    if(!tiles)return false;
    std::memcpy(data+data[2],color+width*y0*4,area*4);
    auto* z=reinterpret_cast<std::uint8_t*>(data+data[3]);
    if(depth)memory.device_copy_out(depth+y0*width*2,{z,area*2});
    else std::memset(z,0,area*2);
    const auto begin_dispatch=stamp();
    gpu.dispatch(used,tiles);
    const auto begin_write=stamp();
    const U* results=gpu.download.mapped;
    // Projected UVs outside the shader's safe range need the scalar reduction.
    // No staged write has reached PSP memory yet.
    for(U i=0;i<tiles;++i){
        const auto* tile=results+i*Compute::tile_words;
        for(U n=0;n<64;++n)if(tile[5+n*2]&0x80000000)return false;
    }
    RasterCounters reference{};
    if(gpu.verify){
        reference=workers_->run(int(y0),int(y1),&jobs,run_jobs);
        if(depth)memory.device_copy_out(depth+y0*width*2,{z,area*2});
    }
    for(U i=0;i<tiles;++i){
        const U* tile=results+i*Compute::tile_words;
        counts.inputs+=tile[0];counts.colored_inputs+=tile[1];counts.pixels+=tile[2];counts.colored_pixels+=tile[3];
        const auto* header=data+data[4]+4*i;
        for(U row=0;row<8;++row){
            const U pixel=(header[1]+row)*width+header[0];
            std::uint16_t depths[8];U dirty=0;
            for(U x=0;x<8;++x){
                const auto* pair=tile+4+(row*8+x)*2;
                const U c=pair[0],flags=pair[1];
                auto* p=color+(pixel+x)*4;
                depths[x]=std::uint16_t(flags);
                if(gpu.verify){
                    U expected;std::memcpy(&expected,p,4);
                    std::uint16_t expected_z;std::memcpy(&expected_z,z+(pixel+x-y0*width)*2,2);
                    if(expected!=c||depths[x]!=expected_z)
                        throw psprecomp::Error("Vulkan GE mismatch at pixel "+std::to_string(pixel+x)+
                            " color="+psprecomp::hex32(c)+" expected="+psprecomp::hex32(expected)+
                            " z="+std::to_string(depths[x])+" expected="+std::to_string(expected_z));
                }else{
                    if(flags&65536)std::memcpy(p,&c,4);
                    if(flags&131072)dirty|=1u<<x;
                }
            }
            while(dirty){
                const U begin=std::countr_zero(dirty),len=std::countr_one(dirty>>begin);
                memory.device_copy_in(depth+(pixel+begin)*2,{reinterpret_cast<const std::uint8_t*>(depths+begin),len*2});
                dirty&=~(((1u<<len)-1)<<begin);
            }
        }
    }
    if(gpu.verify&&(reference.inputs!=counts.inputs||reference.colored_inputs!=counts.colored_inputs||
        reference.pixels!=counts.pixels||reference.colored_pixels!=counts.colored_pixels))
        throw psprecomp::Error("Vulkan GE fragment counters differ from software GE");
    --gpu.rejected;++gpu.batches;gpu.triangles+=total;gpu.inputs+=counts.inputs;
    if(gpu.timing){
        using Ms=std::chrono::duration<double,std::milli>;
        const auto done=stamp();
        gpu.pack_ms+=Ms(begin_dispatch-begin_pack).count();
        gpu.dispatch_ms+=Ms(begin_write-begin_dispatch).count();gpu.write_ms+=Ms(done-begin_write).count();
        ++gpu.calls;gpu.words_sent+=used;gpu.tiles_sent+=tiles;
        if(done-gpu.since>=std::chrono::seconds(1)){
            std::cout<<"Vulkan GE: calls="<<gpu.calls<<" pack="<<gpu.pack_ms<<" dispatch="<<gpu.dispatch_ms
                     <<" (record="<<gpu.record_ms<<" submit="<<gpu.submit_ms<<" wait="<<gpu.wait_ms<<"; gpu upload="<<gpu.gpu_upload_ms
                     <<" shader="<<gpu.gpu_shader_ms<<" download="<<gpu.gpu_download_ms<<")"
                     <<" write="<<gpu.write_ms<<" upload_MB="<<gpu.words_sent/250000.0<<" tiles="<<gpu.tiles_sent
                     <<" rejects="<<gpu.rejected<<'\n';
            gpu.pack_ms=gpu.dispatch_ms=gpu.write_ms=0;gpu.calls=gpu.words_sent=gpu.tiles_sent=0;gpu.since=done;
            gpu.record_ms=gpu.submit_ms=gpu.wait_ms=gpu.gpu_upload_ms=gpu.gpu_shader_ms=gpu.gpu_download_ms=0;
        }
    }
    return true;
}
}
