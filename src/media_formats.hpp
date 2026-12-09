#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace pspnative {
struct AtracFormat {
    struct Loop {unsigned start{},end{};};
    unsigned codec{},channels{},sample_rate{},block_bytes{},data_offset{},data_bytes{},samples{},delay{};
    std::vector<std::uint8_t> extra;
    std::optional<Loop> loop;
};
AtracFormat atrac_format(std::span<const std::uint8_t> bytes);
struct MpegPacket {
    unsigned stream{};
    std::optional<std::uint64_t> pts,dts;
    std::vector<std::uint8_t> payload;
};
class MpegDemux {
public:
    std::vector<MpegPacket> push(std::span<const std::uint8_t> bytes);
    bool empty() const {return pending_.empty();}
    bool ended() const {return ended_;}
private:
    std::vector<std::uint8_t> pending_;
    bool ended_{};
};
// MPEG-2 systems: a PES timestamp belongs only to the first access unit commencing in that packet.
struct AvcUnit {std::vector<std::uint8_t> bytes;std::optional<std::uint64_t> pts,dts;};
class AvcAssembler {
public:
    std::vector<AvcUnit> push(const MpegPacket& packet,bool finish=false);
    bool empty() const {return pending_.empty();}
private:
    std::vector<std::uint8_t> pending_;
    struct Stamp {std::size_t offset,end;std::uint64_t pts;std::optional<std::uint64_t> dts;};
    std::vector<Stamp> timestamps_;
};
class PsmfAudioAssembler {
public:
    std::vector<AvcUnit> push(const MpegPacket& packet);
    bool empty() const {return pending_.empty();}
private:
    std::vector<std::uint8_t> pending_;
    struct Stamp {std::size_t offset,end;std::uint64_t pts;};
    std::vector<Stamp> timestamps_;
};
}
