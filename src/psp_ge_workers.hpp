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
    // start() hands rows to the worker lanes only; finish() lets the caller claim the rest, waits for the lanes and
    // returns the job's counters (rethrowing a lane's failure). Every start() needs a finish() before the next one.
    void start(int first,int last,void* context,Function function);
    RasterCounters finish();
    RasterCounters run(int first,int last,void* context,Function function){start(first,last,context,function);return finish();}
    bool idle() const;  // the started job has no rows left and no lane holds a chunk
    unsigned lanes() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
