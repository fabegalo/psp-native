#include "psp_ge_workers.hpp"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>
#include <cfenv>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

namespace pspnative {
struct RasterWorkers::State {
    std::mutex mutex;
    std::condition_variable ready,done;
    std::vector<std::thread> workers;
    std::array<RasterCounters,8> counts{};
    bool stopping{};
    unsigned generation{},pending{},lanes{};
    int first{},last{};
    void* context{};
    Function function{};
    std::exception_ptr error;
    std::fenv_t environment{};
#if defined(_M_X64) || defined(__x86_64__)
    unsigned mxcsr{};
#endif
    explicit State(unsigned requested){
        const auto hardware=std::thread::hardware_concurrency();
        lanes=requested?std::clamp(requested,1u,8u):std::clamp(hardware/2,1u,7u);
        try{for(unsigned lane=1;lane<lanes;++lane)workers.emplace_back([this,lane]{
            unsigned seen=0;std::unique_lock lock(mutex);
            while(true){
                ready.wait(lock,[&]{return stopping||generation!=seen;});if(stopping)return;seen=generation;
                const auto work=function;auto* data=context;const int begin=first+(last-first)*int(lane)/int(lanes),end=first+(last-first)*int(lane+1)/int(lanes);
                const auto floating=environment;
#if defined(_M_X64) || defined(__x86_64__)
                const auto simd=mxcsr;
#endif
                lock.unlock();std::fesetenv(&floating);
#if defined(_M_X64) || defined(__x86_64__)
                _mm_setcsr(simd);
#endif
                std::exception_ptr failure;try{work(data,begin,end,counts[lane]);}catch(...){failure=std::current_exception();}lock.lock();
                if(failure&&!error)error=failure;if(!--pending)done.notify_one();
            }
        });}catch(...){stop();throw;}
    }
    void stop(){ {std::lock_guard lock(mutex);stopping=true;}ready.notify_all();for(auto& worker:workers)if(worker.joinable())worker.join(); }
    ~State(){stop();}
};
RasterWorkers::RasterWorkers(unsigned lanes):state_(std::make_unique<State>(lanes)){}
RasterWorkers::~RasterWorkers()=default;
unsigned RasterWorkers::lanes()const{return state_->lanes;}
RasterCounters RasterWorkers::run(int first,int last,void* context,Function function){
    auto& s=*state_;std::unique_lock lock(s.mutex);s.counts={};s.error=nullptr;s.first=first;s.last=last;s.context=context;s.function=function;s.pending=static_cast<unsigned>(s.workers.size());std::fegetenv(&s.environment);
#if defined(_M_X64) || defined(__x86_64__)
    s.mxcsr=_mm_getcsr();
#endif
    ++s.generation;
    s.ready.notify_all();lock.unlock();std::exception_ptr failure;try{function(context,first,first+(last-first)/int(s.lanes),s.counts[0]);}catch(...){failure=std::current_exception();}
    lock.lock();s.done.wait(lock,[&]{return s.pending==0;});if(failure&&!s.error)s.error=failure;if(s.error)std::rethrow_exception(s.error);
    RasterCounters total{};for(unsigned i=0;i<s.lanes;++i){const auto& c=s.counts[i];total.inputs+=c.inputs;total.colored_inputs+=c.colored_inputs;total.pixels+=c.pixels;total.colored_pixels+=c.colored_pixels;}return total;
}
}
