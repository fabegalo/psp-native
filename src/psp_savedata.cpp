#include "psp_storage.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <iostream>
#include <optional>

namespace pspnative {
namespace {
namespace fs=std::filesystem;
using Bytes=std::vector<std::uint8_t>;
constexpr unsigned no_data=0x80110307,broken=0x80110306,load_error=0x80110305,save_error=0x80110385;
constexpr unsigned load_param=0x80110308,save_param=0x80110388;
constexpr unsigned load_internal=0x8011030b,save_internal=0x8011038b;
static_assert(std::endian::native==std::endian::little);

std::string uppercase(std::string name){
    for(auto& c:name)if(c>='a'&&c<='z')c-=32;
    return name;
}
bool component(const std::string& name){
    return !name.empty()&&name.front()!='.'&&name.back()!='.'&&
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==name.npos;
}
std::optional<Bytes> read_file(const fs::path& path,unsigned limit){
    if(!fs::is_regular_file(path))return {};
    const auto size=fs::file_size(path);if(size>limit)return {};
    std::ifstream stream(path,std::ios::binary);
    Bytes bytes(size);
    if(!stream.read(reinterpret_cast<char*>(bytes.data()),size))return {};
    return bytes;
}
bool write_file(const fs::path& path,const Bytes& bytes){
    std::ofstream stream(path,std::ios::binary);
    stream.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    stream.close();return bool(stream);
}

// Plain PSP save metadata. Never interpret secure file lists as ordinary data.
Bytes encode_sfo(const std::string& directory,const Bytes& info){
    Bytes keys,values;
    std::vector<unsigned> table;
    auto field=[&](std::string key,unsigned type,unsigned capacity,const void* source,unsigned size){
        table.insert(table.end(),{unsigned(keys.size())|(type<<16),size,capacity,unsigned(values.size())});
        keys.insert(keys.end(),key.begin(),key.end());keys.push_back(0);
        const auto pos=values.size();values.resize(pos+capacity);
        if(source)std::memcpy(values.data()+pos,source,size);
    };
    auto text=[&](std::string key,unsigned offset,unsigned capacity){
        const auto* s=info.data()+offset;
        const auto size=std::find(s,s+capacity,0)-s;
        if(size==capacity)throw psprecomp::Error("Unterminated savedata metadata");
        field(key,0x204,capacity,s,unsigned(size)+1);
    };
    const unsigned level=info[1280];
    field("CATEGORY",0x204,4,"MS",3);
    field("PARENTAL_LEVEL",0x404,4,&level,4);
    text("SAVEDATA_DETAIL",256,1024);
    field("SAVEDATA_DIRECTORY",0x204,64,directory.c_str(),unsigned(directory.size()+1));
    field("SAVEDATA_FILE_LIST",4,99*32,nullptr,99*32);
    field("SAVEDATA_PARAMS",4,128,nullptr,128);
    text("SAVEDATA_TITLE",128,128);
    text("TITLE",0,128);
    while(keys.size()%4)keys.push_back(0);
    const unsigned start=20+unsigned(table.size()*4);
    const unsigned header[]={0x46535000,0x101,start,start+unsigned(keys.size()),unsigned(table.size()/4)};
    Bytes result(start);
    std::memcpy(result.data(),header,20);std::memcpy(result.data()+20,table.data(),start-20);
    result.insert(result.end(),keys.begin(),keys.end());result.insert(result.end(),values.begin(),values.end());
    return result;
}

bool decode_sfo(const Bytes& bytes,const std::string& directory,Bytes& info){
    auto word=[&](unsigned pos){unsigned n;std::memcpy(&n,bytes.data()+pos,4);return n;};
    if(bytes.size()<20||word(0)!=0x46535000||word(4)!=0x101)return false;
    const unsigned keys=word(8),values=word(12),count=word(16);
    if(keys<20||keys>values||values>bytes.size()||count>(keys-20)/16)return false;
    unsigned found=0;
    for(unsigned i=0;i<count;++i){
        const unsigned p=20+i*16,offset=keys+(word(p)&65535),type=word(p)>>16;
        const unsigned len=word(p+4),capacity=word(p+8),at=word(p+12);
        if(offset>=values||len>capacity||at>bytes.size()-values||capacity>bytes.size()-values-at)return false;
        const auto* begin=bytes.data()+offset;
        const auto* end=std::find(begin,bytes.data()+values,0);
        if(end==bytes.data()+values)return false;
        const std::string key(begin,end);
        const auto* value=bytes.data()+values+at;
        if(key=="SAVEDATA_PARAMS"||key=="SAVEDATA_FILE_LIST"){
            if(type!=4||std::any_of(value,value+len,[](auto b){return b!=0;}))return false;
            found|=key=="SAVEDATA_PARAMS"?1:2;
        }else if(key=="PARENTAL_LEVEL"){
            if(len!=4||type!=0x404)return false;
            info[1280]=*value;
        }else if(type==0x204){
            if(!len||value[len-1])return false;
            if(key=="CATEGORY"){if(std::string(value,value+len-1)!="MS")return false;found|=4;}
            if(key=="SAVEDATA_DIRECTORY"){if(std::string(value,value+len-1)!=directory)return false;found|=8;}
            if(key=="TITLE"||key=="SAVEDATA_TITLE"||key=="SAVEDATA_DETAIL"){
                if(len>(key=="SAVEDATA_DETAIL"?1024u:128u))return false;
                std::memcpy(info.data()+(key=="TITLE"?0:key=="SAVEDATA_TITLE"?128:256),value,len);
            }
        }
    }
    return found==15;
}
}

unsigned StorageServices::update_savedata(){
    auto& mem=kernel_.memory;
    const auto p=savedata_request_,mode=savedata_mode_;
    const bool save=mode==1||mode==5;
    const auto invalid=save?save_param:load_param;
    if(mem.load32(p)!=savedata_size_||mem.load32(p+48)!=mode)return invalid;
    if(mode==8){
        // SIZES: the stick's free space (+1488), an existing save's footprint (+1492) and what a save with this
        // block would need (+1496), counted in the 32 KiB clusters the free-space devctl reports. Its errors
        // follow the other modes' layout (access 5, broken 6, no data 7, parameter 8) in the 0x801103C0 group.
        constexpr unsigned cluster=32768,sizes=0x801103c0;
        if(savedata_size_<1500)throw psprecomp::Error("Savedata SIZES needs the 1500-byte parameter block");
        const auto free_info=mem.load32(p+1488),data_info=mem.load32(p+1492),need_info=mem.load32(p+1496);
        if((free_info&&!mem.contains(free_info,20))||(data_info&&!mem.contains(data_info,64))||(need_info&&!mem.contains(need_info,28)))
            return sizes|8;
        auto text=[&](unsigned at,std::uint64_t kb){
            char s[8]{};
            if(kb<10000)std::snprintf(s,sizeof s,"%u KB",unsigned(kb));
            else if(kb/1024<10000)std::snprintf(s,sizeof s,"%u MB",unsigned(kb/1024));
            else std::snprintf(s,sizeof s,"%u GB",unsigned(std::min<std::uint64_t>(kb>>20,9999)));
            for(unsigned i=0;i<sizeof s;++i)mem.store8(at+i,std::uint8_t(s[i]));
        };
        auto clusters=[&](std::uint64_t bytes){return (bytes+cluster-1)/cluster;};
        // usedClusters, usedSpaceKB/Str and the same in 32 KiB units, which these clusters already are.
        auto used=[&](unsigned at,std::uint64_t count){
            const auto kb=count*(cluster/1024);
            mem.store32(at,unsigned(count));mem.store32(at+4,unsigned(kb));text(at+8,kb);
            mem.store32(at+16,unsigned(kb));text(at+20,kb);
        };
        try{
            if(free_info){
                const auto space=fs::space(memory_stick_);
                const auto count=std::min<std::uintmax_t>(space.available/cluster,INT32_MAX/(cluster/1024));
                mem.store32(free_info,cluster);mem.store32(free_info+4,unsigned(count));
                mem.store32(free_info+8,unsigned(count*(cluster/1024)));text(free_info+12,count*(cluster/1024));
            }
            if(need_info){
                // The directory, PARAM.SFO, the data buffer and every attached media file.
                std::uint64_t count=1+clusters(encode_sfo("",Bytes(1284)).size())+clusters(mem.load32(p+120));
                for(unsigned i=1412;i<1476;i+=16)if(mem.load32(p+i))count+=clusters(mem.load32(p+i+8));
                used(need_info,count);
            }
            if(data_info){
                const auto game=mem.read_c_string(data_info,13),slot=mem.read_c_string(data_info+16,20);
                if(!component(game)||(!slot.empty()&&!component(slot)))return sizes|8;
                const auto directory=memory_stick_path("ms0:/PSP/SAVEDATA/"+game+slot);
                if(!fs::is_directory(directory)){used(data_info+36,0);return sizes|7;}
                std::uint64_t count=1;
                for(const auto& entry:fs::directory_iterator(directory))if(entry.is_regular_file())count+=clusters(entry.file_size());
                used(data_info+36,count);
            }
        }catch(const fs::filesystem_error&){return sizes|5;}
        return 0;
    }
    // No slot may be chosen without the original firmware dialog.
    if(mode==5){
        std::cerr<<"Savedata LISTSAVE: original firmware dialog unavailable, no slot written\n";
        return save_internal;
    }
    const auto game=mem.read_c_string(p+60,13),slot=mem.read_c_string(p+76,20);
    if(!component(game))return invalid;
    const std::string root="ms0:/PSP/SAVEDATA";
    try{
        if(mode==4||slot=="<>"||mem.load32(p+96)){
            if(save)return save_param;
            const auto path=memory_stick_path(root);
            if(fs::is_directory(path))for(const auto& entry:fs::directory_iterator(path))
                if(uppercase(entry.path().filename().string()).starts_with(uppercase(game))){
                    std::cerr<<"Savedata LISTLOAD: original firmware dialog unavailable, no slot loaded\n";
                    return load_internal;
                }
            return no_data;
        }
        if(!slot.empty()&&!component(slot))return invalid;
        const auto name=game+slot,base=root+"/"+name;
        const auto directory=memory_stick_path(base);
        if(!save&&!fs::exists(directory))return no_data;
        if(save&&fs::exists(directory))return save_error;
        const auto file=mem.read_c_string(p+100,13);
        if(!component(file))return invalid;
        const auto upper=uppercase(file);
        if(upper=="PARAM.SFO"||upper=="ICON0.PNG"||upper=="ICON1.PMF"||upper=="PIC1.PNG"||upper=="SND0.AT3")return invalid;
        const auto path=memory_stick_path(base+"/"+file);
        const auto buf=mem.load32(p+116),capacity=mem.load32(p+120),size=mem.load32(p+124);
        if(!buf||!capacity||!mem.contains(buf,capacity))return invalid;
        if(savedata_size_>=1536){
            for(unsigned i=1500;i<1520;++i)if(mem.load8(p+i))throw psprecomp::Error("Secure savedata is unsupported");
        }
        for(unsigned i=1412;i<1476;i+=16)
            if(mem.load32(p+i)&&mem.load32(p+i+4))throw psprecomp::Error("Savedata media attachments are unsupported");
        Bytes info(1284);
        if(save){
            if(!size||size>capacity)return invalid;
            Bytes payload(size);mem.copy_out(buf,payload);mem.copy_out(p+128,info);
            auto sfo=encode_sfo(name,info);
            fs::create_directories(memory_stick_path(root));
            const auto pending=memory_stick_path(root+"/.pending-"+name);
            if(!fs::create_directory(pending))return save_error;
            const auto data=pending/file,metadata=pending/"PARAM.SFO";
            std::error_code ec;
            if(write_file(data,payload)&&write_file(metadata,sfo)&&!fs::exists(directory,ec)&&!ec){
                fs::rename(pending,directory,ec);
                if(!ec)return 0;
            }
            fs::remove(data,ec);fs::remove(metadata,ec);fs::remove(pending,ec);
            return save_error;
        }
        const auto sfo=read_file(memory_stick_path(base+"/PARAM.SFO"),65536);
        if(!sfo||!decode_sfo(*sfo,name,info))return broken;
        if(!fs::exists(path))return 0x80110309;
        auto bytes=read_file(path,capacity);
        if(!bytes)return broken;
        mem.copy_in(buf,*bytes);mem.copy_in(p+128,info);mem.store32(p+124,unsigned(bytes->size()));
        return 0;
    }catch(const fs::filesystem_error&){return save?save_error:load_error;}
}
}
