#pragma once
#include <array>
#include <chrono>
#include <cstdint>

namespace pspnative {
// Exclusive host time per runtime component. Time outside every scope is guest AOT code.
enum class Cost : unsigned {Guest,Scheduler,Host,Ge,GeWait,Present,Idle,Kernel,Audio,Video,Io,Other,Count};
inline constexpr const char* cost_names[]{"guest","sched","host","ge","gewait","present","idle","kernel","audio","video","io","other"};
// One clock per host thread: the machine thread's feeds the Perf line, the GE thread publishes its own (see
// GeServices::thread_costs). Raster workers and the PCM thread never enter a scope. gewait is the GE-executing
// thread blocked on raster lanes after it ran out of rows to claim itself.
class CostClock {
public:
    using Totals=std::array<std::uint64_t,unsigned(Cost::Count)>;
    static CostClock& instance(){static thread_local CostClock clock;return clock;}
    void enter(Cost cost){charge();stack_.at(depth_)=current_;++depth_;current_=cost;}
    void leave(){charge();current_=stack_[--depth_];}
    Totals snapshot(){charge();return totals_;}
private:
    using Clock=std::chrono::steady_clock;
    void charge(){const auto now=Clock::now();totals_[unsigned(current_)]+=std::chrono::duration_cast<std::chrono::nanoseconds>(now-last_).count();last_=now;}
    Clock::time_point last_=Clock::now();
    Cost current_{Cost::Guest};
    unsigned depth_{};
    std::array<Cost,64> stack_{};
    Totals totals_{};
};
class CostScope {
public:
    explicit CostScope(Cost cost){CostClock::instance().enter(cost);}
    ~CostScope(){CostClock::instance().leave();}
    CostScope(const CostScope&)=delete;
    CostScope& operator=(const CostScope&)=delete;
};
}
