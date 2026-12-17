#include "psp_ge_workers.hpp"
#include "psp_cost.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>
#include <cfenv>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pspnative {
namespace {
inline void pause(){
#if defined(_M_X64) || defined(__x86_64__)
    _mm_pause();
#endif
}
}
struct RasterWorkers::State {
    std::mutex mutex;
    std::condition_variable ready,done,rows_open;
    std::vector<std::thread> workers;
    std::array<RasterCounters,8> counts{};
    bool stopping{};
    unsigned generation{},lanes{},prelude_waiters{};
    // Changed with the mutex held; idle() and polling callers read them without it.
    std::atomic<unsigned> active{};
    std::atomic<int> next{},last{};
    std::atomic<bool> in_prelude{};
    int prelude_next{},prelude_last{};unsigned prelude_running{};
    void* context{};
    Function function{};
    Prelude prelude{};
    std::exception_ptr error;
    std::fenv_t environment{};
#if defined(_M_X64) || defined(__x86_64__)
    unsigned mxcsr{};
#endif
    // Called with the mutex held. Items and rows are independent, so any chunk order yields the same pixels and
    // counter sums. Chunks shrink with the work left, so the last ones are short and lanes finish close together.
    // `rows` tells which phase the claimed chunk belongs to; false means nothing is left.
    bool claim(int& begin,int& end,bool& rows,std::unique_lock<std::mutex>& lock){
        if(prelude_next<prelude_last){
            ++active;++prelude_running;begin=prelude_next;
            end=prelude_next=std::min(prelude_last,prelude_next+std::max(1,(prelude_last-prelude_next)/int(2*lanes)));rows=false;return true;
        }
        if(in_prelude){
            // Rows wait for every item; the items still running are short, so poll them before sleeping.
            lock.unlock();const auto until=std::chrono::steady_clock::now()+std::chrono::microseconds(100);
            while(in_prelude.load(std::memory_order_acquire)&&std::chrono::steady_clock::now()<until)pause();
            lock.lock();
            if(in_prelude){++prelude_waiters;rows_open.wait(lock,[&]{return !in_prelude||stopping;});--prelude_waiters;}
            if(stopping)return false;
            if(prelude_next<prelude_last)return claim(begin,end,rows,lock);  // a new job started meanwhile
        }
        const int first=next,limit=last;if(first>=limit)return false;
        // A chunk reads only the triangles indexed for its rows, so the tail goes down to single rows: the last
        // chunks end close together and the caller seldom waits on a long one.
        ++active;begin=first;end=std::min(limit,first+std::max(1,(limit-first)/int(4*lanes)));next=end;rows=true;return true;
    }
    // Called with the mutex held after a claimed chunk ran (or threw).
    void finished(bool rows,std::exception_ptr failure){
        if(failure){if(!error)error=failure;prelude_next=prelude_last;next.store(last.load());}
        if(!rows&&!--prelude_running&&prelude_next>=prelude_last){
            int first=next,limit=last;
            if(prelude.rows&&!error)prelude.rows(prelude.context,first,limit);
            last=limit;next=first;in_prelude=false;
            if(prelude_waiters)rows_open.notify_all();
        }
        if(!--active)done.notify_one();
    }
    explicit State(unsigned requested){
        const auto hardware=std::thread::hardware_concurrency();
        lanes=requested?std::clamp(requested,1u,8u):std::clamp(hardware/2,1u,7u);
        try{for(unsigned lane=1;lane<lanes;++lane)workers.emplace_back([this,lane]{
            unsigned seen=0;std::unique_lock lock(mutex);
            while(true){
                ready.wait(lock,[&]{return stopping||generation!=seen;});if(stopping)return;
                Function work{};void* data{};Prelude items{};std::fenv_t floating{};
#if defined(_M_X64) || defined(__x86_64__)
                unsigned simd{};
#endif
                bool environment_set=false;int begin,end;bool rows;
                // A chunk's job cannot change while this lane holds it; a claim that waited may already see the next job.
                while(claim(begin,end,rows,lock)){
                    if(generation!=seen||!work){
                        seen=generation;work=function;data=context;items=prelude;floating=environment;environment_set=false;
#if defined(_M_X64) || defined(__x86_64__)
                        simd=mxcsr;
#endif
                    }
                    lock.unlock();
                    if(!environment_set){std::fesetenv(&floating);
#if defined(_M_X64) || defined(__x86_64__)
                        _mm_setcsr(simd);
#endif
                        environment_set=true;}
                    std::exception_ptr failure;
                    try{if(rows)work(data,begin,end,counts[lane]);else items.function(items.context,begin,end,counts[lane]);}catch(...){failure=std::current_exception();}
                    lock.lock();finished(rows,failure);
                }
                seen=generation;
            }
        });}catch(...){stop();throw;}
    }
    void stop(){ {std::lock_guard lock(mutex);stopping=true;}ready.notify_all();for(auto& worker:workers)if(worker.joinable())worker.join(); }
    ~State(){stop();}
};
RasterWorkers::RasterWorkers(unsigned lanes):state_(std::make_unique<State>(lanes)){}
RasterWorkers::~RasterWorkers()=default;
unsigned RasterWorkers::lanes()const{return state_->lanes;}
void RasterWorkers::start(int first,int last,void* context,Function function,Prelude prelude){
    // Lanes claim chunks; finish() waits only for chunks already claimed, never for lanes still waking.
    auto& s=*state_;std::lock_guard lock(s.mutex);s.counts={};s.error=nullptr;s.next=first;s.last=last;
    s.context=context;s.function=function;s.prelude=prelude;s.prelude_next=0;s.prelude_last=std::max(prelude.count,0);s.in_prelude=prelude.count>0;
    std::fegetenv(&s.environment);
#if defined(_M_X64) || defined(__x86_64__)
    s.mxcsr=_mm_getcsr();
#endif
    ++s.generation;
    s.ready.notify_all();
}
bool RasterWorkers::idle()const{const auto& s=*state_;return !s.in_prelude&&s.next>=s.last&&!s.active;}
RasterCounters RasterWorkers::finish(){
    auto& s=*state_;std::unique_lock lock(s.mutex);const auto function=s.function;auto* const context=s.context;const auto items=s.prelude;int begin,end;bool rows;
    while(s.claim(begin,end,rows,lock)){
        lock.unlock();std::exception_ptr failure;
        try{if(rows)function(context,begin,end,s.counts[0]);else items.function(items.context,begin,end,s.counts[0]);}catch(...){failure=std::current_exception();}
        lock.lock();s.finished(rows,failure);
    }
    std::optional<CostScope> waiting;
    if(s.active){
        waiting.emplace(Cost::GeWait);
        // Other lanes now hold only short chunks; polling them briefly avoids a kernel wake-up per job.
        lock.unlock();const auto until=std::chrono::steady_clock::now()+std::chrono::microseconds(100);
        while(s.active.load(std::memory_order_acquire)&&std::chrono::steady_clock::now()<until)pause();
        lock.lock();
    }
    s.done.wait(lock,[&]{return s.active==0;});if(s.error)std::rethrow_exception(s.error);
    RasterCounters total{};for(unsigned i=0;i<s.lanes;++i){const auto& c=s.counts[i];total.inputs+=c.inputs;total.colored_inputs+=c.colored_inputs;total.pixels+=c.pixels;total.colored_pixels+=c.colored_pixels;}return total;
}
}
