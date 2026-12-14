#pragma once
#include "psp_cost.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace pspnative {
class Kernel {
public:
    static void wake_idle();  // ends the current or next idle_sleep early; callable from any host thread
    explicit Kernel(psprecomp::Runtime& machine, const psprecomp::Elf32Image& image, unsigned base);
    ~Kernel();
    void boot(unsigned entry, std::string_view arguments);
    void bind(std::string library, unsigned nid, std::string name, std::function<void()> function);
    unsigned arg(unsigned index) const;
    unsigned new_uid() {return next_id_++;}
    void result(std::uint64_t value);
    std::uint64_t now() const;
    unsigned allocate(unsigned size, unsigned alignment=256, bool high=false);
    void release(unsigned address, unsigned size);
    std::string& working_directory();
    unsigned current_priority() const;
    bool can_run_io(unsigned priority) const;
    void tick();
    void delay(std::uint64_t usec, bool callbacks=false);
    unsigned create_event(std::string name,unsigned attributes,unsigned bits);
    void wait_device(std::function<std::optional<unsigned>()> poll,bool callbacks=false,unsigned event=0,unsigned mask=0);
    void notify(unsigned callback, unsigned argument);
    bool has_callback(unsigned id) const {return callbacks_.contains(id);}
    void invoke(unsigned entry, unsigned a0, unsigned a1, unsigned a2,std::function<void(unsigned)> finish={});
    bool interrupt(unsigned entry,unsigned a0,unsigned a1,unsigned gp);
    std::function<void()> pump;
    psprecomp::Runtime& machine;
    psprecomp::GuestMemory& memory;
    bool exited{};
    bool interrupts_enabled{true};
    bool volatile_locked{};
    bool dispatch_enabled() const {return dispatch_enabled_;}
    std::uint64_t ticks{};
    std::vector<std::string> hle_names;std::vector<std::uint64_t> hle_calls;  // per bound import, in bind order
    // Per import: threads found waiting in it at each 1 ms idle sleep (every guest thread blocked, GE idle).
    std::vector<std::uint64_t> idle_waits;
    bool host_busy{};
    unsigned compiled_sdk{}, compiler_version{}, exit_callback{};
    unsigned pll_mhz{222},cpu_mhz{222},bus_mhz{111};
    std::uint64_t power_idle_tick{};
private:
    friend class AotModules;
    std::map<unsigned,unsigned> prx_targets_;
    static void prx_jump(psprecomp::Runtime&,psprecomp::AllegrexContext&);
    enum class State { Dormant, Ready, Running, Waiting, Dead };
    enum class Wait { None=0, Sleep=1, Delay=2, Semaphore=3, Event=4, Mailbox=5, FixedPool=7, ThreadEnd=9, LwMutex=14, Device=-1 };
    struct WaitState {
        Wait type{};unsigned id{},count{},mode{},out{},timeout{};std::uint64_t due{};bool callbacks{};
        std::function<std::optional<unsigned>()> poll;
    };
    struct CallbackFrame {
        psprecomp::AllegrexContext cpu;
        std::optional<WaitState> wait;
        std::function<void(unsigned)> finish;
    };
    struct Thread {
        std::string name;
        std::string working_directory;
        psprecomp::AllegrexContext cpu{};
        State state{State::Dormant};
        Wait wait{Wait::None};
        unsigned entry{}, gp{}, stack{}, stack_size{}, priority{}, attributes{}, wakeups{};
        unsigned initial_priority{},preemptions{},releases{};
        std::uint64_t run_us{},scheduled_at{};
        unsigned wait_id{}, count{}, mode{}, out{}, timeout{};
        std::uint64_t due{}, order{};
        bool callbacks{};
        int exit_status{};
        std::vector<CallbackFrame> returns;
        std::function<std::optional<unsigned>()> poll;
        bool replace_context{};
        unsigned wait_hle{UINT32_MAX};  // import whose call made this thread wait
    };
    struct Semaphore { int count{}, maximum{}; unsigned attributes{}; };
    struct Event { unsigned bits{}, attributes{},initial{};std::string name; };
    struct Callback { unsigned owner{}, entry{}, argument{}, count{}, notify_arg{}; };
    struct Pool { unsigned base{}, stride{}, count{}, attributes{}, next{}; std::set<unsigned> free; };
    struct Mailbox { unsigned attributes{}; std::deque<unsigned> messages; };
    std::map<unsigned, unsigned> free_;
    std::map<unsigned, std::pair<unsigned,unsigned>> blocks_;
    std::map<unsigned, std::pair<unsigned,unsigned>> prx_blocks_;
    std::map<unsigned,unsigned> lwmutexes_; // kernel UID -> guest work area
    std::deque<unsigned> system_events_; // newest handler first
    std::map<unsigned, Thread> threads_;
    std::map<unsigned, Semaphore> semaphores_;
    std::map<unsigned, Event> events_;
    std::map<unsigned, Callback> callbacks_;
    std::map<unsigned, Pool> pools_;
    std::map<unsigned, Mailbox> mailboxes_;
    std::set<std::string> traced_;
    bool dispatch_enabled_{true};
    unsigned current_{}, next_id_{0x100}, gp_{}, return_pc_{}, callback_return_pc_{};
    unsigned interrupt_thread_{},calling_hle_{UINT32_MAX};
    std::uint64_t order_{};
    std::chrono::steady_clock::time_point epoch_{std::chrono::steady_clock::now()},next_observation_{};
    static void idle_sleep(std::uint64_t microseconds);  // host sleep while every guest thread waits
    unsigned new_thread(std::string name, unsigned entry, unsigned priority, unsigned stack_size, unsigned attributes,
                        unsigned stack_partition=2);
    unsigned allocate_firmware(unsigned partition,unsigned size,unsigned alignment,bool high);
    void start(unsigned id, unsigned size, unsigned pointer);
    void reserve(unsigned first, unsigned size);
    void schedule(bool rotate=false);
    void update_waiters();
    unsigned take_fpl(Pool& pool);
    void allocate_fpl(bool blocking,bool callbacks);
    void wait(Wait type, unsigned id, unsigned count, unsigned mode, unsigned out, unsigned timeout, bool cb);
    void wake(Thread& thread, unsigned result);
    bool event_match(Event& event, Thread& thread);
    void exit_thread(int status);
    void check_callbacks();
    bool has_pending_callback() const;
    void waiting_callback(unsigned id,Thread& thread);
    void register_services();
    static void trampoline(psprecomp::Runtime&, psprecomp::AllegrexContext&);
    static void dispatch_tick(psprecomp::Runtime&, psprecomp::AllegrexContext&);
};
}
