#include "content.hpp"
#include <algorithm>
#include <array>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace pspnative {
namespace {
[[noreturn]] void fail(const char* message) { throw std::runtime_error(message); }
std::uint32_t le32(std::span<const std::uint8_t> b, std::size_t at) {
    if (at > b.size() || b.size() - at < 4) fail("Truncated integer");
    return b[at] | (std::uint32_t(b[at+1]) << 8) | (std::uint32_t(b[at+2]) << 16) | (std::uint32_t(b[at+3]) << 24);
}
std::uint32_t both32(std::span<const std::uint8_t> b, std::size_t at) {
    auto value = le32(b, at);
    if (at > b.size() || b.size() - at < 8) fail("Truncated ISO integer");
    auto big = (std::uint32_t(b[at+4]) << 24) | (std::uint32_t(b[at+5]) << 16) |
               (std::uint32_t(b[at+6]) << 8) | b[at+7];
    if (value != big) fail("ISO endian fields disagree");
    return value;
}
bool magic(std::span<const std::uint8_t> b, std::string_view m) {
    return b.size() >= m.size() && std::equal(m.begin(), m.end(), b.begin());
}
std::string uppercase(std::string value) {for(auto& c:value)if(c>='a'&&c<='z')c-=32;return value;}
std::string classify(std::span<const std::uint8_t> b) {
    if (magic(b, "\x7f" "ELF")) return "elf";
    if (magic(b, std::string_view("\0PBP", 4))) return "pbp";
    if (magic(b, "~PSP")) return "encrypted_or_compressed_psp";
    if (magic(b, "~SCE")) return "sce_container";
    return "data";
}
}

std::vector<std::uint8_t> Content::read(std::uint64_t offset, std::size_t size) {
    if (offset > size_ || size > size_ - offset) fail("Content range outside source");
    input_.clear();
    input_.seekg(static_cast<std::streamoff>(offset));
    std::vector<std::uint8_t> bytes(size);
    if (size && !input_.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
        fail("Cannot read complete content range");
    return bytes;
}

Content::Content(const std::filesystem::path& path) : input_(path, std::ios::binary) {
    if (!input_) fail("Cannot open content");
    input_.seekg(0, std::ios::end);
    const auto end = input_.tellg();
    if (end < 4) fail("Content is empty or truncated");
    size_ = static_cast<std::uint64_t>(end);
    auto header = read(0, 4);
    container_ = classify(header);
    if (container_ == "pbp") {
        auto h = read(0, 40);
        const auto version = le32(h, 4);
        if (version != 0x10000 && version != 0x100) fail("Unsupported PBP version");
        constexpr std::array names{"PARAM.SFO", "ICON0.PNG", "ICON1.PMF", "PIC0.PNG", "PIC1.PNG", "SND0.AT3", "DATA.PSP", "DATA.PSAR"};
        std::uint64_t previous = 40;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto first = std::uint64_t(le32(h, 8 + 4*i));
            const auto last = i == 7 ? size_ : std::uint64_t(le32(h, 12 + 4*i));
            if (first < previous || last < first || last > size_) fail("Invalid PBP offsets");
            if (last > first) entries_.push_back({names[i], first, last-first});
            previous = first;
        }
        return;
    }
    // ECMA-119 PVD; sector access stays bounded independently of claimed extents.
    if (size_ >= 17*2048) {
        for (std::uint64_t sector = 16; sector < 80 && (sector+1)*2048 <= size_; ++sector) {
            auto pvd = read(sector*2048, 2048);
            if (!magic(std::span(pvd).subspan(1), "CD001") || pvd[6] != 1) break;
            if (pvd[0] == 255) break;
            if (pvd[0] != 1) continue;
            container_ = "iso9660";
            if (pvd[128] != 0 || pvd[129] != 8 || pvd[130] != 8 || pvd[131] != 0)
                fail("Unsupported ISO logical block size");
            const auto volume_bytes = std::uint64_t(both32(pvd, 80))*2048;
            if (volume_bytes > size_) fail("ISO volume exceeds source size");
            if (pvd[156] < 34 || !(pvd[181] & 2)) fail("Invalid ISO root directory");
            root_directory_={"",std::uint64_t(both32(pvd,158))*2048,both32(pvd,166),true};
            std::copy_n(pvd.begin()+174,7,root_directory_.recorded_time.begin());
            directory(std::uint64_t(both32(pvd, 158))*2048, both32(pvd, 166), "", 0);
            return;
        }
    }
    if (path.extension() == ".iso" || path.extension() == ".ISO") fail("ISO9660 PVD not found");
    entries_.push_back({"module", 0, size_});
}

void Content::directory(std::uint64_t offset, std::uint32_t size, const std::string& prefix, unsigned depth) {
    if (depth > 32 || directories_.size() >= 4096 || size > 8*1024*1024 || directory_bytes_ + size > 32*1024*1024)
        fail("ISO directory budget exceeded");
    if (std::find(directories_.begin(), directories_.end(), offset) != directories_.end())
        fail("ISO directory cycle or duplicate extent");
    directories_.push_back(offset);
    auto parent=prefix;if(!parent.empty())parent.pop_back();auto& children=directory_entries_[uppercase(std::move(parent))];
    directory_bytes_ += size;
    auto bytes = read(offset, size);
    for (std::size_t at = 0; at < bytes.size();) {
        const auto length = bytes[at];
        if (!length) { at = (at/2048 + 1)*2048; continue; }
        if (length < 34 || length > bytes.size()-at || (at%2048)+length > 2048) fail("Invalid ISO directory record");
        auto record = std::span(bytes).subspan(at, length);
        at += length;
        const auto name_size = record[32];
        if (name_size == 0 || name_size > length-33) fail("Truncated ISO name");
        if (name_size == 1 && record[33] <= 1) continue;
        if (record[1] || record[26] || record[27] || (record[25] & 0x80))
            fail("Extended, interleaved or multi-extent ISO records unsupported");
        std::string name(reinterpret_cast<const char*>(record.data()+33), name_size);
        if (const auto version = name.find(';'); version != name.npos) name.resize(version);
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:\0", 0, 4) != name.npos)
            fail("Unsafe ISO name");
        const auto first = std::uint64_t(both32(record, 2))*2048;
        const auto count = both32(record, 10);
        if (first > size_ || count > size_-first) fail("ISO extent outside source");
        const auto full = prefix + name;
        Entry child{full,first,count,(record[25]&2)!=0};std::copy_n(record.begin()+18,7,child.recorded_time.begin());children.push_back(child);
        if (record[25] & 2) directory(first, count, full + "/", depth+1);
        else {
            if (entries_.size() >= 100000) fail("ISO file budget exceeded");
            entries_.push_back(std::move(child));
        }
    }
}

std::string Content::format(const Entry& entry) {
    return classify(read(entry.offset, static_cast<std::size_t>(std::min<std::uint64_t>(4, entry.size))));
}
bool Content::has_directory(std::string_view path) const {
    return directory_entries_.contains(uppercase(std::string(path)));
}
const std::vector<Entry>& Content::directory_entries(std::string_view path) const {return directory_entries_.at(uppercase(std::string(path)));}
const Entry* Content::find_entry(std::string_view path) const {
    if(container_!="iso9660")return nullptr;
    const auto name=uppercase(std::string(path));if(name.empty())return &root_directory_;
    const auto slash=name.find_last_of('/');
    const auto parent=directory_entries_.find(slash==name.npos?"":name.substr(0,slash));
    if(parent!=directory_entries_.end())for(const auto& entry:parent->second)if(uppercase(entry.path)==name)return &entry;
    return nullptr;
}

std::size_t Content::read_entry(std::size_t index, std::uint64_t offset, std::span<std::uint8_t> destination) {
    if (index >= entries_.size()) fail("Content entry index outside catalog");
    return read_entry(entries_[index],offset,destination);
}
std::size_t Content::read_entry(const Entry& entry, std::uint64_t offset, std::span<std::uint8_t> destination) {
    if(entry.offset>size_||entry.size>size_-entry.offset)fail("Content entry range outside source");
    if (offset >= entry.size) return 0;
    const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(destination.size(), entry.size-offset));
    for (std::size_t copied=0;copied<size;) {
        const auto bytes=read(entry.offset+offset+copied,std::min<std::size_t>(65536,size-copied));
        std::copy(bytes.begin(),bytes.end(),destination.begin()+copied);
        copied+=bytes.size();
    }
    return size;
}

void Content::extract(const Entry& entry, const std::filesystem::path& destination) {
    if (std::filesystem::exists(destination)) fail("Extraction destination already exists");
    if (entry.offset > size_ || entry.size > size_-entry.offset) fail("Extraction range outside source");
    if (!destination.parent_path().empty()) std::filesystem::create_directories(destination.parent_path());
    // Fail without touching originals or existing artifacts; discard only our own partial file.
    std::ofstream out(destination, std::ios::binary);
    if (!out) fail("Cannot create extraction destination");
    try {
        for (std::uint64_t copied = 0; copied < entry.size;) {
            auto block = read(entry.offset+copied, static_cast<std::size_t>(std::min<std::uint64_t>(65536, entry.size-copied)));
            if (!out.write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()))) fail("Extraction write failed");
            copied += block.size();
        }
        out.close();
        if (!out) fail("Extraction close failed");
    } catch (...) {
        out.close();
        std::filesystem::remove(destination);
        throw;
    }
}

std::string json_string(const std::string& value) {
    std::ostringstream out;
    out << '"';
    for (const auto c : value) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') out << '\\' << c;
        else if (u < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(u);
        else out << c;
    }
    out << '"';
    return out.str();
}
}
