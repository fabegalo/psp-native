#pragma once
#include <cstdint>
#include <span>
#include <vector>

// The H.264 headers a host decoder leaves to its caller: output order, sample range and colour matrix.
namespace pspnative {
struct H264Sequence {
    unsigned id{},width{},height{},frame_num_bits{},order_type{},order_bits{};
    unsigned reorder{};     // pictures that may wait for an earlier one in output order
    unsigned matrix{2};     // VideoFrame::matrix: 1 is BT.709, 2 is BT.601
    bool cropped{},frames_only{},full_range{};
};
struct H264Slice {
    unsigned picture_set{},order_lsb{};
    bool idr{},reference{};
};
// The NAL units of an Annex B access unit, without their start codes.
std::vector<std::span<const std::uint8_t>> h264_units(std::span<const std::uint8_t> access_unit);
H264Sequence h264_sequence(std::span<const std::uint8_t> unit);
struct H264PictureSet {unsigned id{},sequence{};};
H264PictureSet h264_picture_set(std::span<const std::uint8_t> unit);
unsigned h264_slice_picture_set(std::span<const std::uint8_t> unit);
H264Slice h264_slice(std::span<const std::uint8_t> unit,const H264Sequence& sequence);
}
