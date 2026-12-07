#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace pspnative {
struct AtracFormat {
    unsigned codec{},channels{},sample_rate{},block_bytes{},data_offset{},data_bytes{},samples{},delay{};
    std::vector<std::uint8_t> extra;
};
AtracFormat atrac_format(std::span<const std::uint8_t> bytes);
struct MpegPacket {
    unsigned stream{};
    std::optional<std::uint64_t> pts;
    std::vector<std::uint8_t> payload;
};
class MpegDemux {
public:
    std::vector<MpegPacket> push(std::span<const std::uint8_t> bytes);
    bool empty() const {return pending_.empty();}
private:
    std::vector<std::uint8_t> pending_;
};
struct AvcUnit {std::vector<std::uint8_t> bytes;std::uint64_t pts{};};
class AvcAssembler {
public:
    std::vector<AvcUnit> push(const MpegPacket& packet,bool finish=false);
private:
    std::vector<std::uint8_t> pending_;
    std::vector<std::pair<std::size_t,std::uint64_t>> timestamps_;
};
}
