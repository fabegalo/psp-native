#pragma once
#include "content.hpp"
#include "psp_kernel.hpp"
#include <map>

namespace pspnative {
class StorageServices {
public:
    StorageServices(Kernel& kernel,Content* content,std::filesystem::path memory_stick);
    void pump();
    std::uint64_t read_bytes{};
    std::string last_open;
    std::string opened;  // distinct paths opened since the last Perf line, '|'-separated, so markers within one second stay visible
private:
    struct File {
        std::size_t entry{SIZE_MAX};std::uint64_t position{};
        std::function<std::int64_t()> operation;
        std::optional<std::int64_t> result;
        bool retire{};
        bool busy() const {return bool(operation)||result.has_value();}
    };
    Kernel& kernel_;
    Content* content_;
    std::filesystem::path memory_stick_;
    std::vector<unsigned> memory_stick_callbacks_;
    unsigned next_fd_{3};
    std::map<unsigned,File> files_;
    std::map<unsigned,std::pair<std::vector<std::filesystem::path>,std::size_t>> directories_;
    std::map<std::string,std::size_t> paths_;
    std::string working_directory_{"disc0:/"};
    std::string path(std::string value) const;
    std::int64_t open(const std::string& name,unsigned flags,unsigned reserved=0);
    std::int64_t read(unsigned fd,unsigned destination,unsigned size);
    std::int64_t seek(unsigned fd,std::int64_t offset,unsigned whence);
    void control();
    std::int64_t start_async(unsigned fd,std::function<std::int64_t()> operation,bool retire=false);
    void wait_async(unsigned fd,unsigned output,bool poll,bool callbacks);
    std::filesystem::path memory_stick_path(std::string name) const;
    std::int64_t directory_open(const std::string& name);
    std::int64_t directory_read(unsigned fd,unsigned output);
};
}
