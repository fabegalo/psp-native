#pragma once
#include <cstdint>
#include <array>
#include <filesystem>
#include <fstream>
#include <span>
#include <map>
#include <string>
#include <vector>

namespace pspnative {
struct Entry {
    std::string path;
    std::uint64_t offset{};
    std::uint64_t size{};
    bool directory{};
    std::array<std::uint8_t,7> recorded_time{};
};

// Readers never mount, modify or execute source content.
class Content {
public:
    explicit Content(const std::filesystem::path& path);
    const std::vector<Entry>& entries() const { return entries_; }
    const std::string& container() const { return container_; }
    std::string format(const Entry& entry);
    bool has_directory(std::string_view path) const;
    const std::vector<Entry>& directory_entries(std::string_view path) const;
    const Entry* find_entry(std::string_view path) const;
    void extract(const Entry& entry, const std::filesystem::path& destination);
    std::size_t read_entry(std::size_t index, std::uint64_t offset, std::span<std::uint8_t> destination);
    std::size_t read_entry(const Entry& entry, std::uint64_t offset, std::span<std::uint8_t> destination);
    std::uint64_t byte_size() const {return size_;}
private:
    std::vector<std::uint8_t> read(std::uint64_t offset, std::size_t size);
    void directory(std::uint64_t offset, std::uint32_t size, const std::string& prefix, unsigned depth);
    std::ifstream input_;
    std::uint64_t size_{};
    std::string container_;
    std::vector<Entry> entries_;
    Entry root_directory_;
    std::vector<std::uint64_t> directories_;
    std::map<std::string,std::vector<Entry>> directory_entries_;
    std::uint64_t directory_bytes_{};
};
std::string json_string(const std::string& value);
}
