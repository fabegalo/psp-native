#pragma once
#include "psp_kernel.hpp"
#include <array>
#include <deque>
#include <map>

namespace pspnative {
class GeServices {
public:
    explicit GeServices(Kernel& kernel);
    void pump();
    std::uint64_t commands{},clears{},draws{};
    std::uint64_t pixels{},colored_pixels{};
    std::uint64_t triangles{},culled_triangles{},fragment_inputs{},colored_inputs{};
private:
    struct List {unsigned pc{},stall{},callback{},status{1},finish{};bool finished{},paused{},started{};std::vector<std::pair<unsigned,unsigned>> stack;};
    struct Callback {unsigned signal{},signal_arg{},finish{},finish_arg{},gp{};};
    struct Pending {unsigned entry{},value{},argument{},gp{};};
    struct Vertex {float x{},y{},z{},u{},v{},nx{},ny{},nz{};unsigned color{};};
    Kernel& kernel_;
    std::array<unsigned,256> registers_{};
    std::array<float,148> matrices_{};
    std::array<std::uint8_t,1024> palette_{};
    std::map<unsigned,List> lists_;
    std::map<unsigned,Callback> callbacks_;
    std::deque<unsigned> queue_;
    std::deque<Pending> callbacks_pending_;
    std::array<std::pair<unsigned,unsigned>,16> recent_commands_{};
    std::uint64_t recent_count_{};
    unsigned next_id_{1},vertex_address_{},index_address_{},offset_{};
    float carried_u_{},carried_v_{};
    std::array<float,3> carried_normal_{};
    float zero_normal_sign_{1};
    unsigned relative(unsigned value) const;
    // Word copies retain physical visibility/guards without resolving every byte separately.
    unsigned read16(unsigned address) const {
        std::array<std::uint8_t,2> bytes;kernel_.memory.device_copy_out(address,bytes);
        return unsigned(bytes[0])|(unsigned(bytes[1])<<8);
    }
    unsigned read32(unsigned address) const {
        std::array<std::uint8_t,4> bytes;kernel_.memory.device_copy_out(address,bytes);
        return unsigned(bytes[0])|(unsigned(bytes[1])<<8)|(unsigned(bytes[2])<<16)|(unsigned(bytes[3])<<24);
    }
    void write16(unsigned address,unsigned value) {
        const std::array<std::uint8_t,2> bytes{std::uint8_t(value),std::uint8_t(value>>8)};kernel_.memory.device_copy_in(address,bytes);
    }
    void write32(unsigned address,unsigned value) {
        const std::array<std::uint8_t,4> bytes{std::uint8_t(value),std::uint8_t(value>>8),std::uint8_t(value>>16),std::uint8_t(value>>24)};kernel_.memory.device_copy_in(address,bytes);
    }
    unsigned framebuffer(unsigned pointer,unsigned width) const;
    void enqueue(bool head);
    void primitive(unsigned value);
    void rectangles(unsigned count);
    void geometry(unsigned type,unsigned count);
    std::pair<unsigned,unsigned> light(const Vertex& vertex) const;
    void fragment(int x,int y,float z,unsigned color,unsigned fog=255);
    unsigned texture(float u,float v,bool linear) const;
    unsigned shade(unsigned color,float u,float v,bool linear) const;
    [[noreturn]] void unsupported(const std::string& reason) const;
    void transfer(unsigned value);
    Vertex vertex(unsigned address,unsigned& stride,unsigned index=0);
};
}
