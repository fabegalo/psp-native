#include "psp_ge_workers.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>
#include <cfenv>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pspnative {
struct RasterWorkers::State {
    std::mutex mutex;
    std::condition_variable ready,done;
    std::vector<std::thread> workers;
    std::array<RasterCounters,8> counts{};
    bool stopping{};
    unsigned generation{},lanes{};
    std::atomic<unsigned> active{};  // the caller polls it without the mutex for the last chunks
    int next{},last{};
    void* context{};
    Function function{};
    std::exception_ptr error;
    std::fenv_t environment{};
#if defined(_M_X64) || defined(__x86_64__)
    unsigned mxcsr{};
#endif
    // Called with the mutex held. Rows are independent, so any chunk order yields the same pixels and counter sums.
    // Chunks shrink with the rows left, so the last ones are short and lanes finish close together.
    bool claim(int& begin,int& end){if(next>=last)return false;begin=next;end=next=std::min(last,next+std::max(1,(last-next)/int(2*lanes)));return true;}
    explicit State(unsigned requested){
        const auto hardware=std::thread::hardware_concurrency();
        lanes=requested?std::clamp(requested,1u,8u):std::clamp(hardware/2,1u,7u);
        try{for(unsigned lane=1;lane<lanes;++lane)workers.emplace_back([this,lane]{
            unsigned seen=0;std::unique_lock lock(mutex);
            while(true){
                ready.wait(lock,[&]{return stopping||generation!=seen;});if(stopping)return;seen=generation;
                // The job cannot change while this lane holds the lock or an active chunk.
                const auto work=function;auto* data=context;const auto floating=environment;
#if defined(_M_X64) || defined(__x86_64__)
                const auto simd=mxcsr;
#endif
                bool environment_set=false;int begin,end;
                while(claim(begin,end)){
                    ++active;lock.unlock();
                    if(!environment_set){std::fesetenv(&floating);
#if defined(_M_X64) || defined(__x86_64__)
                        _mm_setcsr(simd);
#endif
                        environment_set=true;}
                    std::exception_ptr failure;try{work(data,begin,end,counts[lane]);}catch(...){failure=std::current_exception();}lock.lock();
                    if(failure){if(!error)error=failure;next=last;}if(!--active)done.notify_one();
                }
            }
        });}catch(...){stop();throw;}
    }
    void stop(){ {std::lock_guard lock(mutex);stopping=true;}ready.notify_all();for(auto& worker:workers)if(worker.joinable())worker.join(); }
    ~State(){stop();}
};
RasterWorkers::RasterWorkers(unsigned lanes):state_(std::make_unique<State>(lanes)){}
RasterWorkers::~RasterWorkers()=default;
unsigned RasterWorkers::lanes()const{return state_->lanes;}
void RasterWorkers::start(int first,int last,void* context,Function function){
    // Lanes claim row chunks; finish() waits only for chunks already claimed, never for lanes still waking.
    auto& s=*state_;std::lock_guard lock(s.mutex);s.counts={};s.error=nullptr;s.next=first;s.last=last;
    s.context=context;s.function=function;std::fegetenv(&s.environment);
#if defined(_M_X64) || defined(__x86_64__)
    s.mxcsr=_mm_getcsr();
#endif
    ++s.generation;
    s.ready.notify_all();
}
bool RasterWorkers::idle()const{auto& s=*state_;std::lock_guard lock(s.mutex);return s.next>=s.last&&!s.active;}
RasterCounters RasterWorkers::finish(){
    auto& s=*state_;std::unique_lock lock(s.mutex);const auto function=s.function;auto* const context=s.context;int begin,end;
    while(s.claim(begin,end)){
        lock.unlock();std::exception_ptr failure;try{function(context,begin,end,s.counts[0]);}catch(...){failure=std::current_exception();}
        lock.lock();if(failure){if(!s.error)s.error=failure;s.next=s.last;}
    }
    if(s.active){
        // Other lanes now hold only short chunks; polling them briefly avoids a kernel wake-up per job.
        lock.unlock();const auto until=std::chrono::steady_clock::now()+std::chrono::microseconds(100);
        while(s.active.load(std::memory_order_acquire)&&std::chrono::steady_clock::now()<until){
#if defined(_M_X64) || defined(__x86_64__)
            _mm_pause();
#endif
        }
        lock.lock();
    }
    s.done.wait(lock,[&]{return s.active==0;});if(s.error)std::rethrow_exception(s.error);
    RasterCounters total{};for(unsigned i=0;i<s.lanes;++i){const auto& c=s.counts[i];total.inputs+=c.inputs;total.colored_inputs+=c.colored_inputs;total.pixels+=c.pixels;total.colored_pixels+=c.colored_pixels;}return total;
}
}
