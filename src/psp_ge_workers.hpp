#pragma once
#include <cstdint>
#include <memory>

namespace pspnative {
struct alignas(64) RasterCounters {std::uint64_t inputs{},colored_inputs{},pixels{},colored_pixels{};};
class RasterWorkers {
public:
    using Function=void(*)(void*,int,int,RasterCounters&);
    // Optional first phase of a job: lanes claim chunks of items [0, count) in any order. Once every item has
    // finished, `rows` (when given) may narrow the job's rows, and lanes go on to claim them without a new wake-up.
    struct Prelude {int count{};void* context{};Function function{};void(*rows)(void*,int&,int&){};};
    explicit RasterWorkers(unsigned lanes);
    ~RasterWorkers();
    // start() hands work to the worker lanes only; finish() lets the caller claim the rest, waits for the lanes and
    // returns the job's counters (rethrowing a lane's failure). Every start() needs a finish() before the next one.
    void start(int first,int last,void* context,Function function,Prelude prelude={});
    RasterCounters finish();
    RasterCounters run(int first,int last,void* context,Function function,Prelude prelude={}){start(first,last,context,function,prelude);return finish();}
    bool idle() const;  // the started job has nothing left to claim and no lane holds a chunk
    unsigned lanes() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
