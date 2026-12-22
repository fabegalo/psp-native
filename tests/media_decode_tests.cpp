#include "atrac_decoder.h"
#include "h264_decoder.hpp"
#include "media_formats.hpp"
#include "fixture_elf.hpp"
#include "h264_fixture.hpp"
#include "h264_headers.hpp"
#include "psp_media.hpp"
#include "psp_mpeg.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

void require(bool value,const char* reason) {if(!value)throw std::runtime_error(reason);}
std::vector<std::uint8_t> read(const std::filesystem::path& path) {
    const auto size=std::filesystem::file_size(path);require(size<=64*1024*1024,"Media fixture exceeds budget");
    std::vector<std::uint8_t> bytes(size);std::ifstream input(path,std::ios::binary);
    require(bool(input.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"Cannot read media fixture");return bytes;
}
unsigned be32(std::span<const std::uint8_t> bytes,unsigned at) {unsigned result=0;for(unsigned i=0;i<4;++i)result=(result<<8)|bytes[at+i];return result;}
void atrac_loops(const std::vector<std::uint8_t>& bytes,unsigned capacity,int loops=1){
    const auto format=pspnative::atrac_format(bytes);require(!format.loop||(format.loop->start==0&&format.loop->end+1==format.samples),"Loop probe requires original whole-track forward loop");
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,[](auto&,auto&){},"entry");
    pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::UtilityModules modules(kernel);pspnative::MediaServices media(kernel,modules);auto& memory=runtime.memory();
    auto call=[&](const char* lib,unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto arg:args)cpu.gpr[i++]=arg;runtime.invoke_import(lib,nid,cpu);require(!runtime.stopped(),"Original HLE loop probe stopped");return cpu.gpr[2];};
    require(call("sceUtility",0x2A2B3DE0,{0x300})==0&&call("sceUtility",0x2A2B3DE0,{0x302})==0,"Loop probe modules failed");
    const auto id=call("sceAtrac3plus",0x780F88D1,{format.codec?0x1000u:0x1001u});constexpr unsigned buffer=0x08910000,output=0x08e00000,info=0x08e10000;
    memory.copy_in(buffer,std::span(bytes).first(std::min<std::size_t>(capacity,bytes.size())));
    const auto auto_id=call("sceAtrac3plus",0x7A20E7AF,{buffer,capacity});
    require(auto_id==id+1,"ATRAC automatic ID allocation failed");
    if(!format.loop||format.loop->end+1==format.samples||capacity>=bytes.size()){
        memory.store32(info,1);memory.store32(info+4,1);
        require(call("sceAtrac3plus",0x83E85EA0,{auto_id,info,info+4})==0x80630022&&
                !memory.load32(info)&&!memory.load32(info+4),"Spurious ATRAC second buffer");
    }
    require(call("sceAtrac3plus",0x61EB33F5,{auto_id})==0,"ATRAC automatic ID release failed");
    require(call("sceAtrac3plus",0x0E2A73AB,{id,buffer,capacity})==0,"Original loop data setup failed");
    if(!format.loop){require(call("sceAtrac3plus",0x868120B5,{id,0})==0x80630021&&call("sceAtrac3plus",0x868120B5,{id,UINT32_MAX})==0x80630021,"Missing loop metadata accepted");return;}
    require(call("sceAtrac3plus",0x868120B5,{id,static_cast<unsigned>(loops)})==0,"Original loop setup failed");
    std::vector<std::uint8_t> first;unsigned pass=0,samples=0,previous_offset=0;bool rewound=false;
    for(unsigned step=0;step<20000&&pass<2;++step){
        require(call("sceAtrac3plus",0x5D268707,{id,info,info+4,info+8})==0,"Loop refill query failed");
        const auto pointer=memory.load32(info),writable=memory.load32(info+4),offset=memory.load32(info+8);
        require(offset<=bytes.size()&&writable<=bytes.size()-offset,"Loop refill range escaped source");
        if(offset<previous_offset)rewound=true;previous_offset=offset;
        if(writable){memory.copy_in(pointer,std::span(bytes).subspan(offset,writable));require(call("sceAtrac3plus",0x7DB31251,{id,writable})==0,"Loop refill failed");}
        require(call("sceAtrac3plus",0x36FAABFB,{id,info+24})==0,"ATRAC next sample query failed");
        const auto status=call("sceAtrac3plus",0x6A8C3CD5,{id,output,info+12,info+16,info+20});require(status==0,"Original loop decode failed");const auto count=memory.load32(info+12);require(count&&count<=2048&&count<=format.samples-samples,"Loop sample count invalid");
        require(count==memory.load32(info+24),"ATRAC next sample estimate differs from decoded count");
        std::vector<std::uint8_t> pcm(count*4);memory.copy_out(output,pcm);
        if(samples==0){if(!pass)first=pcm;else require(pcm==first,"Loop restart PCM differs from original start");}
        samples+=count;if(samples==format.samples){require(memory.load32(info+16)==(loops<0?0:pass),"Loop completion flag wrong");samples=0;++pass;}
    }
    require(pass==2&&(capacity>=bytes.size()||rewound),"Original loop or streaming seek did not complete");
    if(loops>=0)require(call("sceAtrac3plus",0x6A8C3CD5,{id,output,info+12,info+16,info+20})==0x80630024,"Finite loop failed to terminate");
    else{require(call("sceAtrac3plus",0xFAA4F89B,{id,info,info+4})==0&&memory.load32(info)==UINT32_MAX&&memory.load32(info+4)==1,"Infinite loop count was consumed");}
    std::cout<<"Original ATRAC HLE loop: two exact-length passes, "<<(capacity>=bytes.size()?"resident":"streamed/refilled")<<", matching restart PCM\n";
}
// libatrac3plus+0x32C/+0x2A04/+0x9B4: a halfway buffer holds the whole file but starts with only readSize of it
// loaded; AddStreamData appends the rest without a refill query and the stream is then all-loaded.
void atrac_halfway(std::vector<std::uint8_t> riff){
    // The ATRAC3 decoder needs the 14-byte fmt extension: version 1, 2048 samples per frame, no joint stereo, frame factor 1.
    const std::array<std::uint8_t,14> extension{1,0,0,8,0,0,0,0,0,0,1,0,0,0};
    riff.insert(riff.begin()+38,extension.begin(),extension.end());riff[16]=32;riff[36]=14;
    for(unsigned i=0;i<4;++i)riff[4+i]=static_cast<std::uint8_t>((riff.size()-8)>>(8*i));
    const auto format=pspnative::atrac_format(riff);const unsigned end=format.data_offset+format.data_bytes,first=format.data_offset+format.block_bytes;
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.register_function(0x08804000,[](auto&,auto&){},"entry");
    pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");pspnative::UtilityModules modules(kernel);pspnative::MediaServices media(kernel,modules);auto& memory=runtime.memory();
    auto call=[&](const char* lib,unsigned nid,std::initializer_list<unsigned> args){auto& cpu=runtime.cpu();cpu.pc=0x08804000;cpu.gpr[31]=0x08804010;unsigned i=4;for(auto arg:args)cpu.gpr[i++]=arg;runtime.invoke_import(lib,nid,cpu);require(!runtime.stopped(),"Halfway HLE stopped");return cpu.gpr[2];};
    require(call("sceUtility",0x2A2B3DE0,{0x300})==0&&call("sceUtility",0x2A2B3DE0,{0x302})==0,"Halfway modules failed");
    constexpr unsigned buffer=0x08910000,info=0x08e10000;
    memory.copy_in(buffer,std::span(riff).first(first));
    require(call("sceAtrac3plus",0x0FAE370E,{buffer,end,first})==0x80630013,"Halfway buffer smaller than its loaded part accepted");
    const auto id=call("sceAtrac3plus",0x0FAE370E,{buffer,first,end});require(id<6,"Halfway ATRAC setup failed");
    require(call("sceAtrac3plus",0x5D268707,{id,info,info+4,info+8})==0&&memory.load32(info)==buffer+first&&memory.load32(info+4)==end-first&&memory.load32(info+8)==first,"Halfway refill window wrong");
    require(call("sceAtrac3plus",0x9AE849A7,{id,info})==0&&memory.load32(info)==1,"Halfway remaining frames wrong");
    // libatrac3plus+0x170C: 192-byte ATRAC3 blocks are (192*352800/1000+511)>>10 = 66 kbit/s.
    require(call("sceAtrac3plus",0xA554A158,{id,info})==0&&memory.load32(info)==66,"ATRAC3 bitrate wrong");
    require(call("sceAtrac3plus",0x7DB31251,{id,end-first+1})==0x80630018,"Halfway buffer accepted data past the file");
    require(call("sceAtrac3plus",0x7DB31251,{id,end-first-format.block_bytes})==0&&call("sceAtrac3plus",0x7DB31251,{id,format.block_bytes})==0,"Halfway append without refill query failed");
    require(call("sceAtrac3plus",0x9AE849A7,{id,info})==0&&memory.load32(info)==UINT32_MAX,"Completed halfway buffer is not all-loaded");
    require(call("sceAtrac3plus",0x7DB31251,{id,1})==0x80630009,"All-loaded ATRAC accepted more data");
    memory.store32(info,1);require(call("sceAtrac3plus",0x2DD3E298,{id,0,info})==0&&memory.load32(info)==buffer&&!memory.load32(info+4)&&!memory.load32(info+12),"All-loaded reset needs no data");
    require(call("sceAtrac3plus",0x61EB33F5,{id})==0,"Halfway ATRAC release failed");
    // libatrac3plus+0x3308/+0x3540: seeking to sample 2048 (delayed 2186, frame 2) in a halfway buffer needs the file up
    // to the end of frame 2 appended; decoding restarts at frame 1.
    const auto seek=call("sceAtrac3plus",0x0FAE370E,{buffer,first,end});require(seek<6,"Halfway seek setup failed");
    require(call("sceAtrac3plus",0x2DD3E298,{seek,format.samples,info})==0x80630015,"Seek past the last sample accepted");
    require(call("sceAtrac3plus",0x2DD3E298,{seek,2048,info})==0,"Halfway seek query failed");
    const std::array<unsigned,8> expected{buffer+first,end-first,2*format.block_bytes,first,buffer,0,0,0};
    for(unsigned i=0;i<8;++i)require(memory.load32(info+4*i)==expected[i],"Halfway seek buffer information wrong");
    require(call("sceAtrac3plus",0x644E5607,{seek,2048,2*format.block_bytes-1,0})==0x80630016&&call("sceAtrac3plus",0x644E5607,{seek,2048,2*format.block_bytes,1})==0x80630017,"Seek accepted sizes outside the reported range");
    require(call("sceAtrac3plus",0x644E5607,{seek,2048,2*format.block_bytes,0})==0,"Halfway seek failed");
    require(call("sceAtrac3plus",0xE23E3A35,{seek,info})==0&&memory.load32(info)==2048&&call("sceAtrac3plus",0x9AE849A7,{seek,info})==0&&memory.load32(info)==2,"Halfway seek position or buffered frames wrong");
    require(call("sceAtrac3plus",0x61EB33F5,{seek})==0,"Halfway seek release failed");
}
namespace {
struct MovieProbe {
    pspnative::Kernel* kernel{};std::span<const std::uint8_t> source;unsigned offset{},end{},video{},audio{},callbacks{},wraps{},destination{},offered{},return_pc{},steps{};
    unsigned video_frames{},audio_frames{},start{};bool initialized{},returned{},colored{},nonzero{},restarted{};
};
MovieProbe* movie_probe;
constexpr unsigned movie_entry=0x08804000,movie_callback=0x08804010,movie_callback_resume=0x08804020;
constexpr unsigned movie_ring=0x08910000,movie_data=0x09200000,movie_context=0x08930000,movie_handle=0x08940000,movie_audio_es=0x08941000,movie_video_au=0x08942000,movie_audio_au=0x08942040,movie_info=0x08945000,movie_header=0x08950000,movie_picture=0x09000000,movie_pcm=0x09100000;
unsigned movie_call(unsigned nid,std::initializer_list<unsigned> args,const char* library="sceMpeg"){
    auto& kernel=*movie_probe->kernel;auto& cpu=kernel.machine.cpu();cpu.pc=movie_entry;cpu.gpr[31]=movie_entry;unsigned i=4;for(auto arg:args)cpu.gpr[i++]=arg;kernel.machine.invoke_import(library,nid,cpu);require(!kernel.machine.stopped(),"Original MPEG HLE probe stopped");return cpu.gpr[2];
}
void movie_fill(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu){
    auto& p=*movie_probe;require(cpu.gpr[28]==0x12345678&&cpu.gpr[6]==123,"MPEG callback GP/argument lost");p.destination=cpu.gpr[4];p.offered=cpu.gpr[5];p.return_pc=cpu.gpr[31];++p.callbacks;if(p.callbacks>1&&p.destination==movie_data)++p.wraps;
    cpu.gpr[16]=0xbad;cpu.gpr[31]=movie_callback_resume;p.kernel->delay(1);
}
void movie_filled(psprecomp::Runtime&,psprecomp::AllegrexContext& cpu){
    auto& p=*movie_probe;require(cpu.gpr[28]==0x12345678,"MPEG callback GP changed across blocking wait");const auto count=std::min(p.offered,(p.end-p.offset)/2048);p.kernel->memory.dcache_range(p.destination,count*2048,true,true);p.kernel->memory.device_copy_in(p.destination,p.source.subspan(p.offset,count*2048));p.offset+=count*2048;cpu.gpr[2]=count;cpu.pc=p.return_pc;
}
void movie_step(psprecomp::Runtime& runtime,psprecomp::AllegrexContext& cpu){
    auto& p=*movie_probe;auto& memory=runtime.memory();require(++p.steps<50000,"MPEG stream stalled");
    if(!p.initialized){
        p.initialized=true;require(movie_call(0x2A2B3DE0,{0x300},"sceUtility")==0&&movie_call(0x2A2B3DE0,{0x303},"sceUtility")==0,"MPEG probe modules failed");require(movie_call(0x682A619B,{})==0,"MPEG probe initialization failed");
        cpu.gpr[28]=0x12345678;require(movie_call(0x37295ED8,{movie_ring,128,movie_data,128*2152,movie_callback,123})==0,"MPEG ring construction failed");cpu.gpr[28]=0x08804100;
        require(movie_call(0xD8C5F121,{movie_handle,movie_context,65536,movie_ring,512,0,0})==0,"MPEG context failed");memory.copy_in(movie_header,p.source.first(2048));require(movie_call(0x21FF80E4,{movie_handle,movie_header,movie_info})==0,"MPEG stream offset failed");
        p.offset=p.start=memory.load32(movie_info);p.end=p.offset+be32(p.source,12);require(p.end<=p.source.size(),"MPEG fixture truncated");p.video=movie_call(0x42560F23,{movie_handle,0,0});p.audio=movie_call(0x42560F23,{movie_handle,1,0});
        const auto es=movie_call(0xA780CF7E,{movie_handle});require(es&&movie_call(0x167AFD9E,{movie_handle,es,movie_video_au})==0&&movie_call(0x167AFD9E,{movie_handle,movie_audio_es,movie_audio_au})==0,"MPEG ES initialization failed");memory.store32(movie_info,movie_picture);cpu.gpr[16]=0xdeadbeef;
    }
    if(p.returned){require(cpu.gpr[16]==0xdeadbeef&&cpu.gpr[28]==0x08804100,"MPEG callback failed to restore caller");p.returned=false;}
    bool consumed=false;
    auto result=movie_call(0xFE246728,{movie_handle,p.video,movie_video_au,movie_info+8});require(result==0||result==0x80618001,"MPEG video AU failed");
    if(!result){consumed=true;require(movie_call(0x0E3C2E9D,{movie_handle,movie_video_au,512,movie_info,movie_info+4})==0,"MPEG AVC decoding failed");if(memory.load32(movie_info+4)){++p.video_frames;for(unsigned y=0;y<272&&!p.colored;++y)for(unsigned x=0;x<480;++x)if(memory.device_load32(movie_picture+(y*512+x)*4)&0xffffff){p.colored=true;break;}}}
    result=movie_call(0xE1CE83A7,{movie_handle,p.audio,movie_audio_au,movie_info+8});require(result==0||result==0x80618001,"MPEG audio AU failed");
    if(!result){consumed=true;require(movie_call(0x800C44DF,{movie_handle,movie_audio_au,movie_pcm,p.audio_frames?0u:1u})==0,"MPEG ATRAC decoding failed");++p.audio_frames;for(unsigned i=0;i<2048&&!p.nonzero;++i)if(memory.device_load32(movie_pcm+i*4))p.nonzero=true;}
    if(p.video_frames>=32&&p.audio_frames>=32&&p.colored&&p.nonzero&&!p.restarted){
        // A skipped movie: the game stops decoding, unregisters both streams and registers the next movie on the
        // same context without flushing. The stopped movie's unread packets are dropped, so the whole ring is
        // free and the next stream decodes from its own first packet.
        require(movie_call(0x740FCCD1,{movie_handle,512,movie_info,movie_info+4})==0&&movie_call(0x591A4AA2,{movie_handle,p.video})==0&&movie_call(0x591A4AA2,{movie_handle,p.audio})==0,"MPEG stop failed");
        require(movie_call(0xB5F6DC87,{movie_ring})<128,"MPEG skip probe left no unread packets");
        p.video=movie_call(0x42560F23,{movie_handle,0,0});p.audio=movie_call(0x42560F23,{movie_handle,1,0});
        require(movie_call(0xB5F6DC87,{movie_ring})==128,"Stopped MPEG stream kept its unread packets");
        p.restarted=true;p.offset=p.start;p.video_frames=p.audio_frames=0;p.colored=p.nonzero=false;cpu.pc=movie_entry;return;
    }
    if(p.video_frames>=32&&p.audio_frames>=32&&p.colored&&p.nonzero){require(p.wraps&&p.callbacks>2,"MPEG probe did not wrap/refill");require(movie_call(0x740FCCD1,{movie_handle,512,movie_info,movie_info+4})==0&&movie_call(0x707B7629,{movie_handle})==0&&movie_call(0x606A4649,{movie_handle})==0&&movie_call(0x13407F13,{movie_ring})==0,"MPEG drain/cleanup failed");runtime.stop("original MPEG HLE probe completed");return;}
    const auto available=movie_call(0xB5F6DC87,{movie_ring});if(available&&p.offset<p.end){p.returned=true;movie_call(0xB240A59E,{movie_ring,127,available});return;}
    require(consumed,"MPEG exhausted packets before producing the required original output");cpu.pc=movie_entry;
}
void mpeg_playback(const std::vector<std::uint8_t>& bytes){
    psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());runtime.memory().enable_data_cache();runtime.register_function(movie_entry,&movie_step,"movie_probe");runtime.register_function(movie_callback,&movie_fill,"refill");runtime.register_function(movie_callback_resume,&movie_filled,"refill_resume");
    pspnative::Kernel kernel(runtime,image,0x08804000);pspnative::UtilityModules modules(kernel);pspnative::MediaServices media(kernel,modules);pspnative::MpegServices mpeg(kernel,modules);MovieProbe probe;probe.kernel=&kernel;probe.source=bytes;movie_probe=&probe;kernel.boot(movie_entry,"test");runtime.run(runtime.cpu().pc,1000000);require(runtime.stop_reason()=="original MPEG HLE probe completed","Original MPEG HLE probe did not complete");
    std::cout<<"Original MPEG HLE: "<<probe.video_frames<<" colored AVC frames, "<<probe.audio_frames<<" ATRAC frames with nonzero PCM, blocking native callbacks, ring wrap and a skipped-movie restart passed\n";movie_probe=nullptr;
}
}
// Every host decoder must return the owned pictures unchanged, in output order and with their own timestamps.
void avc_contract(const PcmStream& stream,unsigned waits) {
    struct Expected {unsigned order,left,right,cb,cr;std::int64_t stamp;};
    std::vector<Expected> expected;std::vector<pspnative::VideoFrame> frames;pspnative::H264Decoder decoder(480,272);
    std::int64_t stamp=100;unsigned frame=0,base=0;std::size_t submitted=0;
    auto submit=[&](PcmPicture kind,unsigned order) {
        const auto n=static_cast<unsigned>(submitted);const Expected picture{base+order,1+(n*37)%254,255-(n*11)%200,90+n,200-n,++stamp};
        const auto unit=pcm_picture(stream,kind,frame,order,picture.left,picture.right,picture.cb,picture.cr);
        if(kind==PcmPicture::idr) {
            const auto units=pspnative::h264_units(unit);require(units.size()==3&&units[0][0]==0x67&&units[1][0]==0x68&&units[2][0]==0x65,"H.264 units were split wrongly");
            const auto header=pspnative::h264_sequence(units[0]);
            require(header.width==stream.width&&header.height==stream.height&&header.order_type==stream.order_type&&header.reorder==waits&&
                    header.full_range==stream.full_range&&header.matrix==(stream.bt709?1u:2u)&&!header.cropped&&header.frames_only,"H.264 sequence header was read wrongly");
            const auto slice=pspnative::h264_slice(units[2],header);require(slice.idr&&slice.reference&&slice.order_lsb==(order&15),"H.264 slice header was read wrongly");
        }
        expected.push_back(picture);++submitted;
        for(auto& output:decoder.submit(unit,picture.stamp))frames.push_back(std::move(output));
#ifndef _WIN32
        // Media Foundation returns pictures when its worker has them; the other hosts wait only for the output order.
        if(waits<submitted)require(frames.size()>=submitted-waits,"H.264 picture came out late");
#endif
    };
    for(unsigned sequence=0;sequence<2;++sequence) {
        frame=0;submit(PcmPicture::idr,0);
        // More than sixteen positions, so the transmitted low bits wrap.
        for(unsigned group=1;group<=6;++group){++frame;submit(PcmPicture::reference,group*4);if(!stream.order_type){++frame;submit(PcmPicture::between,group*4-2);--frame;}}
        base+=1000;
    }
    for(auto& output:decoder.drain())frames.push_back(std::move(output));
    if(!stream.order_type)std::sort(expected.begin(),expected.end(),[](const auto& a,const auto& b){return a.order<b.order;});
    require(frames.size()==expected.size(),"H.264 decoder lost or repeated a picture");
    for(std::size_t i=0;i<frames.size();++i) {
        const auto& f=frames[i];const auto& e=expected[i];
        require(f.timestamp==e.stamp,"H.264 pictures left output order or lost their timestamps");
        require(f.width==stream.width&&f.height==stream.height&&f.matrix==(stream.bt709?1u:2u),"H.264 picture geometry or colour matrix is wrong");
        for(unsigned y=0;y<f.height;++y)for(unsigned x=0;x<f.width;++x)require(f.nv12[y*f.stride+x]==(x<16?e.left:e.right),"H.264 luma changed");
        for(unsigned y=0;y<f.height/2;++y)for(unsigned x=0;x<f.width;++x)require(f.nv12[std::size_t(f.stride)*f.height+y*f.stride+x]==(x&1?e.cr:e.cb),"H.264 chroma changed");
    }
}
// Decodes a whole original movie and prints what every host decoder must reproduce: the pictures, their
// order and timestamps, and after which access unit each one comes out.
int avc_digest(const std::filesystem::path& path) {
    const auto movie=read(path);require(movie.size()>=16&&std::string(movie.begin(),movie.begin()+4)=="PSMF","Invalid original PSMF fixture");
    const auto first=be32(movie,8),length=be32(movie,12);require(first<=movie.size()&&length<=movie.size()-first,"PSMF stream exceeds file");
    std::uint64_t pictures=0xcbf29ce484222325u,delivery=pictures;
    auto mix=[](std::uint64_t& hash,std::uint64_t value){for(unsigned i=0;i<8;++i){hash^=(value>>(8*i))&255;hash*=0x100000001b3u;}};
    pspnative::H264Decoder decoder(480,272);pspnative::MpegDemux stream;pspnative::AvcAssembler assembler;unsigned frames=0,units=0,first_unit=0;
    auto take=[&](const std::vector<pspnative::VideoFrame>& output) {
        mix(delivery,output.size());
        for(const auto& frame:output) {
            if(!frames++){first_unit=units;std::cout<<frame.width<<'x'<<frame.height<<" matrix="<<frame.matrix;}
            mix(pictures,static_cast<std::uint64_t>(frame.timestamp));mix(pictures,(std::uint64_t(frame.width)<<32)|frame.height);mix(pictures,frame.matrix);
            for(unsigned y=0;y<frame.height*3/2;++y)for(unsigned x=0;x<frame.width;++x){pictures^=frame.nv12[std::size_t(y)*frame.stride+x];pictures*=0x100000001b3u;}
        }
    };
    auto submit=[&](const pspnative::AvcUnit& unit){++units;take(decoder.submit(unit.bytes,units));};
    for(std::size_t at=first;at<std::size_t(first)+length;) {
        const auto size=std::min<std::size_t>(65536,std::size_t(first)+length-at);
        for(const auto& packet:stream.push(std::span(movie).subspan(at,size)))if(packet.stream==0xe0)for(const auto& unit:assembler.push(packet))submit(unit);
        at+=size;
    }
    take(decoder.drain());require(frames>0,"Original AVC produced no decoded frames");
    std::cout<<" units="<<units<<" pictures="<<frames<<" first after unit "<<first_unit<<std::hex<<" digest="<<pictures<<" delivery="<<delivery<<std::dec<<'\n';
    return 0;
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv) {
#else
int main(int argc,char** argv) {
#endif
    try {
        if(argc==3&&std::filesystem::path(argv[1])=="--avc")return avc_digest(argv[2]);
        require(argc>=1&&argc<=4,"Usage: media_decode_tests [--avc original.PMF | original.AT3 [original.PMF [looping.AT3]]]");
        bool rejected=false;try{(void)pspnative::atrac_format({});}catch(const std::exception&){rejected=true;}
        require(rejected,"Empty RIFF accepted");
        std::vector<std::uint8_t> riff;auto word=[&](unsigned value){for(unsigned i=0;i<4;++i)riff.push_back(static_cast<std::uint8_t>(value>>(8*i)));};auto tag=[&](const char* text){riff.insert(riff.end(),text,text+4);};
        tag("RIFF");word(0);tag("WAVE");tag("fmt ");word(18);riff.insert(riff.end(),{0x70,2,2,0,0x44,0xac,0,0,0,0,0,0,192,0,0,0,0,0});tag("fact");word(12);word(4096);word(69);word(81);tag("smpl");word(60);const auto smpl=riff.size();for(unsigned i=0;i<15;++i)word(i==7?1:i==11?81:i==12?4176:0);tag("data");word(192*8);riff.resize(riff.size()+192*8);for(unsigned i=0;i<4;++i)riff[4+i]=static_cast<std::uint8_t>((riff.size()-8)>>(8*i));
        const auto loop_format=pspnative::atrac_format(riff);require(loop_format.delay==69&&loop_format.loop&&loop_format.loop->start==0&&loop_format.loop->end==4095,"RIFF loop sample coordinates/fact extension failed");
        atrac_halfway(riff);
        // Eight ATRAC3 frames minus codec and encoder delay. The loop origin
        // does not reduce the number of samples available to the decoder.
        const auto samples_at=smpl-20;
        riff[samples_at]=0x76;riff[samples_at+1]=0x1f;
        require(pspnative::atrac_format(riff).samples==8054,"Extended fact lost the final samples");
        ++riff[samples_at];rejected=false;try{(void)pspnative::atrac_format(riff);}catch(const std::exception&){rejected=true;}
        require(rejected,"ATRAC accepted more samples than encoded");
        riff[samples_at]=0;riff[samples_at+1]=0x10;
        riff[smpl+28]=2;rejected=false;try{(void)pspnative::atrac_format(riff);}catch(const std::exception&){rejected=true;}require(rejected,"Truncated RIFF loop array accepted");riff[smpl+28]=1;riff[smpl+40]=1;rejected=false;try{(void)pspnative::atrac_format(riff);}catch(const std::exception&){rejected=true;}require(rejected,"Alternating loop silently treated as forward");
        pspnative::MpegDemux demux;
        const std::array<std::uint8_t,15> pes{0,0,1,0xe0,0,9,0x80,0x80,5,0x21,0,1,0,1,0xff};
        require(demux.push(std::span(pes).first(2)).empty(),"Partial PES was emitted");
        const auto packets=demux.push(std::span(pes).subspan(2));
        require(packets.size()==1&&packets[0].pts==0&&packets[0].payload.size()==1&&demux.empty(),"PES boundary or timestamp failed");
        const std::array<std::uint8_t,20> timed_pes{0,0,1,0xe0,0,14,0x80,0xc0,10,0x31,0,1,2,1,0x11,0,1,1,1,0xff};
        const auto timed=demux.push(timed_pes);require(timed.size()==1&&timed[0].pts==256&&timed[0].dts==128,"PES presentation/decode timestamp separation failed");
        auto bad_time=timed_pes;bad_time[18]=0;rejected=false;try{pspnative::MpegDemux malformed;malformed.push(bad_time);}catch(const std::exception&){rejected=true;}require(rejected,"Invalid DTS marker accepted");
        pspnative::PsmfAudioAssembler audio_frames;
        const std::array<std::uint8_t,16> encoded_frame{15,208,0x28,0,0,0,0,0,1,2,3,4,5,6,7,8};
        pspnative::MpegPacket fragment;fragment.stream=0xbd;fragment.pts=90000;fragment.payload={0,0,0,0};fragment.payload.insert(fragment.payload.end(),encoded_frame.begin(),encoded_frame.begin()+5);
        require(audio_frames.push(fragment).empty(),"Partial PSMF frame emitted");
        fragment.pts.reset();fragment.payload={0,0,0,0};fragment.payload.insert(fragment.payload.end(),encoded_frame.begin()+5,encoded_frame.end());fragment.payload.insert(fragment.payload.end(),encoded_frame.begin(),encoded_frame.end());
        const auto assembled=audio_frames.push(fragment);require(assembled.size()==2&&assembled[0].pts==90000&&!assembled[1].pts&&audio_frames.empty(),"PSMF timestamp must stay with the frame commencing in its packet");
        for(const auto& frame:assembled)require(std::equal(frame.bytes.begin(),frame.bytes.end(),encoded_frame.begin(),encoded_frame.end()),"PSMF frame payload changed");
        fragment.pts=180000;fragment.payload={0,0,0,0};fragment.payload.insert(fragment.payload.end(),encoded_frame.begin(),encoded_frame.end());require(audio_frames.push(fragment).at(0).pts==180000,"New PSMF timestamp was ignored");
        auto avc_packet=[](std::optional<std::uint64_t> pts,std::optional<std::uint64_t> dts,std::vector<std::uint8_t> payload){pspnative::MpegPacket packet;packet.stream=0xe0;packet.pts=pts;packet.dts=dts;packet.payload=std::move(payload);return packet;};
        pspnative::AvcAssembler avc_units;
        const auto stamped=avc_units.push(avc_packet(1000,900,{0,0,0,1,9,0xf0,0x65,1,0,0,0,1,9,0xf0,0x41,2}));
        const auto unstamped=avc_units.push(avc_packet({},{},{0,0,0,1,9,0xf0,0x41,3}));
        const auto flushed=avc_units.push(avc_packet(4000,{},{0,0,0,1,9,0xf0,0x41,4}),true);
        require(stamped.size()==1&&stamped[0].pts==1000&&stamped[0].dts==900&&unstamped.size()==1&&!unstamped[0].pts&&!unstamped[0].dts&&flushed.size()==2&&!flushed[0].pts&&flushed[1].pts==4000,"AVC timestamps must belong only to the first access unit commencing in a PES packet");
        fragment.payload[4]=0;rejected=false;try{audio_frames.push(fragment);}catch(const std::exception&){rejected=true;}require(rejected,"Invalid PSMF frame sync accepted");
        avc_contract({},0);avc_contract({.order_type=0,.reorder=1},1);avc_contract({.width=96,.height=80,.order_type=0},16);
        avc_contract({.width=64,.full_range=true,.bt709=true},0);
        pspnative::H264Decoder decoder(480,272);
        if(argc==1){std::cout<<"RIFF rejection, ATRAC halfway buffer, split PES framing and H.264 pictures, order and range passed\n";return 0;}
        const auto atrac=read(argv[1]);const auto format=pspnative::atrac_format(atrac);
        require(std::uint64_t(format.data_offset)+format.data_bytes<=atrac.size(),"Truncated ATRAC fixture");
        if(argc==2){atrac_loops(atrac,static_cast<unsigned>(atrac.size()));atrac_loops(atrac,65536,-1);return 0;}
        void* audio=psp_atrac_create(format.codec,format.channels,format.block_bytes,format.extra.data(),static_cast<int>(format.extra.size()));
        require(audio,"ATRAC decoder rejected original format");
        std::array<float,2048> left{},right{},reference_left{},reference_right{};unsigned samples=0;double energy=0;int reference_count=0;
        for(unsigned frame=0;frame<32&&(frame+1)*format.block_bytes<=format.data_bytes;++frame) {
            int count=0;
            const auto consumed=psp_atrac_decode(audio,atrac.data()+format.data_offset+frame*format.block_bytes,format.block_bytes,left.data(),right.data(),2048,&count);
            require(consumed>0&&count>0,"ATRAC failed to decode original media frame");samples+=count;
            for(int i=0;i<count;++i){require(std::isfinite(left[i])&&std::isfinite(right[i]),"Nonfinite ATRAC sample");energy+=double(left[i])*left[i]+double(right[i])*right[i];}
            if(frame==16){reference_left=left;reference_right=right;reference_count=count;}
        }
        psp_atrac_destroy(audio);require(samples&&energy>0,"Original ATRAC produced no nonzero PCM");
        if(reference_count){audio=psp_atrac_create(format.codec,format.channels,format.block_bytes,format.extra.data(),static_cast<int>(format.extra.size()));require(audio,"Preroll decoder initialization failed");int count=0;for(unsigned frame=14;frame<=16;++frame)require(psp_atrac_decode(audio,atrac.data()+format.data_offset+frame*format.block_bytes,format.block_bytes,left.data(),right.data(),2048,&count)>0,"Preroll decode failed");require(count==reference_count,"Preroll sample count differs");for(int i=0;i<count;++i)require(std::abs(left[i]-reference_left[i])<0.000001f&&std::abs(right[i]-reference_right[i])<0.000001f,"Two-frame preroll differs from sequential original decoding");psp_atrac_destroy(audio);}
        std::cout<<"Original ATRAC: "<<samples<<" samples/channel; PCM energy="<<energy<<'\n';
        atrac_loops(atrac,static_cast<unsigned>(atrac.size()));
        const auto movie=read(argv[2]);require(movie.size()>=16&&std::string(movie.begin(),movie.begin()+4)=="PSMF","Invalid original PSMF fixture");
        const auto first=be32(movie,8),length=be32(movie,12);
        require(first<=movie.size()&&length<=movie.size()-first,"PSMF stream exceeds file");
        pspnative::MpegDemux stream;pspnative::AvcAssembler assembler;unsigned frames=0,submitted=0;
        auto submit=[&](const pspnative::AvcUnit& unit) {
            if(submitted++>=32)return;
            for(const auto& frame:decoder.submit(unit.bytes,static_cast<std::int64_t>(unit.pts.value_or(0)*1000/9))) {
                require(frame.width&&frame.height&&!frame.nv12.empty(),"Empty decoded frame");
                if(!frames)std::cout<<"Original AVC: "<<frame.width<<'x'<<frame.height<<" stride="<<frame.stride<<'\n';++frames;
            }
        };
        for(std::size_t at=first;at<std::size_t(first)+length&&submitted<32;) {
            const auto size=std::min<std::size_t>(65536,std::size_t(first)+length-at);
            for(const auto& packet:stream.push(std::span(movie).subspan(at,size)))if(packet.stream==0xe0)for(const auto& unit:assembler.push(packet))submit(unit);
            at+=size;
        }
        for(const auto& frame:decoder.drain()){require(!frame.nv12.empty(),"Empty drained frame");++frames;}
        require(frames>0,"Original AVC produced no decoded frames");
        std::cout<<"Decoded "<<frames<<" original AVC frames. Codec evidence only; guest execution/playback is separate.\n";
        if(argc==4){const auto loop=read(argv[3]);atrac_loops(loop,static_cast<unsigned>(loop.size()));atrac_loops(loop,65536,-1);mpeg_playback(movie);}
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
