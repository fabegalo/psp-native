#pragma once
#include "content.hpp"
#include "psp_kernel.hpp"
#include <map>
#include <cstdio>
#include <memory>

namespace pspnative {
class StorageServices {
public:
    StorageServices(Kernel& kernel,Content* content,std::filesystem::path memory_stick);
    void mount_flash(const std::filesystem::path& root);
    // flash1 is per-console mutable state seeded once from the original firmware tree.
    void mount_flash1(const std::filesystem::path& original,const std::filesystem::path& state);
    void pump();
    // The (code, flags) pairs the UMD drive reads from the disc's own region area at insertion. An ISO
    // image lacks that area; without an imported copy the drive uses disc_region_pairs' reconstruction.
    using RegionPairs=std::vector<std::pair<unsigned,unsigned>>;
    void import_disc_regions(RegionPairs pairs){disc_regions_=std::move(pairs);}
    static RegionPairs disc_region_pairs(Content& disc);
    // Devctl 0x208810/0x208811: whether LoadExec may boot from the device (loadexec+0x21E0).
    std::int64_t boot_permission(const std::string& device,unsigned command) const;
    // The original utility.prx's sceUtilitySavedata InitStart/GetStatus/Update/Shutdown and its gp. Once set,
    // every savedata request runs there (dialog, slot selection and chnnlsv protection) instead of the HLE.
    struct SavedataFirmware {unsigned init{},status{},update{},shutdown{},gp{};};
    void forward_savedata(SavedataFirmware firmware){savedata_firmware_=firmware;}
    // sceKernelLoadModuleByID: a UMD file's bytes from the descriptor's position to its end (at most 64 KiB).
    std::optional<std::vector<std::uint8_t>> disc_module(unsigned fd);
    std::uint64_t read_bytes{};
    std::string last_open;
    std::string opened;  // distinct paths opened since the last Perf line, '|'-separated, so markers within one second stay visible
private:
    struct File {
        std::optional<Entry> source;std::uint64_t position{},order{};
        std::optional<std::ifstream> host_read;
        std::unique_ptr<std::FILE,decltype(&std::fclose)> host_write{nullptr,&std::fclose};
        std::optional<std::vector<std::uint8_t>> authenticated;
        std::uint64_t length()const{return authenticated?authenticated->size():source->size;}
        int priority{-1};std::optional<unsigned> inherited_priority;unsigned request_priority{};
        std::function<std::int64_t()> operation;
        std::optional<std::int64_t> result;
        bool retire{},stick_partition{},append{},hibernation{};
        const std::filesystem::path* volume{};  // the FAT volume of an open ms0: or ef0: file, which a format closes
        std::optional<unsigned> flash_partition;  // lflash0:0,N, the raw partition behind flashN:
        unsigned flash1_access{};  // PSP_O_RDONLY/WRONLY/RDWR of a flash1 handle; its stream lives in host_write
        bool busy() const {return bool(operation)||result.has_value();}
    };
    struct Directory {
        std::vector<std::filesystem::path> files;
        std::vector<std::string> short_names;
        std::vector<Entry> disc;
        std::size_t index{};
        bool umd{};
    };
    Kernel& kernel_;
    Content* content_;
    std::optional<RegionPairs> disc_regions_;
    std::filesystem::path memory_stick_;
    std::filesystem::path internal_storage_;  // ef0:, beside the Memory Stick folder; empty on models without it
    const std::filesystem::path* fat_volume(std::string device) const;  // the root of ms0:, ef0: or their FAT aliases
    std::filesystem::path flash_root_,flash1_root_;
    std::int64_t flash1_size(File& file);
    std::vector<unsigned> memory_stick_callbacks_,internal_storage_callbacks_;
    unsigned controller_counters_[4]{};
    unsigned controller_events_[32]{};  // event flags told of an inserted (1) or removed (2) card
    unsigned fat_codepage_{};
    unsigned next_fd_{3};
    unsigned savedata_status_{},savedata_request_{},savedata_size_{},savedata_mode_{};
    std::optional<SavedataFirmware> savedata_firmware_;
    // Runs the original export with the caller's arguments; its result returns to the caller's ra.
    bool forward(unsigned SavedataFirmware::*entry);
    unsigned update_savedata();
    int default_async_priority_{-1};std::uint64_t io_order_{};
    std::map<unsigned,File> files_;
    std::map<unsigned,Directory> directories_;
    std::map<std::string,std::size_t> paths_;
    std::string absolute_path(std::string value) const;
    std::filesystem::path mounted_path(const std::string& name) const;
    std::int64_t flash3_file(const std::string& absolute) const;
    std::int64_t change_directory(std::string value);
    std::string path(std::string value) const;
    std::int64_t open(const std::string& name,unsigned flags,unsigned reserved=0);
    std::int64_t read(unsigned fd,unsigned destination,unsigned size);
    std::int64_t write(unsigned fd,unsigned address,unsigned size);
    std::int64_t seek(unsigned fd,std::int64_t offset,unsigned whence);
    std::int64_t ioctl(unsigned fd,unsigned command,unsigned input,unsigned length);
    void control();
    std::int32_t format_volume(const std::filesystem::path& root);
    std::int64_t start_async(unsigned fd,std::function<std::int64_t()> operation,bool retire=false);
    void wait_async(unsigned fd,unsigned output,bool poll,bool callbacks);
    std::filesystem::path memory_stick_path(std::string name) const;  // any FAT volume's path
    std::int64_t directory_open(const std::string& name);
    std::int64_t directory_read(unsigned fd,unsigned output);
    std::int64_t stat(const std::string& name,unsigned output);
    void disc_stat(const Entry& entry,unsigned output);
    std::int64_t host_stat(const std::filesystem::path& name,unsigned output);
};
}
