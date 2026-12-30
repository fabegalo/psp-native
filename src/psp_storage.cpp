#include "psp_storage.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/sha256.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <ctime>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#ifdef _WIN32
#define NOMINMAX
#include "verified_exchange.hpp"
#include <io.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace pspnative {
namespace {
constexpr std::int64_t not_found=std::int32_t(0x80010002),bad_fd=std::int32_t(0x80020323);
constexpr std::int64_t async_busy=std::int32_t(0x80020329),no_async=std::int32_t(0x8002032a);
constexpr std::int64_t invalid=std::int32_t(0x80010016),read_only=std::int32_t(0x8001001e);
// A console without internal storage has no such device; the others that take no writes are read-only volumes.
std::int32_t unwritable(const std::string& device){return std::int32_t(device=="EF0"||device=="FATEF0"?0x80020321:0x8001001e);}
std::string fold(std::string value) {for(auto& c:value)if(c>='a'&&c<='z')c-=32;return value;}
bool sync_writer(std::FILE* stream){
    if(std::fflush(stream))return false;
#ifdef _WIN32
    return _commit(_fileno(stream))==0;
#else
    return fsync(fileno(stream))==0;
#endif
}
#ifdef _WIN32
std::vector<std::uint8_t> authenticated_read(Content& disc,const Entry& entry,Kernel& kernel,unsigned key){
    const auto* path=_wgetenv(L"PSP_NATIVE_PGD_TOOL");
    const auto* pin=std::getenv("PSP_NATIVE_PGD_SHA256");
    if(entry.size<144||entry.size>16*1024*1024)throw psprecomp::Error("Unsupported PGD file size");
    return host::verified_exchange(path,pin,DWORD(entry.size+20),std::to_wstring(entry.size),[&](auto* data){
        if(disc.read_entry(entry,0,{data+20,std::size_t(entry.size)})!=entry.size)throw psprecomp::Error("Short PGD read");
        kernel.memory.copy_out(key,{data,16});
    },[&](auto* data){
        std::uint32_t length;
        std::memcpy(&length,data+16,sizeof(length));
        if(!length||length>entry.size-144)throw psprecomp::Error("Invalid authenticated PGD length");
        return std::vector<std::uint8_t>(data+20,data+20+length);
    });
}
#endif
}
std::string StorageServices::absolute_path(std::string value) const {
    std::replace(value.begin(),value.end(),'\\','/');
    if(value.find(':')==value.npos) {
        const auto& cwd=kernel_.working_directory();
        value=value.starts_with('/')?cwd.substr(0,cwd.find(':')+1)+value:cwd+value;
    }
    return value;
}
std::string StorageServices::path(std::string value) const {
    value=absolute_path(std::move(value));
    const auto colon=value.find(':');
    if(fold(value.substr(0,colon))!="DISC0") return {};
    std::vector<std::string> parts;
    std::size_t at=colon+1;
    while(at<value.size()) {
        const auto next=value.find('/',at);
        const auto part=value.substr(at,next==value.npos?next:next-at);
        if(part=="..") {if(!parts.empty())parts.pop_back();}
        else if(!part.empty()&&part!=".") {if(part.find(':')!=part.npos)return {};parts.push_back(part);}
        if(next==value.npos)break;at=next+1;
    }
    std::string result;for(const auto& part:parts){if(!result.empty())result+='/';result+=part;}
    return fold(result);
}
void StorageServices::mount_flash(const std::filesystem::path& root){
    if(!flash_root_.empty()||!std::filesystem::is_directory(root))throw psprecomp::Error("Invalid flash mount");
    flash_root_=std::filesystem::canonical(root);
}
void StorageServices::mount_flash1(const std::filesystem::path& original,const std::filesystem::path& state){
    if(!flash1_root_.empty()||!std::filesystem::is_directory(original)||!std::filesystem::is_directory(state))
        throw psprecomp::Error("Invalid flash1 mount");
    // The extracted firmware stays read-only: a console's first boot seeds its
    // own mutable flash1 from it, and later boots keep their registry and themes.
    if(std::filesystem::is_empty(state))
        std::filesystem::copy(original,state,std::filesystem::copy_options::recursive);
    flash1_root_=std::filesystem::canonical(state);
}
std::int64_t StorageServices::flash1_size(File& file){
    auto* stream=file.host_write.get();
    if(std::fseek(stream,0,SEEK_END))throw psprecomp::Error("Cannot size flash1 file");
#ifdef _WIN32
    const auto size=_ftelli64(stream);
#else
    const auto size=ftello(stream);
#endif
    if(size<0)throw psprecomp::Error("Cannot size flash1 file");
    return size;
}
// lfatfs+0x3648: booting into the XMB, a console after the PSP-1000 mounts a read-only flash3. The updater puts
// nothing there; the XMB looks in it for the theme of a special edition, which this console is not.
std::int64_t StorageServices::flash3_file(const std::string& absolute) const {
    if(!kernel_.profile.model||kernel_.application_type!=0x100)return std::int32_t(0x80020321);
    if(absolute.find_first_not_of('/',absolute.find(':')+1)==absolute.npos)throw psprecomp::Error("The root of flash3 is not implemented");
    return not_found;
}
std::int64_t StorageServices::open(const std::string& original,unsigned flags,unsigned reserved) {
    const auto absolute=absolute_path(original);const auto device=fold(absolute.substr(0,absolute.find(':')));
    if((device=="EF0"||device=="FATEF0")&&!fat_volume(device))return unwritable(device);
    // lflash_fatfmt+0x7DC opens a raw partition to format it.
    if(device=="LFLASH0"){
        last_open=absolute;
        if(original.size()!=11||original.substr(7,3)!=":0,"||original[10]<'1'||original[10]>'3'||flash1_root_.empty())return std::int32_t(0x80020321);
        if(flags!=0x803)throw psprecomp::Error("Unsupported flash partition open flags "+psprecomp::hex32(flags));
        if(!reserved&&files_.size()+directories_.size()>=1024)return std::int32_t(0x80010018);
        const auto fd=reserved?reserved:next_fd_++;
        auto& file=files_[fd];
        file.flash_partition=unsigned(original[10]-'0');
        if(!reserved)file.priority=default_async_priority_;
        return fd;
    }
    // The PSP Go's raw partition for a paused game. Only its header is kept: nothing reads on without a paused game,
    // whose header starts with 1600.
    const bool hibernation=device=="EFLASH0A"&&!internal_storage_.empty();
    if(hibernation&&original!="eflash0a:__hibernation")return not_found;
    if(device=="FLASH1"||hibernation){
        last_open=absolute;
        if(!hibernation&&flash1_root_.empty())return std::int32_t(0x80020321);
        // 0x04000000 is set by the original registry on its system files; it
        // does not change FAT semantics. 0x02000000 only holds off suspend while the call
        // runs (iofilemgr+0x1208), which this runtime never does in the middle of one.
        if(flags&~0x06000F03u)throw psprecomp::Error("Unsupported flash1 open flags "+psprecomp::hex32(flags));
        const unsigned access=flags&3;
        if(!access)return invalid;
        if(!reserved&&files_.size()+directories_.size()>=1024)return std::int32_t(0x80010018);
        const auto resolved=hibernation?internal_storage_.parent_path()/"hibernation.bin":mounted_path(absolute);
        std::error_code ec;
        if(hibernation&&!std::filesystem::exists(resolved,ec)){
            const std::vector<char> header(16384);
            if(!std::ofstream(resolved,std::ios::binary).write(header.data(),std::streamsize(header.size())))return std::int32_t(0x80010005);
        }
        if(std::filesystem::is_directory(resolved,ec))return std::int32_t(0x80010015);
        const bool exists=std::filesystem::is_regular_file(resolved,ec);
        if(!exists&&!(flags&0x200))return not_found;
        if(exists&&(flags&0xA00)==0xA00)return std::int32_t(0x80010011);
        if(!std::filesystem::is_directory(resolved.parent_path(),ec))return not_found;
        if((flags&0x600)&&access==1)return invalid;
        const bool create=!exists||(flags&0x400);
#ifdef _WIN32
        auto* stream=_wfopen(resolved.c_str(),access==1?L"rb":create?L"w+b":L"r+b");
#else
        auto* stream=std::fopen(resolved.c_str(),access==1?"rb":create?"w+b":"r+b");
#endif
        if(!stream)return std::int32_t(errno==ENOSPC?0x8001001c:0x8001000d);
        const auto fd=reserved?reserved:next_fd_++;
        auto& file=files_[fd];
        file.host_write.reset(stream);file.flash1_access=access;file.hibernation=hibernation;file.append=flags&0x100;
        if(!reserved)file.priority=default_async_priority_;
        return fd;
    }
    if(device=="FLASH3"){last_open=absolute;return flash3_file(absolute);}
    // The whole card (msstor0:) or its first partition.
    if(device=="MSSTOR0P1"||device=="MSSTOR0"){
        last_open=absolute;
        if((fold(absolute)!=device+":/"&&fold(absolute)!=device+":")||!std::filesystem::is_directory(memory_stick_))return not_found;
        if((flags&3)!=1||(flags&0x700))return read_only;
        if(!reserved&&files_.size()+directories_.size()>=1024)return std::int32_t(0x80010018);
        const auto fd=reserved?reserved:next_fd_++;
        auto& file=files_[fd];
        file.stick_partition=true;
        if(!reserved)file.priority=default_async_priority_;
        return fd;
    }
    if(const auto* volume=fat_volume(device);volume||device=="FLASH0"){
        last_open=absolute;
        const bool flash=device=="FLASH0";
        if(flash&&(flash_root_.empty()||absolute.size()<9||absolute[7]!='/'))return not_found;
        if(!reserved&&files_.size()+directories_.size()>=1024)return std::int32_t(0x80010018);
        const auto resolved=mounted_path(absolute);
        if(!flash&&flags==0x602){
            // New files only. Never truncate an existing save or a linked file.
#ifdef _WIN32
            auto* stream=_wfopen(resolved.c_str(),L"wbx");
#else
            auto* stream=std::fopen(resolved.c_str(),"wbx");
#endif
            if(!stream){
                if(errno==ENOENT)return not_found;
                if(errno==EEXIST)return read_only;
                return std::int32_t(errno==ENOSPC?0x8001001c:0x8001000d);
            }
            const auto fd=reserved?reserved:next_fd_++;
            auto& file=files_[fd];
            file.host_write.reset(stream);file.volume=volume;
            if(!reserved)file.priority=default_async_priority_;
            return fd;
        }
        if((flags&3)!=1||(flags&0x700))return read_only;
        std::error_code ec;
        if(!std::filesystem::is_regular_file(resolved,ec))return not_found;
        std::ifstream stream(resolved,std::ios::binary|std::ios::ate);
        const auto length=stream.tellg();
        if(length<0)return not_found;
        const auto fd=reserved?reserved:next_fd_++;
        auto& file=files_[fd];
        file.source=Entry{absolute,0,static_cast<std::uint64_t>(length)};
        file.host_read.emplace(std::move(stream));file.volume=volume;
        if(!reserved)file.priority=default_async_priority_;
        return fd;
    }
    if(!content_)return std::int32_t(0x80010013);
    const auto normalized=path(absolute);
    last_open=normalized.empty()?absolute:normalized;
    if(('|'+opened+'|').find('|'+normalized+'|')==std::string::npos)opened+=(opened.empty()?"":"|")+normalized;
    if((flags&3)!=1||(flags&0x700))return read_only;
    std::optional<Entry> source;
    if(normalized.starts_with("SCE_LBN0X")) {
        const std::string_view request(normalized);const auto separator=request.find("_SIZE0X");std::uint64_t sector{},size{};
        auto number=[](std::string_view value,std::uint64_t& output){const auto parsed=std::from_chars(value.data(),value.data()+value.size(),output,16);return !value.empty()&&parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size();};
        if(separator==request.npos||!number(request.substr(9,separator-9),sector)||!number(request.substr(separator+7),size)
           ||sector>content_->byte_size()/2048||size>content_->byte_size()-sector*2048){last_open+=" (invalid raw range)";return invalid;}
        source=Entry{normalized,sector*2048,size};
    } else {
        const auto it=paths_.find(normalized);if(it==paths_.end()){last_open+=" (not found)";return not_found;}source=content_->entries()[it->second];
    }
    if(!reserved&&files_.size()+directories_.size()>=1024)return std::int32_t(0x80010018);
    const auto fd=reserved?reserved:next_fd_++;auto& file=files_[fd];file.source=std::move(source);file.position=0;if(!reserved)file.priority=default_async_priority_;return fd;
}
std::optional<std::vector<std::uint8_t>> StorageServices::disc_module(unsigned fd) {
    const auto it=files_.find(fd);
    if(it==files_.end())return {};
    auto& file=it->second;
    if(!content_||!file.source||file.host_read||file.authenticated||file.flash1_access||file.busy())return {};
    const auto length=file.length();
    if(file.position>=length||length-file.position>64*1024)return {};
    std::vector<std::uint8_t> bytes(length-file.position);
    if(content_->read_entry(*file.source,file.position,bytes)!=bytes.size())throw psprecomp::Error("Mounted disc changed during module load");
    // The loader consumes the image through the descriptor.
    file.position=length;read_bytes+=bytes.size();
    return bytes;
}
std::int64_t StorageServices::read(unsigned fd,unsigned destination,unsigned size) {
    auto it=files_.find(fd);if(it==files_.end())return bad_fd;
    auto& file=it->second;if(file.busy())return async_busy;
    if(file.flash1_access){
        if(!(file.flash1_access&1))return bad_fd;
        const auto length=static_cast<std::uint64_t>(flash1_size(file));
        const auto count=static_cast<unsigned>(std::min<std::uint64_t>(size,file.position>=length?0:length-file.position));
        if(count&&!kernel_.memory.contains(destination,count))return std::int32_t(0x8001000e);
        kernel_.memory.dcache_range(destination,count,true,true);
#ifdef _WIN32
        if(_fseeki64(file.host_write.get(),static_cast<std::int64_t>(file.position),SEEK_SET))throw psprecomp::Error("flash1 seek failed");
#else
        if(fseeko(file.host_write.get(),static_cast<off_t>(file.position),SEEK_SET))throw psprecomp::Error("flash1 seek failed");
#endif
        std::array<std::uint8_t,16384> bytes{};
        unsigned total=0;
        while(total<count){
            const auto chunk=std::span(bytes).first(std::min<unsigned>(bytes.size(),count-total));
            if(std::fread(chunk.data(),1,chunk.size(),file.host_write.get())!=chunk.size())throw psprecomp::Error("flash1 file changed during guest I/O");
            kernel_.memory.device_copy_in(destination+total,chunk);total+=unsigned(chunk.size());
        }
        file.position+=total;read_bytes+=total;return total;
    }
    if(!file.source)return bad_fd;
    const auto length=file.length();
    const auto count=static_cast<unsigned>(std::min<std::uint64_t>(size,file.position>=length?0:length-file.position));
    if(count&&!kernel_.memory.contains(destination,count))return std::int32_t(0x8001000e);
    kernel_.memory.dcache_range(destination,count,true,true);
    std::array<std::uint8_t,65536> bytes{};
    unsigned total=0;
    while(total<count) {
        const auto chunk=std::span(bytes).first(std::min<unsigned>(bytes.size(),count-total));
        auto got=chunk.size();
        if(file.authenticated)std::memcpy(chunk.data(),file.authenticated->data()+file.position,got);
        else if(file.host_read){
            file.host_read->seekg(static_cast<std::streamoff>(file.position));
            file.host_read->read(reinterpret_cast<char*>(chunk.data()),static_cast<std::streamsize>(chunk.size()));
            if(!*file.host_read)throw psprecomp::Error("Mounted file changed during guest I/O");
        }else got=content_->read_entry(*file.source,file.position,chunk);
        if(got!=chunk.size())throw psprecomp::Error("Mounted disc changed during guest I/O");
        kernel_.memory.device_copy_in(destination+total,chunk);file.position+=got;total+=static_cast<unsigned>(got);
    }
    read_bytes+=total;return total;
}
std::int64_t StorageServices::seek(unsigned fd,std::int64_t offset,unsigned whence) {
    auto it=files_.find(fd);if(it==files_.end())return bad_fd;
    if(whence>2)return invalid;
    auto& file=it->second;if(file.busy())return async_busy;if(!file.source&&!file.flash1_access&&!file.flash_partition)return bad_fd;
    if(file.flash_partition&&whence==2)throw psprecomp::Error("Seeking from the end of a flash partition is not implemented");
    const auto base=static_cast<std::int64_t>(whence==0?0:whence==1?file.position:file.flash1_access?flash1_size(file):file.length());
    if((offset>0&&base>INT64_MAX-offset)||(offset<0&&offset < -base))return invalid;
    file.position=static_cast<std::uint64_t>(base+offset);return base+offset;
}
std::int64_t StorageServices::ioctl(unsigned fd,unsigned command,unsigned input,unsigned length){
    const auto it=files_.find(fd);
    if(it==files_.end())return bad_fd;
    auto& file=it->second;
    if(file.busy())return async_busy;
    if(file.flash_partition){
        // lflash_fatfmt+0x8F0 reads the geometry (sectors, bytes in a sector and their log2) and +0xD34 the hidden
        // sectors, which it takes as zero from a device that does not know the request.
        if(command==0x554D5302)return invalid;
        const auto output=kernel_.arg(4);
        if(command!=0x0003D001||kernel_.arg(5)!=68||!kernel_.memory.contains(output,68))
            throw psprecomp::Error("Unsupported flash partition ioctl "+psprecomp::hex32(command));
        kernel_.memory.zero(output,68);
        kernel_.memory.store32(output+20,8192);kernel_.memory.store32(output+24,512);kernel_.memory.store32(output+28,9);
        return 0;
    }
    if(file.stick_partition){
        // msstor+0x19A8: cuts an idle card's power, as the driver's own timer does; the next access restores it.
        if(command==0x0210D024)return 0;
        // msstor+0x1C4C: the card's 96-byte ID register. A folder has no physical card and so no ID or
        // MagicGate type; the zeros make the settings skip the MagicGate preparation of a formatted card.
        if(command==0x02125803){
            const auto output=kernel_.arg(4);
            if(!output||kernel_.arg(5)<96||!kernel_.memory.contains(output,96))return std::int32_t(0x80220183);
            kernel_.memory.zero(output,96);return 0;
        }
        if(command!=0x02125008&&command!=0x02125009)
            throw psprecomp::Error("Unsupported Memory Stick ioctl "+psprecomp::hex32(command));
        const auto output=kernel_.arg(4);
        if(!output||kernel_.arg(5)<4||!kernel_.memory.contains(output,4))return std::int32_t(0x80220183);
        // msstor reports write capability (08) and protection (09)
        // separately. A mounted, unlocked folder is writable media.
        using P=std::filesystem::perms;
        const auto perms=std::filesystem::status(memory_stick_).permissions();
        const bool locked=(perms&(P::owner_write|P::group_write|P::others_write))==P::none;
        kernel_.memory.store32(output,command==0x02125009?locked:!locked);
        return 0;
    }
    // lfatfs+0x43B8: 0x5001 synchronizes this file's buffers with flash.
    if(file.flash1_access&&command==0x5001){
        if(file.host_write&&std::fflush(file.host_write.get()))throw psprecomp::Error("flash1 file sync failed");
        return 0;
    }
    if(file.flash1_access)throw psprecomp::Error("Unsupported flash1 ioctl "+psprecomp::hex32(command));
    if(!file.source)return bad_fd;
    if(command==0x04100010)return file.length();
    if(file.host_read)throw psprecomp::Error("Unsupported mounted file ioctl "+psprecomp::hex32(command));
    if(command!=0x04100001)throw psprecomp::Error("Unsupported sceIoIoctl command "+psprecomp::hex32(command));
    std::array<std::uint8_t,4> magic{};
    const auto count=content_->read_entry(*file.source,0,magic);
    if(count!=std::min<std::uint64_t>(4,file.source->size))throw psprecomp::Error("Mounted disc changed during ioctl");
    if(magic!=std::array<std::uint8_t,4>{0,'P','G','D'}){
        file.position=0;
        return 0;
    }
    if(length!=16||!kernel_.memory.contains(input,16))throw psprecomp::Error("PGD requires a valid guest key");
#ifdef _WIN32
    file.authenticated=authenticated_read(*content_,*file.source,kernel_,input);
    file.position=0;
    return 0;
#else
    throw psprecomp::Error("Authenticated PGD provider unavailable");
#endif
}

// Semantic reconstruction of the disc's drive-side region pairs from the original PARAM.SFO (maintainer
// decision 2026-12-15), not a byte copy of the physical area. vshmain+0x110EC accepts a disc for region code
// c only when bit c of REGION is set and asks the drive for media type | c; a game disc (UMD_DATA.BIN
// category G, drive type 0x10) is media type 0 at vshmain+0x14A20, and umdman+0x2F48 needs flags bit 31.
// Bit c becomes (c, 0x80000000) for the codes vshmain asks (0-0xA, 0xF); other bits, other media classes
// and a missing or malformed PARAM.SFO stop.
StorageServices::RegionPairs StorageServices::disc_region_pairs(Content& disc){
    auto read=[&](std::string_view path,std::size_t limit){
        const auto* entry=disc.find_entry(path);
        if(!entry||entry->directory)throw psprecomp::Error("UMD region reconstruction: missing "+std::string(path));
        if(entry->size>limit)throw psprecomp::Error("UMD region reconstruction: oversized "+std::string(path));
        std::vector<std::uint8_t> bytes(entry->size);
        if(disc.read_entry(*entry,0,bytes)!=bytes.size())throw psprecomp::Error("UMD region reconstruction: short read");
        return bytes;
    };
    const auto umd=read("UMD_DATA.BIN",256);
    const std::string text(umd.begin(),std::find(umd.begin(),umd.end(),std::uint8_t(0)));
    const auto bar=text.rfind('|');
    if(bar==text.npos||text.substr(bar+1)!="G")throw psprecomp::Error("UMD region reconstruction: only game discs are modelled");
    const auto sfo=read("PSP_GAME/PARAM.SFO",0x10000);
    auto u16=[&](std::size_t at){if(at+2>sfo.size())throw psprecomp::Error("UMD region reconstruction: truncated PARAM.SFO");return unsigned(sfo[at])|unsigned(sfo[at+1])<<8;};
    auto u32=[&](std::size_t at){return u16(at)|u16(at+2)<<16;};
    if(u32(0)!=0x46535000)throw psprecomp::Error("UMD region reconstruction: PARAM.SFO is not a PSF");
    const auto keys=u32(8),values=u32(12),count=u32(16);
    std::optional<unsigned> region;
    for(unsigned i=0;i<count;++i){
        const std::size_t index=0x14+16*std::size_t(i);
        const auto key=keys+u16(index);std::string name;
        for(auto at=key;at<sfo.size()&&sfo[at];++at)name+=char(sfo[at]);
        if(name!="REGION")continue;
        if(region||u16(index+2)!=0x0404||u32(index+4)!=4)throw psprecomp::Error("UMD region reconstruction: REGION is not one 32-bit integer");
        region=u32(values+u32(index+12));
    }
    if(!region)throw psprecomp::Error("UMD region reconstruction: PARAM.SFO has no REGION");
    if(!*region||(*region&~0x87FFu))throw psprecomp::Error("UMD region reconstruction: REGION has bits outside region codes 0-0xA and 0xF");
    RegionPairs pairs;
    for(unsigned code=0;code<16;++code)if(*region&(1u<<code))pairs.push_back({code,0x80000000u});
    return pairs;
}

bool StorageServices::forward(unsigned SavedataFirmware::*entry){
    if(!savedata_firmware_)return false;
    auto& cpu=kernel_.machine.cpu();
    const auto a0=cpu.gpr[4],a1=cpu.gpr[5],a2=cpu.gpr[6];
    // Diagnostic: trace the firmware's dialog modes (not the silent automatic and size requests).
    if(entry==&SavedataFirmware::init&&std::getenv("PSP_NATIVE_TRACE_SAVEDATA")&&kernel_.memory.contains(a0,52)){
        const auto mode=kernel_.memory.load32(a0+48);
        if(mode!=0&&mode!=1&&mode!=8)kernel_.trace_all_hle=true;
    }
    cpu.pc=cpu.gpr[31];
    kernel_.invoke((*savedata_firmware_).*entry,a0,a1,a2,[this](unsigned value){kernel_.result(value);});
    kernel_.machine.cpu().gpr[28]=savedata_firmware_->gp;
    return true;
}
// Renames on the host without replacing the target; the firmware result.
static unsigned move_new(const std::filesystem::path& from,const std::filesystem::path& to){
    std::error_code ec;
    if(!std::filesystem::exists(from,ec))return ec?0x8001000d:0x80010002;
    if(std::filesystem::exists(to,ec))return 0x80010011;
    if(ec)return 0x8001000d;
    // Never replace a slot that appears between lookup and publication.
#ifdef _WIN32
    if(MoveFileW(from.c_str(),to.c_str()))return 0;
    const auto error=GetLastError();
    return error==ERROR_ALREADY_EXISTS||error==ERROR_FILE_EXISTS?0x80010011:
                   error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND?0x80010002:0x8001000d;
#else
#ifdef __APPLE__
    const int rc=renamex_np(from.c_str(),to.c_str(),RENAME_EXCL);
#else
    const int rc=renameat2(AT_FDCWD,from.c_str(),AT_FDCWD,to.c_str(),RENAME_NOREPLACE);
#endif
    return !rc?0:errno==EEXIST?0x80010011:errno==ENOENT?0x80010002:0x8001000d;
#endif
}
StorageServices::StorageServices(Kernel& kernel,Content* content,std::filesystem::path memory_stick):kernel_(kernel),content_(content),memory_stick_(std::move(memory_stick)) {
    std::filesystem::create_directories(memory_stick_);
    if(kernel.profile.internal_storage){
        internal_storage_=(memory_stick_.has_filename()?memory_stick_:memory_stick_.parent_path()).parent_path()/"ef0";
        std::filesystem::create_directories(internal_storage_);
        // sysconf formats the PSP Go's storage with its file system stopped: eflash+0x8748 erases the chip, creates its
        // partitions and formats them. The folder has no chip, partitions or file-system threads of its own.
        for(const auto nid:{0x3991C1A9u,0x5DEB8124u,0xC8537E11u})kernel.bind("sceFatfs_driver",nid,"sceFatfs_driver",[this]{kernel_.result(0);});
        for(const auto nid:{0x8411F4EDu,0x9065E889u,0x8FB8591Du})kernel.bind("sceEFlash_driver",nid,"sceEFlash_driver",[this]{kernel_.result(0);});
        kernel.bind("sceEFlash_driver",0x966AB475,"sceEFlash_driver_966AB475",[this]{kernel_.result(format_volume(internal_storage_));});
    }
    kernel.device_permission=[this](const std::string& device,unsigned command){return boot_permission(device,command);};
    kernel.bind("sceUtility",0x8874DBE0,"sceUtilitySavedataGetStatus",[this]{
        if(forward(&SavedataFirmware::status))return;
        kernel_.result(savedata_status_);
        if(savedata_status_==1)savedata_status_=2;
        else if(savedata_status_==4){savedata_status_=0;savedata_request_=0;}
    });
    kernel.bind("sceUtility",0x50C4CD57,"sceUtilitySavedataInitStart",[this]{
        if(forward(&SavedataFirmware::init))return;
        if(savedata_status_){kernel_.result(0x80110001);return;}
        const auto request=kernel_.arg(0);
        auto& memory=kernel_.memory;
        if(!memory.contains(request,4)||(request&3)){kernel_.result(0x80110002);return;}
        const auto size=memory.load32(request);
        if((size!=1480&&size!=1500&&size!=1536)||!memory.contains(request,size)){kernel_.result(0x80110004);return;}
        const auto mode=memory.load32(request+48);
        if(mode!=0&&mode!=1&&mode!=4&&mode!=5&&mode!=8)throw psprecomp::Error("Unsupported savedata mode "+std::to_string(mode));
        savedata_size_=size;savedata_mode_=mode;
        savedata_request_=request;savedata_status_=1;kernel_.result(0);
    });
    kernel.bind("sceUtility",0xD4B95FFB,"sceUtilitySavedataUpdate",[this]{
        if(forward(&SavedataFirmware::update))return;
        if(savedata_status_!=2){kernel_.result(0x80110001);return;}
        const auto result=update_savedata();
        if(std::getenv("PSP_NATIVE_TRACE_SAVEDATA"))
            std::cout<<"Savedata: mode="<<savedata_mode_<<" size="<<savedata_size_
                     <<" result="<<psprecomp::hex32(result)<<'\n';
        kernel_.memory.store32(savedata_request_+28,result);savedata_status_=3;kernel_.result(0);
    });
    kernel.bind("sceUtility",0x9790B33C,"sceUtilitySavedataShutdownStart",[this]{
        if(forward(&SavedataFirmware::shutdown))return;
        if(savedata_status_!=3){kernel_.result(0x80110001);return;}
        savedata_status_=4;kernel_.result(0);
    });
    if(content_&&content_->container()!="iso9660")throw psprecomp::Error("UMD mount requires an inspected ISO9660 image");
    for(std::size_t i=0;content_&&i<content_->entries().size();++i) {
        if(!paths_.emplace(fold(content_->entries()[i].path),i).second)throw psprecomp::Error("Ambiguous case-insensitive disc path");
    }
    auto bind=[&](unsigned nid,const char* name,std::function<void()> function){kernel.bind("IoFileMgrForUser",nid,name,std::move(function));};
    kernel.bind("StdioForUser",0x172D316E,"sceKernelStdin",[this]{kernel_.result(0);});
    kernel.bind("StdioForUser",0xA6BAB2E9,"sceKernelStdout",[this]{kernel_.result(1);});
    kernel.bind("StdioForUser",0xF78BA90A,"sceKernelStderr",[this]{kernel_.result(2);});
    bind(0x109F50BC,"sceIoOpen",[this]{kernel_.result(open(kernel_.memory.read_c_string(kernel_.arg(0),1024),kernel_.arg(1)));});
    // vshmain+0x1053C repairs corrupted settings: it detaches the flash volumes, formats flash1 and flash2 and attaches
    // them again. The runtime serves each volume from its folder in between.
    for(const auto [nid,name]:{std::pair{0x6D08A871u,"sceIoUnassign"},std::pair{0xB2A628C1u,"sceIoAssign"}})bind(nid,name,[this]{
        const auto device=fold(kernel_.memory.read_c_string(kernel_.arg(0),128));
        if(device!="FLASH0:"&&device!="FLASH1:"&&device!="FLASH2:"&&device!="FLASH3:")throw psprecomp::Error("Unsupported volume assignment "+device);
        kernel_.result(0);
    });
    kernel.bind("sceLFatFs_driver",0xF1FBA85F,"sceLFatFs_driver_F1FBA85F",[this]{kernel_.result(0);});  // the formatter's version
    bind(0x55F4717D,"sceIoChdir",[this]{kernel_.result(change_directory(kernel_.memory.read_c_string(kernel_.arg(0),1024)));});
    bind(0xACE946E8,"sceIoGetstat",[this]{
        if(!kernel_.memory.contains(kernel_.arg(0),1)){kernel_.result(0x8001000e);return;}
        kernel_.result(stat(kernel_.memory.read_c_string(kernel_.arg(0),1024),kernel_.arg(1)));
    });
    bind(0x63632449,"sceIoIoctl",[this]{kernel_.result(ioctl(kernel_.arg(0),kernel_.arg(1),kernel_.arg(2),kernel_.arg(3)));});
    bind(0xB293727F,"sceIoChangeAsyncPriority",[this]{
        const auto fd=kernel_.arg(0);const auto priority=static_cast<int>(kernel_.arg(1));
        if(priority!=-1&&(priority<8||priority>119)){kernel_.result(0x80020193);return;}
        if(fd==UINT32_MAX){default_async_priority_=priority;kernel_.result(0);return;}
        auto it=files_.find(fd);if(it==files_.end()){kernel_.result(bad_fd);return;}auto& file=it->second;file.priority=priority;
        if(priority!=-1)file.request_priority=static_cast<unsigned>(priority);
        else if(file.order&&kernel_.compiled_sdk<0x04020000){file.inherited_priority=kernel_.current_priority();file.request_priority=*file.inherited_priority;}
        kernel_.result(0);
    });
    bind(0x6A638D83,"sceIoRead",[this]{
        const auto fd=kernel_.arg(0),address=kernel_.arg(1),size=kernel_.arg(2);const auto it=files_.find(fd);
        if(it!=files_.end()&&it->second.busy()){kernel_.result(async_busy);return;}
        // umd9660 waits for the drive's transfer, so the caller sleeps and lower-priority threads run meanwhile
        // (GTA: Vice City Stories stores its request handle only after its higher-priority reader is asleep).
        // Modelled at the drive's 11 Mbit/s transfer rate; seek time is not modelled.
        if(it!=files_.end()&&content_&&it->second.source&&!it->second.host_read&&!it->second.flash1_access
           &&kernel_.interrupts_enabled&&kernel_.dispatch_enabled()){
            const auto& file=it->second;const auto length=file.length();
            const auto count=std::min<std::uint64_t>(size,file.position>=length?0:length-file.position);
            if(count&&kernel_.memory.contains(address,static_cast<unsigned>(count))){
                const auto due=kernel_.now()+(count*8+10)/11;
                kernel_.wait_device([this,fd,address,size,due]()->std::optional<unsigned>{
                    if(kernel_.now()<due)return {};return static_cast<unsigned>(read(fd,address,size));});
                return;
            }
        }
        kernel_.result(read(fd,address,size));
    });
    bind(0x810C4BC3,"sceIoClose",[this]{
        auto it=files_.find(kernel_.arg(0));
        if(it==files_.end()){kernel_.result(bad_fd);return;}
        if(it->second.busy()){kernel_.result(async_busy);return;}
        bool ok=true;
        // Commit closed writers here so a later device sync covers them too.
        if(auto* stream=it->second.host_write.release()){
            ok=it->second.flash1_access==1||sync_writer(stream);
            if(std::fclose(stream))ok=false;
        }
        files_.erase(it);kernel_.result(ok?0:0x80010005);
    });
    bind(0xB8A740F4,"sceIoChstat",[this]{
        const auto s=kernel_.arg(1);auto& mem=kernel_.memory;
        if(!mem.contains(s,64)||!mem.contains(kernel_.arg(0),1)){kernel_.result(0x8001000e);return;}
        const auto name=absolute_path(mem.read_c_string(kernel_.arg(0),1024));
        const auto device=fold(name.substr(0,name.find(':')));
        if(!fat_volume(device)){kernel_.result(unwritable(device));return;}
        // SCE_CST_MODE (1): FAT keeps only a read-only attribute, so a mode of the entry's own type that
        // keeps the owner write bit leaves it writable, as host_stat reports it; making it read-only is
        // not supported. SCE_CST_MT (0x20) sets the modification time. Host permissions never change.
        const auto mask=kernel_.arg(2),mode=mem.load32(s);
        auto unsupported=[&]{throw psprecomp::Error("Unsupported sceIoChstat mask="+psprecomp::hex32(mask)+" mode="+psprecomp::hex32(mode));};
        if(!mask||(mask&~0x21u))unsupported();
        const auto path=memory_stick_path(name);
        std::error_code ec;
        const bool directory=std::filesystem::is_directory(path,ec),file=!directory&&std::filesystem::is_regular_file(path,ec);
        if(!directory&&!file){kernel_.result(not_found);return;}
        if((mask&1)&&(mode&0xf000)!=(directory?0x1000u:0x2000u))unsupported();
        if((mask&1)&&!(mode&0x80))unsupported();
        if(!(mask&0x20)){kernel_.result(0);return;}
        const auto t=s+48;
        std::tm local{};
        local.tm_year=mem.load16(t)-1900;local.tm_mon=mem.load16(t+2)-1;
        local.tm_mday=mem.load16(t+4);local.tm_hour=mem.load16(t+6);
        local.tm_min=mem.load16(t+8);local.tm_sec=mem.load16(t+10);local.tm_isdst=-1;
        const auto us=mem.load32(t+12);
        const auto seconds=std::mktime(&local);
        if(seconds==std::time_t(-1)||us>=1000000||local.tm_year+1900!=mem.load16(t)||
           local.tm_mon+1!=mem.load16(t+2)||local.tm_mday!=mem.load16(t+4)||
           local.tm_hour!=mem.load16(t+6)||local.tm_min!=mem.load16(t+8)||local.tm_sec!=mem.load16(t+10)){
            kernel_.result(invalid);return;
        }
#ifdef _WIN32
        const auto when=std::chrono::system_clock::from_time_t(seconds)+std::chrono::microseconds(us);
        std::filesystem::last_write_time(path,std::chrono::clock_cast<std::chrono::file_clock>(when),ec);
        kernel_.result(ec?0x8001000d:0);
#else
        const timespec times[]={{0,UTIME_OMIT},{seconds,long(us)*1000}};
        kernel_.result(utimensat(AT_FDCWD,path.c_str(),times,AT_SYMLINK_NOFOLLOW)?0x8001000d:0);
#endif
    });
    bind(0xAB96437F,"sceIoSync",[this]{
        const auto device=fold(kernel_.memory.read_c_string(kernel_.arg(0),1024));
        const auto flags=kernel_.arg(1);
        // savedata_utility requests a synchronous barrier with ("ms0", 0x10).
        if(!fat_volume(device)||(flags!=0&&flags!=0x10))
            throw psprecomp::Error("Unsupported sceIoSync "+device+" flags="+std::to_string(kernel_.arg(1)));
        for(auto& [id,file]:files_)if(file.host_write&&!sync_writer(file.host_write.get())){
            kernel_.result(0x80010005);return;
        }
        kernel_.result(0);
    });
    bind(0x89AA9906,"sceIoOpenAsync",[this]{
        const auto name=absolute_path(kernel_.memory.read_c_string(kernel_.arg(0),1024));const auto flags=kernel_.arg(1);
        if(files_.size()+directories_.size()>=1024){kernel_.result(0x80010018);return;}
        const auto fd=next_fd_++;auto& file=files_[fd];
        file.priority=default_async_priority_;
        start_async(fd,[this,fd,name,flags]{const auto result=open(name,flags,fd);if(result<0)files_.at(fd).retire=true;return result;});kernel_.result(fd);
    });
    bind(0xA0B5A7C2,"sceIoReadAsync",[this]{const auto fd=kernel_.arg(0),address=kernel_.arg(1),size=kernel_.arg(2);kernel_.result(start_async(fd,[this,fd,address,size]{return read(fd,address,size);}));});
    bind(0x0FACAB19,"sceIoWriteAsync",[this]{const auto fd=kernel_.arg(0),address=kernel_.arg(1),size=kernel_.arg(2);kernel_.result(start_async(fd,[this,fd,address,size]{return write(fd,address,size);}));});
    bind(0xFF5940B6,"sceIoCloseAsync",[this]{const auto fd=kernel_.arg(0);kernel_.result(start_async(fd,[]{return 0;},true));});
    bind(0x71B19E77,"sceIoLseekAsync",[this]{
        const auto fd=kernel_.arg(0),whence=kernel_.arg(4);const auto offset=std::uint64_t(kernel_.arg(2))|(std::uint64_t(kernel_.arg(3))<<32);
        kernel_.result(start_async(fd,[this,fd,offset,whence]{return seek(fd,static_cast<std::int64_t>(offset),whence);}));
    });
    bind(0xE23EEC33,"sceIoWaitAsync",[this]{wait_async(kernel_.arg(0),kernel_.arg(1),false,false);});
    bind(0x35DBD746,"sceIoWaitAsyncCB",[this]{wait_async(kernel_.arg(0),kernel_.arg(1),false,true);});
    bind(0x3251EA56,"sceIoPollAsync",[this]{wait_async(kernel_.arg(0),kernel_.arg(1),true,false);});
    bind(0x06A70004,"sceIoMkdir",[this]{
        const auto name=absolute_path(kernel_.memory.read_c_string(kernel_.arg(0),1024));
        const auto device=fold(name.substr(0,name.find(':')));
        // flash1 is a writable FAT partition (its console-local overlay); flash0 is mounted read-only.
        const bool flash1=device=="FLASH1"&&!flash1_root_.empty();
        if(!fat_volume(device)&&!flash1){kernel_.result(unwritable(device));return;}
        const auto path=flash1?mounted_path(name):memory_stick_path(name);
        std::error_code ec;
        if(std::filesystem::create_directory(path,ec)){kernel_.result(0);return;}
        if(!ec||ec==std::errc::file_exists){kernel_.result(0x80010011);return;}
        if(ec==std::errc::no_such_file_or_directory){kernel_.result(not_found);return;}
        kernel_.result(ec==std::errc::no_space_on_device?0x8001001c:0x8001000d);
    });
    bind(0x779103A0,"sceIoRename",[this]{
        const auto source=absolute_path(kernel_.memory.read_c_string(kernel_.arg(0),1024));
        auto target=kernel_.memory.read_c_string(kernel_.arg(1),1024);
        std::replace(target.begin(),target.end(),'\\','/');
        const auto device=fold(source.substr(0,source.find(':')));
        if(!fat_volume(device)){kernel_.result(unwritable(device));return;}
        if(target.find(':')!=target.npos&&fold(target.substr(0,target.find(':')))!=device){
            kernel_.result(0x80020322);return;
        }
        const auto leaf=target.substr(target.find_last_of("/:")+1);
        if(leaf.empty()||leaf=="."||leaf==".."||source.find_first_of("*?")!=source.npos||
           target.find_first_of("*?")!=target.npos){kernel_.result(invalid);return;}
        const auto from=memory_stick_path(source);
        if(from==*fat_volume(device)){kernel_.result(invalid);return;}
        // PSP FAT renames within the source directory, even with an absolute destination.
        const auto to=memory_stick_path(source.substr(0,source.find_last_of("/:")+1)+leaf);
        if(to.parent_path()!=from.parent_path()){kernel_.result(invalid);return;}
        kernel_.result(move_new(from,to));
    });
    // The writable volumes: the Memory Stick and flash1 (its console-local overlay). flash0 is mounted read-only.
    const auto writable=[this](const std::string& name)->std::optional<std::filesystem::path>{
        const auto device=fold(name.substr(0,name.find(':')));
        if(fat_volume(device))return memory_stick_path(name);
        if(device=="FLASH1"){
            if(flash1_root_.empty()){kernel_.result(0x80020321);return {};}
            return mounted_path(name);
        }
        kernel_.result(unwritable(device));return {};
    };
    bind(0xF27A9C51,"sceIoRemove",[this,writable]{
        const auto path=writable(absolute_path(kernel_.memory.read_c_string(kernel_.arg(0),1024)));
        if(!path)return;
        std::error_code ec;
        if(std::filesystem::is_directory(*path,ec)){kernel_.result(0x80010015);return;}
        if(!std::filesystem::is_regular_file(*path,ec)){kernel_.result(not_found);return;}
        kernel_.result(std::filesystem::remove(*path,ec)&&!ec?0:0x8001000d);
    });
    bind(0x1117C65F,"sceIoRmdir",[this,writable]{
        const auto path=writable(absolute_path(kernel_.memory.read_c_string(kernel_.arg(0),1024)));
        if(!path)return;
        std::error_code ec;
        if(*path==memory_stick_||*path==internal_storage_||*path==flash1_root_){kernel_.result(invalid);return;}
        if(!std::filesystem::exists(*path,ec)){kernel_.result(not_found);return;}
        if(!std::filesystem::is_directory(*path,ec)){kernel_.result(0x80010014);return;}
        // Only an empty directory goes; its entries are never removed with it.
        if(!std::filesystem::is_empty(*path,ec)||ec){kernel_.result(ec?0x8001000d:0x8001005a);return;}
        kernel_.result(std::filesystem::remove(*path,ec)&&!ec?0:0x8001000d);
    });
    bind(0xB29DDF9C,"sceIoDopen",[this]{kernel_.result(directory_open(kernel_.memory.read_c_string(kernel_.arg(0),1024)));});
    bind(0xE3EB004C,"sceIoDread",[this]{kernel_.result(directory_read(kernel_.arg(0),kernel_.arg(1)));});
    bind(0xEB092469,"sceIoDclose",[this]{kernel_.result(directories_.erase(kernel_.arg(0))?0:bad_fd);});
    bind(0x54F5FB11,"sceIoDevctl",[this]{control();});
    kernel.bind("IoFileMgrForKernel",0x54F5FB11,"sceIoDevctl",[this]{control();});
    bind(0x27EB27B8,"sceIoLseek",[this]{
        const auto it=files_.find(kernel_.arg(0));if(it!=files_.end()&&it->second.busy()){kernel_.result(async_busy);return;}
        const auto offset=std::uint64_t(kernel_.arg(2))|(std::uint64_t(kernel_.arg(3))<<32);
        kernel_.result(seek(kernel_.arg(0),static_cast<std::int64_t>(offset),kernel_.arg(4)));
    });
    bind(0x68963324,"sceIoLseek32",[this]{kernel_.result(seek(kernel_.arg(0),static_cast<std::int32_t>(kernel_.arg(1)),kernel_.arg(2)));});
    bind(0x42EC03AC,"sceIoWrite",[this]{
        const auto fd=kernel_.arg(0),size=kernel_.arg(2);
        if(fd!=1&&fd!=2){
            const auto it=files_.find(fd);
            kernel_.result(it!=files_.end()&&it->second.busy()?async_busy:write(fd,kernel_.arg(1),size));return;
        }
        if(size>4096)throw psprecomp::Error("Guest console write exceeds diagnostic budget");
        std::array<std::uint8_t,4096> bytes{};kernel_.memory.copy_out(kernel_.arg(1),std::span(bytes).first(size));
        (fd==1?std::cout:std::cerr).write(reinterpret_cast<const char*>(bytes.data()),size);kernel_.result(size);
    });
}
const std::filesystem::path* StorageServices::fat_volume(std::string device) const {
    if(device.ends_with(':'))device.pop_back();
    return device=="MS0"||device=="FATMS0"?&memory_stick_:!internal_storage_.empty()&&(device=="EF0"||device=="FATEF0")?&internal_storage_:nullptr;
}
std::filesystem::path StorageServices::memory_stick_path(std::string name) const {
    name=absolute_path(std::move(name));
    const auto device=fold(name.substr(0,name.find(':')));
    if(!fat_volume(device))throw psprecomp::Error("Expected Memory Stick path");
    return mounted_path(name);
}
std::filesystem::path StorageServices::mounted_path(const std::string& name) const {
    const auto colon=name.find(':');const auto device=fold(name.substr(0,colon));
    const auto* volume=fat_volume(device);
    if(!volume&&(device!="FLASH0"||flash_root_.empty())&&(device!="FLASH1"||flash1_root_.empty()))
        throw psprecomp::Error("Unimplemented filesystem device in directory request");
    std::vector<std::string> parts;
    for(std::size_t at=colon+1;at<name.size();) {
        const auto next=name.find('/',at),length=next==name.npos?name.size()-at:next-at;auto part=name.substr(at,length);
        if(part==".."){if(!parts.empty())parts.pop_back();}
        else if(!part.empty()&&part!=".") {
            if(part.find_first_of(":<>\"|?*")!=part.npos||part.back()=='.'||part.back()==' '||std::any_of(part.begin(),part.end(),[](unsigned char c){return c<32;}))throw psprecomp::Error("Unsafe Memory Stick path component");
            const auto stem=fold(part.substr(0,part.find('.')));
            if(stem=="CON"||stem=="PRN"||stem=="AUX"||stem=="NUL"||(stem.size()==4&&(stem.starts_with("COM")||stem.starts_with("LPT"))&&stem[3]>='0'&&stem[3]<='9'))throw psprecomp::Error("Reserved host device in Memory Stick path");
            parts.push_back(std::move(part));
        }
        if(next==name.npos)break;at=next+1;
    }
    auto result=device=="FLASH0"?flash_root_:device=="FLASH1"?flash1_root_:*volume;
    auto check=[](const std::filesystem::path& p){
#ifdef _WIN32
        const auto attr=GetFileAttributesW(p.c_str());if(attr!=INVALID_FILE_ATTRIBUTES&&(attr&FILE_ATTRIBUTE_REPARSE_POINT))throw psprecomp::Error("Memory Stick reparse points are not allowed");
#else
        if(std::filesystem::is_symlink(std::filesystem::symlink_status(p)))throw psprecomp::Error("Memory Stick symlinks are not allowed");
#endif
    };
    check(result);
    for(const auto& part:parts) {
        auto actual=std::filesystem::path(part);bool matched=false;
        if(std::filesystem::is_directory(result))for(const auto& entry:std::filesystem::directory_iterator(result))if(fold(entry.path().filename().string())==fold(part)) {
            if(matched)throw psprecomp::Error("Ambiguous case-insensitive Memory Stick path");actual=entry.path().filename();matched=true;
        }
        result/=actual;check(result);
    }
    return result;
}
std::int64_t StorageServices::change_directory(std::string value) {
    value=absolute_path(std::move(value));const auto device=fold(value.substr(0,value.find(':')));
    if(device=="DISC0") {
        if(!content_)return std::int32_t(0x80010013);
        const auto normalized=path(value);
        if(!content_->has_directory(normalized))return paths_.contains(normalized)?std::int32_t(0x80010014):not_found;
        kernel_.working_directory()="disc0:/"+normalized+(normalized.empty()?"":"/");return 0;
    }
    if(const auto* volume=fat_volume(device)) {
        const auto directory=memory_stick_path(value);
        if(!std::filesystem::exists(directory))return not_found;
        if(!std::filesystem::is_directory(directory))return std::int32_t(0x80010014);
        auto relative=directory.lexically_relative(*volume).generic_string();if(relative==".")relative.clear();
        kernel_.working_directory()=(volume==&memory_stick_?"ms0:/":"ef0:/")+relative+(relative.empty()?"":"/");return 0;
    }
    return std::int32_t(0x80010013);
}
std::int64_t StorageServices::directory_open(const std::string& name) {
    const auto absolute=absolute_path(name);const auto device=fold(absolute.substr(0,absolute.find(':')));
    if(device=="DISC0") {
        if(!content_)return std::int32_t(0x80010013);
        const auto normalized=path(absolute);
        if(!content_->has_directory(normalized))return paths_.contains(normalized)?std::int32_t(0x80010014):not_found;
        if(directories_.size()+files_.size()>=1024)return std::int32_t(0x80010018);
        const auto fd=next_fd_++;auto& directory=directories_[fd];directory.umd=true;directory.disc=content_->directory_entries(normalized);return fd;
    }
    const auto directory=memory_stick_path(name);
    if(!std::filesystem::exists(directory))return not_found;
    if(!std::filesystem::is_directory(directory))return std::int32_t(0x80010014);
    if(directories_.size()+files_.size()>=1024)return std::int32_t(0x80010018);
    std::vector<std::filesystem::path> entries;
    for(const auto& entry:std::filesystem::directory_iterator(directory)) {
        if(entry.path().filename().string().size()>255)throw psprecomp::Error("Memory Stick filename exceeds PSP directory-entry capacity");
        entries.push_back(entry.path());
        if(entries.size()>65536)throw psprecomp::Error("Memory Stick directory exceeds bounded snapshot capacity");
    }
    std::sort(entries.begin(),entries.end());const auto fd=next_fd_++;directories_[fd].files=std::move(entries);return fd;
}
static std::vector<std::string> fat_aliases(const std::vector<std::filesystem::path>& files){
    std::set<std::string> used;
    std::map<std::string,unsigned> next;
    std::vector<std::string> aliases;
    for(const auto& file:files)used.insert(file.filename().string());
    for(const auto& file:files){
        const auto name=file.filename().string();
        auto dot=name.rfind('.');
        if(dot==0)dot=name.npos;
        auto clean=[](std::string part){
            std::string result;
            for(unsigned char c:fold(part)){
                if(c==' '||c=='.')continue;
                if(c>=128)throw psprecomp::Error("Unsupported non-ASCII FAT alias");
                result+=std::string_view("+,;=[]").find(c)==std::string_view::npos?char(c):'_';
            }
            return result;
        };
        auto stem=clean(name.substr(0,dot));
        auto ext=dot==name.npos?std::string{}:"."+clean(name.substr(dot+1)).substr(0,3);
        if(stem.empty())stem="_";
        if(stem.size()<=8&&stem+ext==name){aliases.push_back(name);continue;}
        auto& n=next[stem.substr(0,6)+ext];
        for(;;){
            auto tail="~"+std::to_string(++n);
            auto alias=stem.substr(0,8-tail.size())+tail+ext;
            if(used.insert(alias).second){aliases.push_back(alias);break;}
        }
    }
    return aliases;
}
std::int64_t StorageServices::directory_read(unsigned fd,unsigned output) {
    auto it=directories_.find(fd);if(it==directories_.end())return bad_fd;
    if(!kernel_.memory.contains(output,352))return std::int32_t(0x8001000e);
    auto& listing=it->second;auto& entries=listing.files;auto& index=listing.index;
    if(index==(listing.umd?listing.disc.size():entries.size()))return 0;
    if(listing.umd) {
        const auto& entry=listing.disc[index];const auto name=entry.path.substr(entry.path.find_last_of('/')+1);
        if(name.size()>255)throw psprecomp::Error("UMD directory name exceeds PSP directory-entry capacity");
        disc_stat(entry,output);kernel_.memory.zero(output+88,256);
        kernel_.memory.copy_in(output+88,std::span(reinterpret_cast<const std::uint8_t*>(name.data()),name.size()));++index;return 1;
    }
    // d_private selects a FAT name extension; the UMD driver leaves this reserved field alone.
    auto& mem=kernel_.memory;
    const auto extra=mem.load32(output+344);
    const bool modern=kernel_.compiled_sdk>=0x03080000;
    const auto& p=entries[index];
    const auto name=p.filename().string();
    if(extra){
        if(!mem.contains(extra,modern?1044:unsigned(14+name.size())))return std::int32_t(0x8001000e);
        if(modern&&mem.load32(extra)!=1044)throw psprecomp::Error("Unsupported FAT private entry size");
        if(listing.short_names.empty())listing.short_names=fat_aliases(entries);
    }
    const auto result=host_stat(p,output);if(result<0)return result;kernel_.memory.zero(output+88,256);
    auto put=[&](unsigned at,const std::string& value){
        mem.copy_in(at,{reinterpret_cast<const std::uint8_t*>(value.c_str()),value.size()+1});
    };
    put(output+88,name);
    if(extra){
        put(extra+(modern?4:0),listing.short_names[index]);
        put(extra+(modern?20:13),name);
    }
    ++index;return 1;
}
std::int64_t StorageServices::stat(const std::string& name,unsigned output) {
    if(!kernel_.memory.contains(output,88))return std::int32_t(0x8001000e);
    if(name.empty())return not_found;
    const auto absolute=absolute_path(name);const auto device=fold(absolute.substr(0,absolute.find(':')));
    if(device=="DISC0") {
        if(!content_)return std::int32_t(0x80010013);
        const auto* entry=content_->find_entry(path(absolute));if(!entry)return not_found;
        disc_stat(*entry,output);return 0;
    }
    if(device=="FLASH3")return flash3_file(absolute);
    if((device=="EF0"||device=="FATEF0")&&!fat_volume(device))return unwritable(device);
    if((device=="FLASH0"&&flash_root_.empty())||(device=="FLASH1"&&flash1_root_.empty()))return not_found;
    return host_stat(mounted_path(absolute),output);
}
void StorageServices::disc_stat(const Entry& entry,unsigned output) {
    kernel_.memory.zero(output,64);
    kernel_.memory.store32(output,(entry.directory?0x1000:0x2000)|0555);kernel_.memory.store32(output+4,entry.directory?0x10:0x20);
    kernel_.memory.store32(output+8,static_cast<unsigned>(entry.size));kernel_.memory.store32(output+12,static_cast<unsigned>(entry.size>>32));
    if(entry.recorded_time[1])for(const auto offset:{16u,32u,48u}) {
        kernel_.memory.store16(output+offset,1900+entry.recorded_time[0]);
        for(unsigned i=1;i<6;++i)kernel_.memory.store16(output+offset+2*i,entry.recorded_time[i]);
    }
    kernel_.memory.store32(output+64,static_cast<unsigned>(entry.offset/2048));
}
std::int64_t StorageServices::host_stat(const std::filesystem::path& p,unsigned output) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if(!GetFileAttributesExW(p.c_str(),GetFileExInfoStandard,&info))return not_found;
    if(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)throw psprecomp::Error("Memory Stick directory contains a reparse point");
    const bool directory=info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY;
    const auto size=(std::uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    kernel_.memory.zero(output,64);kernel_.memory.store32(output,(directory?0x1000:0x2000)|0777);kernel_.memory.store32(output+4,directory?0x10:0x20);
    kernel_.memory.store32(output+8,static_cast<unsigned>(size));kernel_.memory.store32(output+12,static_cast<unsigned>(size>>32));
    auto time=[&](const FILETIME& file,unsigned offset){SYSTEMTIME utc{},local{};if(!FileTimeToSystemTime(&file,&utc)||!SystemTimeToTzSpecificLocalTime(nullptr,&utc,&local))throw psprecomp::Error("Cannot convert Memory Stick timestamp");const unsigned values[]={local.wYear,local.wMonth,local.wDay,local.wHour,local.wMinute,local.wSecond};for(unsigned i=0;i<6;++i)kernel_.memory.store16(output+offset+2*i,values[i]);kernel_.memory.store32(output+offset+12,local.wMilliseconds*1000);};
    time(info.ftCreationTime,16);time(info.ftLastAccessTime,32);time(info.ftLastWriteTime,48);
#else
    struct stat info{};
    if(lstat(p.c_str(),&info)!=0)return not_found;
    if(S_ISLNK(info.st_mode))throw psprecomp::Error("Memory Stick directory contains a symlink");
    const bool directory=S_ISDIR(info.st_mode);
    const auto size=static_cast<std::uint64_t>(info.st_size);
#ifdef __APPLE__
    const timespec created=info.st_birthtimespec,accessed=info.st_atimespec,written=info.st_mtimespec;
#else
    const timespec accessed=info.st_atim,written=info.st_mtim;timespec created=written;
    // shortcut: a filesystem that stores no birth time reports the last write as creation; statx reads it where stored.
    struct statx extended{};
    if(statx(AT_FDCWD,p.c_str(),AT_SYMLINK_NOFOLLOW,STATX_BTIME,&extended)==0&&(extended.stx_mask&STATX_BTIME))
        created={static_cast<time_t>(extended.stx_btime.tv_sec),static_cast<long>(extended.stx_btime.tv_nsec)};
#endif
    kernel_.memory.zero(output,64);kernel_.memory.store32(output,(directory?0x1000:0x2000)|0777);kernel_.memory.store32(output+4,directory?0x10:0x20);
    kernel_.memory.store32(output+8,static_cast<unsigned>(size));kernel_.memory.store32(output+12,static_cast<unsigned>(size>>32));
    auto time=[&](const timespec& value,unsigned offset){tm local{};if(!localtime_r(&value.tv_sec,&local))throw psprecomp::Error("Cannot convert Memory Stick timestamp");const unsigned values[]={unsigned(local.tm_year+1900),unsigned(local.tm_mon+1),unsigned(local.tm_mday),unsigned(local.tm_hour),unsigned(local.tm_min),unsigned(local.tm_sec)};for(unsigned i=0;i<6;++i)kernel_.memory.store16(output+offset+2*i,values[i]);kernel_.memory.store32(output+offset+12,static_cast<unsigned>(value.tv_nsec/1000));};
    time(created,16);time(accessed,32);time(written,48);
#endif
    return 0;
}
std::int64_t StorageServices::write(unsigned fd,unsigned address,unsigned size) {
    const auto it=files_.find(fd);if(it==files_.end())return bad_fd;
    auto& file=it->second;
    // A new file system: the folder behind flash1: starts empty, and the sectors themselves are not kept. Nothing
    // is ever stored on the other partitions.
    if(file.flash_partition){
        if(size&&!kernel_.memory.contains(address,size))return 0x8001000e;
        if(!file.position&&size&&*file.flash_partition==1)if(const auto error=format_volume(flash1_root_))return error;
        file.position+=size;return size;
    }
    if(!file.host_write||file.flash1_access==1)return file.flash1_access?bad_fd:read_only;
    if(file.flash1_access){
        if(file.append)file.position=static_cast<std::uint64_t>(flash1_size(file));
#ifdef _WIN32
        if(_fseeki64(file.host_write.get(),static_cast<std::int64_t>(file.position),SEEK_SET))return 0x80010005;
#else
        if(fseeko(file.host_write.get(),static_cast<off_t>(file.position),SEEK_SET))return 0x80010005;
#endif
    }
    if(size&&!kernel_.memory.contains(address,size))return 0x8001000e;
    std::array<std::uint8_t,16384> bytes{};
    unsigned written=0;
    while(written<size){
        const auto chunk=std::span(bytes).first(std::min<unsigned>(bytes.size(),size-written));
        kernel_.memory.copy_out(address+written,chunk);
        const auto n=std::fwrite(chunk.data(),1,chunk.size(),file.host_write.get());
        written+=unsigned(n);
        if(n!=chunk.size())break;
    }
    file.position+=written;
    if(std::fflush(file.host_write.get())||(size&&!written))return errno==ENOSPC?0x8001001c:0x80010005;
    return written;
}
std::int64_t StorageServices::start_async(unsigned fd,std::function<std::int64_t()> operation,bool retire) {
    auto it=files_.find(fd);if(it==files_.end())return bad_fd;
    if(it->second.busy())return async_busy;
    auto& file=it->second;
    if(file.priority<0&&(kernel_.compiled_sdk>=0x04020000||!file.inherited_priority))file.inherited_priority=kernel_.current_priority();
    file.request_priority=file.priority<0?*file.inherited_priority:static_cast<unsigned>(file.priority);
    file.order=++io_order_;file.operation=std::move(operation);file.retire=retire;return 0;
}
void StorageServices::pump() {
    // shortcut: completion follows host I/O, without calibrated UMD seek/transfer latency.
    File* next=nullptr;
    for(auto& [fd,file]:files_)if(file.operation&&kernel_.can_run_io(file.request_priority)
       &&(!next||std::pair(file.request_priority,file.order)<std::pair(next->request_priority,next->order)))next=&file;
    if(next){auto operation=std::move(next->operation);next->operation={};next->result=operation();}
}
void StorageServices::wait_async(unsigned fd,unsigned output,bool poll,bool callbacks) {
    if(!files_.contains(fd)){kernel_.result(bad_fd);return;}
    if((output&3)||!kernel_.memory.contains(output,8)){kernel_.result(0x800200d3);return;}
    auto complete=[this,fd,output]()->std::optional<unsigned>{
        auto it=files_.find(fd);if(it==files_.end())return static_cast<unsigned>(bad_fd);
        auto& file=it->second;if(file.operation)return {};
        if(!file.result)return static_cast<unsigned>(no_async);
        const auto value=static_cast<std::uint64_t>(*file.result);
        kernel_.memory.store32(output,static_cast<unsigned>(value));kernel_.memory.store32(output+4,static_cast<unsigned>(value>>32));
        if(file.retire)files_.erase(it);else file.result.reset();return 0;
    };
    if(poll){const auto result=complete();kernel_.result(result.value_or(1));}
    else kernel_.wait_device(std::move(complete),callbacks);
}
// umd9660+0xFC0 answers 0 to devctl 0x208810 and 0x208811 for a disc: LoadExec may boot from it. Other
// boot devices are not modelled yet.
std::int64_t StorageServices::boot_permission(const std::string& device,unsigned command) const {
    const auto name=fold(device);
    if((name=="DISC0:"||name=="DISC0:/")&&(command==0x208810||command==0x208811)){
        if(!content_)throw psprecomp::Error("LoadExec permission from an empty UMD drive is not modelled");
        return 0;
    }
    throw psprecomp::Error("Boot permission devctl "+psprecomp::hex32(command)+" on "+device+" is not modelled");
}
std::int32_t StorageServices::format_volume(const std::filesystem::path& root) {
    const auto on_volume=[&](const File& file){return &root==&flash1_root_?file.flash1_access&&!file.hibernation:file.volume==&root;};
    for(const auto& [fd,file]:files_)if(on_volume(file)&&file.busy())return std::int32_t(0x80010010);
    std::erase_if(files_,[&](const auto& entry){return on_volume(entry.second);});
    std::erase_if(directories_,[&](const auto& entry){
        if(entry.second.files.empty())return false;
        const auto relative=entry.second.files.front().lexically_relative(root);
        return !relative.empty()&&*relative.begin()!="..";
    });
    // The volume is a host folder with the player's files: the format empties it for the console and keeps
    // the previous contents beside it instead of deleting them.
    std::error_code ec;
    const auto folder=root.has_filename()?root:root.parent_path();
    if(!std::filesystem::is_empty(folder,ec)&&!ec){
        std::filesystem::path kept;
        for(unsigned i=1;kept.empty()||std::filesystem::exists(kept,ec);++i){kept=folder;kept+=".before-format-"+std::to_string(i);}
        std::filesystem::rename(folder,kept,ec);
        if(!ec){
            std::filesystem::create_directory(folder,ec);
            if(ec){std::error_code undo;std::filesystem::rename(kept,folder,undo);}
            else std::cout<<(&root==&memory_stick_?"Memory Stick":&root==&flash1_root_?"flash1":"Internal storage")<<" formatted; its previous contents are in "<<kept.filename().string()<<std::endl;
        }
    }
    if(&root!=&flash1_root_)for(const unsigned state:{2u,1u})for(const auto callback:&root==&memory_stick_?memory_stick_callbacks_:internal_storage_callbacks_)kernel_.notify(callback,state);
    return ec?std::int32_t(0x80010005):0;
}
void StorageServices::control() {
    const auto device=fold(kernel_.memory.read_c_string(kernel_.arg(0),128));
    const auto command=kernel_.arg(1),input=kernel_.arg(2),size=kernel_.arg(3);
    if(command==0x208810||command==0x208811){kernel_.result(boot_permission(device,command));return;}
    // iofilemgr: no driver has this name. Only the PSP Go (05g) registers its internal storage.
    if((device=="EF0:"||device=="FATEF0:")&&!fat_volume(device)){kernel_.result(0x80020321);return;}
    // lfatfs+0x3178 (flash1: aliases flashfat1:): 0x100 and 0x5802 write every dirty
    // FAT buffer back to flash.
    if((device=="FLASH1:"||device=="FLASH1:/"||device=="FLASHFAT1:"||device=="FLASHFAT1:/")&&(command==0x100||command==0x5802)){
        for(auto& [fd,file]:files_)
            if(file.flash1_access&&file.host_write&&std::fflush(file.host_write.get()))
                throw psprecomp::Error("flash1 flush failed");
        kernel_.result(0);return;
    }
    // umd9660+0x143C/+0x3E04 into umdman's sceUmdManGetDiscInfo (+0xA2D8/+0xB754): only the type word at
    // out+4 is written, 0 without a disc. The type is the drive's media class; a disc whose UMD_DATA.BIN
    // declares category G is a game disc, pspsdk's PSP_UMD_TYPE_GAME (0x10).
    if((device=="UMD0:"||device=="UMD0:/")&&command==0x01F20001){
        const auto out=kernel_.arg(4);
        if(!out||kernel_.arg(5)<8){kernel_.result(0x80010016);return;}
        if(!kernel_.memory.contains(out,8))throw psprecomp::Error("UMD disc info outside guest memory");
        unsigned type=0;
        if(content_){
            const auto* entry=content_->find_entry("UMD_DATA.BIN");
            if(!entry||entry->size<2)throw psprecomp::Error("UMD without UMD_DATA.BIN has no known media class");
            std::vector<std::uint8_t> data(std::min<std::uint64_t>(entry->size,256));
            data.resize(content_->read_entry(*entry,0,data));
            const std::string text(data.begin(),std::find(data.begin(),data.end(),std::uint8_t(0)));
            const auto bar=text.rfind('|');
            const auto category=bar==text.npos?std::string{}:text.substr(bar+1);
            if(category!="G")throw psprecomp::Error("UMD media class is not modelled for category '"+category+"'");
            type=0x10;
        }
        kernel_.memory.store32(out+4,type);kernel_.result(0);return;
    }
    // umd9660+0x4958 into umdman's sceUmdManValidateUMD (+0x49EC): the input words 1 and 2 are a media type
    // and region code chkreg accepted. umdman+0x2E1C/+0x2F48 answer 1 when one of the disc's (code, flags)
    // pairs has code == media type | region and flags bit 31 set, else 0.
    if((device=="UMD0:"||device=="UMD0:/")&&command==0x01E18030){
        if(!input||!content_){kernel_.result(0x80010016);return;}
        if(!kernel_.memory.contains(input,12))throw psprecomp::Error("UMD region validation input outside guest memory");
        if(!disc_regions_)disc_regions_=disc_region_pairs(*content_);
        const auto code=kernel_.memory.load32(input+4)|kernel_.memory.load32(input+8);
        kernel_.result(std::ranges::any_of(*disc_regions_,[code](const auto& pair){return pair.first==code&&(pair.second&0x80000000u);})?1:0);
        return;
    }
    if((device=="MSSTOR0P1:"||device=="MSSTOR0P1:/"||device=="MSSTOR0:"||device=="MSSTOR0:/")&&command==0x02125802){
        const auto out=kernel_.arg(4);
        if(!out||kernel_.arg(5)<4||!kernel_.memory.contains(out,4)){kernel_.result(0x80220183);return;}
        // msstor exposes only exceptional media states (0x10/11/40/41).
        if(!std::filesystem::is_directory(memory_stick_)){kernel_.result(not_found);return;}
        kernel_.memory.store32(out,0);kernel_.result(0);return;
    }
    if(device=="MSCMHC0:"&&command==0x02025806){
        const auto out=kernel_.arg(4);
        if(!out||kernel_.arg(5)<4||!kernel_.memory.contains(out,4)){kernel_.result(0x80220081);return;}
        std::error_code ec;
        kernel_.memory.store32(out,std::filesystem::is_directory(memory_stick_,ec)?1:2);
        kernel_.result(0);return;
    }
    // MSCMHC initializes this selector to 1.
    if(device=="MSCMHC0:"&&command==0x02015807){
        const auto out=kernel_.arg(4);
        if(input||!out||kernel_.arg(5)<4||!kernel_.memory.contains(out,4)){kernel_.result(0x80220081);return;}
        kernel_.memory.store32(out,1);kernel_.result(0);return;
    }
    // msstor+0xD72C/+0xD848: an event flag takes a slot and learns at once of an inserted card. A mounted folder
    // is never removed, so no later bits follow.
    if(device=="MSCMHC0:"&&command==0x0203d802){
        const auto out=kernel_.arg(4);
        if(!input||size<4||!out||kernel_.arg(5)<4||!kernel_.memory.contains(input,4)||!kernel_.memory.contains(out,4)){
            kernel_.result(0x80220081);return;}
        const auto event=kernel_.memory.load32(input);
        const auto slot=std::find(std::begin(controller_events_),std::end(controller_events_),0u);
        if(!kernel_.set_event(event,0)){kernel_.result(0x80220081);return;}
        if(slot==std::end(controller_events_)){kernel_.result(0x80220082);return;}
        *slot=event;
        std::error_code ec;
        if(std::filesystem::is_directory(memory_stick_,ec))kernel_.set_event(event,1);
        kernel_.memory.store32(out,static_cast<unsigned>(slot-std::begin(controller_events_)));kernel_.result(0);return;
    }
    if(device=="MSCMHC0:"&&command==0x0201d803){
        if(!input||size<4||!kernel_.memory.contains(input,4)){kernel_.result(0x80220081);return;}
        const auto slot=kernel_.memory.load32(input);
        if(slot>=std::size(controller_events_)||!kernel_.set_event(controller_events_[slot],0)){kernel_.result(0x80220081);return;}
        controller_events_[slot]=0;kernel_.result(0);return;
    }
    // msstor initializes four counters per controller. A mounted folder has
    // no physical card transitions. Keep the firmware's masked updates.
    if(device=="MSCMHC0:"&&command==0x0202580a){
        const auto out=kernel_.arg(4);
        if(!out||kernel_.arg(5)<16||!kernel_.memory.contains(out,16)){kernel_.result(0x80220081);return;}
        for(unsigned i=0;i<4;++i)kernel_.memory.store32(out+4*i,controller_counters_[i]);
        kernel_.result(0);return;
    }
    if(device=="MSCMHC0:"&&command==0x0201580b){
        if(!input||size<20||!kernel_.memory.contains(input,20)){kernel_.result(0x80220081);return;}
        const auto mask=kernel_.memory.load32(input+16);
        for(unsigned i=0;i<4;++i)if(mask&(0x80000000u|(1u<<i)))
            controller_counters_[i]=kernel_.memory.load32(input+4*i);
        kernel_.result(0);return;
    }
    // fatmsef takes the same commands for the PSP Go's internal storage.
    if(const auto* volume=fat_volume(device)) {
        auto& callbacks=volume==&memory_stick_?memory_stick_callbacks_:internal_storage_callbacks_;
        // fatms+0xBEDC: the volume writes back and rereads its cached state, as after USB mode. The folder has no
        // cache of its own beyond open host files.
        if(command==0x0240d81e) {
            for(auto& [fd,file]:files_)if(file.host_write&&std::fflush(file.host_write.get()))
                throw psprecomp::Error("Memory Stick flush failed");
            kernel_.result(0);return;
        }
        // fatms+0x6E80: formats the card, then remounts it (+0xB974): callbacks hear of a removal and an
        // insertion. The input word points at the format type, which a folder does not have.
        if(command==0x0241d813) {
            if(!input||!kernel_.memory.contains(input,4)||!kernel_.memory.contains(kernel_.memory.load32(input),1)){
                kernel_.result(0x80010016);return;}
            kernel_.result(format_volume(*volume));return;
        }
        // fatms+0x71F8: the long-name code page (impose selects it from the
        // system language); host names stay UTF-8 and FAT aliases ASCII-only.
        if(command==0x02425856) {
            if(!input||size!=4||!kernel_.memory.contains(input,4)){kernel_.result(std::int32_t(0x80010016));return;}
            fat_codepage_=kernel_.memory.load32(input);kernel_.result(0);return;
        }
        // fatms+0xC740: 1 while the FAT volume is mounted (state bit 2, which the removal path
        // +0xB338 clears), else 0. The driver checks only for a null output pointer.
        if(command==0x02425823) {
            const auto out=kernel_.arg(4);
            if(!out){kernel_.result(std::int32_t(0x80010016));return;}
            if(!kernel_.memory.contains(out,4)){kernel_.result(invalid);return;}
            std::error_code ec;
            kernel_.memory.store32(out,std::filesystem::is_directory(*volume,ec)?1:0);kernel_.result(0);return;
        }
        // fatms+0xC640: 1 while the write-protect switch of the inserted card is set; a folder has none.
        if(command==0x02425824) {
            const auto out=kernel_.arg(4);
            if(!out){kernel_.result(std::int32_t(0x80010016));return;}
            std::error_code ec;
            if(!std::filesystem::is_directory(*volume,ec)){kernel_.result(std::int32_t(0x80010013));return;}
            if(!kernel_.memory.contains(out,4)){kernel_.result(invalid);return;}
            kernel_.memory.store32(out,0);kernel_.result(0);return;
        }
        // fatms+0x7108/+0x6978: moves the file named by the first volume path to the second one, also across
        // directories (the browser publishes its downloaded files this way). An existing target stays.
        if(command==0x02415830) {
            if(!input||size<8||!kernel_.memory.contains(input,8)){kernel_.result(0x80010016);return;}
            const auto source=kernel_.memory.load32(input),target=kernel_.memory.load32(input+4);
            if(!source||!target){kernel_.result(0x80010016);return;}
            const auto from_name=kernel_.memory.read_c_string(source,1024),to_name=kernel_.memory.read_c_string(target,1024);
            if((from_name+to_name).find_first_of(":*?")!=std::string::npos){kernel_.result(0x80010016);return;}
            const auto from=memory_stick_path(device+"/"+from_name),to=memory_stick_path(device+"/"+to_name);
            if(from==*volume||to==*volume){kernel_.result(0x80010016);return;}
            kernel_.result(move_new(from,to));return;
        }
        if(command==0x02425818) {
            if(size<4||!kernel_.memory.contains(input,4)){kernel_.result(invalid);return;}
            const auto output=kernel_.memory.load32(input);
            if(!kernel_.memory.contains(output,20)){kernel_.result(invalid);return;}
            const auto space=std::filesystem::space(*volume);
            // The folder-backed volume reports actual host capacity/availability, not fabricated free bytes.
            constexpr unsigned sector=512,sectors_per_cluster=64,cluster=sector*sectors_per_cluster;
            const auto total=static_cast<unsigned>(std::min<std::uintmax_t>(space.capacity/cluster,UINT32_MAX));
            const auto free=static_cast<unsigned>(std::min<std::uintmax_t>(space.available/cluster,total));
            kernel_.memory.store32(output,total);kernel_.memory.store32(output+4,free);kernel_.memory.store32(output+8,total);
            kernel_.memory.store32(output+12,sector);kernel_.memory.store32(output+16,sectors_per_cluster);kernel_.result(0);return;
        }
        if(command==0x02415821||command==0x02415822) {
            if(size<4||!kernel_.memory.contains(input,4)){kernel_.result(invalid);return;}
            const auto callback=kernel_.memory.load32(input);
            if(command==0x02415821) {
                if(!kernel_.has_callback(callback)||callbacks.size()>=32){kernel_.result(invalid);return;}
                callbacks.push_back(callback);kernel_.notify(callback,1);kernel_.result(0);return;
            }
            const auto it=std::find(callbacks.begin(),callbacks.end(),callback);
            if(it==callbacks.end()){kernel_.result(invalid);return;}callbacks.erase(it);kernel_.result(0);return;
        }
    }
    kernel_.machine.stop("Unimplemented device control "+device+" "+psprecomp::hex32(command)+" input="+std::to_string(size)+" output="+std::to_string(kernel_.arg(5)));
}
}
