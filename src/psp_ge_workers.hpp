#pragma once
#include <cstdint>
#include <memory>

namespace pspnative {
struct alignas(64) RasterCounters {std::uint64_t inputs{},colored_inputs{},pixels{},colored_pixels{};};
class RasterWorkers {
public:
    using Function=void(*)(void*,int,int,RasterCounters&);
    explicit RasterWorkers(unsigned lanes);
    ~RasterWorkers();
    RasterCounters run(int first,int last,void* context,Function function);
    unsigned lanes() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
