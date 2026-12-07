#include "atrac_decoder.h"
#include "h264_decoder.hpp"
#include "media_formats.hpp"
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
int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==1||argc==3,"Usage: media_decode_tests [original.AT3 original.PMF]");
        bool rejected=false;try{(void)pspnative::atrac_format({});}catch(const std::exception&){rejected=true;}
        require(rejected,"Empty RIFF accepted");
        pspnative::MpegDemux demux;
        const std::array<std::uint8_t,15> pes{0,0,1,0xe0,0,9,0x80,0x80,5,0x21,0,1,0,1,0xff};
        require(demux.push(std::span(pes).first(2)).empty(),"Partial PES was emitted");
        const auto packets=demux.push(std::span(pes).subspan(2));
        require(packets.size()==1&&packets[0].pts==0&&packets[0].payload.size()==1&&demux.empty(),"PES boundary or timestamp failed");
        pspnative::H264Decoder decoder(480,272);
        if(argc==1){std::cout<<"RIFF rejection, split PES framing and Windows H.264 initialization passed\n";return 0;}
        const auto atrac=read(argv[1]);const auto format=pspnative::atrac_format(atrac);
        require(std::uint64_t(format.data_offset)+format.data_bytes<=atrac.size(),"Truncated ATRAC fixture");
        void* audio=psp_atrac_create(format.codec,format.channels,format.block_bytes,format.extra.data(),static_cast<int>(format.extra.size()));
        require(audio,"ATRAC decoder rejected original format");
        std::array<float,2048> left{},right{};unsigned samples=0;double energy=0;
        for(unsigned frame=0;frame<32&&(frame+1)*format.block_bytes<=format.data_bytes;++frame) {
            int count=0;
            const auto consumed=psp_atrac_decode(audio,atrac.data()+format.data_offset+frame*format.block_bytes,format.block_bytes,left.data(),right.data(),2048,&count);
            require(consumed>0&&count>0,"ATRAC failed to decode original media frame");samples+=count;
            for(int i=0;i<count;++i){require(std::isfinite(left[i])&&std::isfinite(right[i]),"Nonfinite ATRAC sample");energy+=double(left[i])*left[i]+double(right[i])*right[i];}
        }
        psp_atrac_destroy(audio);require(samples&&energy>0,"Original ATRAC produced no nonzero PCM");
        std::cout<<"Original ATRAC: "<<samples<<" samples/channel; PCM energy="<<energy<<'\n';
        const auto movie=read(argv[2]);require(movie.size()>=16&&std::string(movie.begin(),movie.begin()+4)=="PSMF","Invalid original PSMF fixture");
        const auto first=be32(movie,8),length=be32(movie,12);
        require(first<=movie.size()&&length<=movie.size()-first,"PSMF stream exceeds file");
        pspnative::MpegDemux stream;pspnative::AvcAssembler assembler;unsigned frames=0,submitted=0;
        auto submit=[&](const pspnative::AvcUnit& unit) {
            if(submitted++>=32)return;
            for(const auto& frame:decoder.submit(unit.bytes,static_cast<std::int64_t>(unit.pts*1000/9))) {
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
        std::cout<<"Decoded "<<frames<<" original AVC frames. Codec evidence only; guest execution/playback is separate.\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
