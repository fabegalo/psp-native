#pragma once
#include <array>
#include "psp_cost.hpp"
#include "psp_profile.hpp"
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
    // The machine's memory must have the profile's sizes. `vsh` boots the XMB, whose partitions can differ.
    explicit Kernel(psprecomp::Runtime& machine, const psprecomp::Elf32Image& image, unsigned base,
                    const HardwareProfile& profile=psp_1000,bool vsh=false);
    ~Kernel();
    // The start thread a module asks for in module_start_thread_parameter (export 0x0F7C276C); a field it
    // leaves out or sets to zero keeps the module manager's default (priority 32, 256 KiB stack).
    struct StartThread {unsigned priority{32},stack_size{256*1024},attributes{};};
    void boot(unsigned entry, std::string_view arguments, StartThread thread);
    void boot(unsigned entry, std::string_view arguments){boot(entry,arguments,StartThread{});}
    // Firmware-internal calls on their own thread (init callbacks): entry(a0,a1,a2)
    // with gp; collect_call returns the exit status once it ended and frees it.
    unsigned start_call(std::string name,unsigned entry,unsigned gp,unsigned a0,unsigned a1,unsigned a2,
                        unsigned priority,unsigned stack_size,unsigned partition);
    bool call_done(unsigned uid) const;
    std::optional<int> collect_call(unsigned uid);
    // The registered system event handlers whose type mask (word 2) covers the event, newest first, as {entry, gp}.
    std::vector<std::pair<unsigned,unsigned>> system_event_handlers(unsigned event) const;
    void bind(std::string library, unsigned nid, std::string name, std::function<void()> function);
    // Binds library/nid to the service already bound as source_library/source_nid.
    // Used only where the original firmware exports one code address under both NIDs.
    bool alias(const std::string& library, unsigned nid, const std::string& source_library, unsigned source_nid);
    unsigned arg(unsigned index) const;
    // printf-family text from a guest format string and arguments starting at register index first.
    std::string format_guest(unsigned format,unsigned first) const;
    unsigned new_uid() {return next_id_++;}
    void result(std::uint64_t value);
    std::uint64_t now() const;
    unsigned allocate(unsigned size, unsigned alignment=256, bool high=false);
    // A block from the top of kernel partition 1, as sysmem and init keep their own state.
    unsigned allocate_kernel(unsigned size) {return allocate_firmware(1,size,256,true);}
    void release(unsigned address, unsigned size);
    std::string& working_directory();
    unsigned current_priority() const;
    bool can_run_io(unsigned priority) const;
    void tick();
    void delay(std::uint64_t usec, bool callbacks=false);
    unsigned create_event(std::string name,unsigned attributes,unsigned bits);
    // SceKernelIdListType of a live object, 0 for no such UID.
    unsigned object_type(unsigned id) const;
    // Sets bits of a guest event flag for a device; false when the UID is no event flag.
    bool set_event(unsigned id,unsigned bits) {
        const auto it=events_.find(id);if(it==events_.end())return false;
        it->second.bits|=bits;return true;
    }
    // `event` and `mask` name the kernel event a thread status reports for the wait; 0 takes the shared device event.
    void wait_device(std::function<std::optional<unsigned>()> poll,bool callbacks=false,unsigned event=0,unsigned mask=0);
    void notify(unsigned callback, unsigned argument);
    bool has_event_flag(unsigned id) const {return events_.contains(id);}
    bool has_callback(unsigned id) const {return callbacks_.contains(id);}
    unsigned callback_notifications(unsigned id) const {return callbacks_.at(id).count;}
    bool in_interrupt() const {return interrupt_thread_!=0;}
    // One line per live thread (uid, name, state, wait and the call that made it wait) for probe reports.
    std::string thread_summary() const;
    // sceKernelGetUserLevel of the current thread (kernel 8, user 0, VSH 4, ...).
    unsigned user_level() const {return (threads_.at(current_).attributes>>28)^8;}
    void invoke(unsigned entry, unsigned a0, unsigned a1, unsigned a2,std::function<void(unsigned)> finish={});
    // `prepare` may finish the handler's registers; `finish` takes the value it returns.
    bool interrupt(unsigned entry,unsigned a0,unsigned a1,unsigned gp,unsigned a2=0,
                   const std::function<void(psprecomp::AllegrexContext&)>& prepare={},std::function<void(unsigned)> finish={});
    std::function<void()> pump;
    psprecomp::Runtime& machine;
    psprecomp::GuestMemory& memory;
    const HardwareProfile& profile;
    const bool large_vsh;  // the XMB's own partitions on a model with 64 MiB
    // sysmem's partitions as this runtime serves them: 1 holds the kernel (the firmware's 1, 3 and 4), 5 is volatile
    // and 2 the user partition: 24 MiB, except in the XMB of a model with 64 MiB (sysmem+0x119a8). That boot gives
    // the kernel 8 MiB and the user 48 MiB, with 8 MiB of volatile memory at the end; a game there keeps the 32 MiB
    // layout and adds the kernel's 9 (24 MiB) and 8 (4 MiB, also named 12). 11 exists only with a boot flag.
    struct Partition {unsigned id{},base{},size{};};
    Partition partition(unsigned id) const;
    // The partition that holds a physical address; 0 for none.
    unsigned partition_at(unsigned address) const;
    bool kernel_address(unsigned address) const {const auto id=partition_at(memory.canonical(address));return id!=2&&id!=5;}
    bool exited{},exit_requested{};
    // sceKernelLoadExecVSH* (loadexec+0x2384): the reboot the session supervisor performs once the machine
    // stops. Fields follow loadexec+0x29A4's copy of SceKernelLoadExecVSHParam (args/argp, key defaulting
    // to "game", vshmain arguments for the next VSH boot, configuration file).
    struct LoadExecRequest {unsigned api{};std::string path,key,configuration;std::vector<std::uint8_t> arguments,vshmain_arguments,game_info;};
    // init+0xA8C: a boot's VSH parameter (boot parameter type 4) is copied into a kernel block whose size
    // becomes word 0, with 0x20 in word 1 and words 5 and 6 cleared; vshmain+0xF5F0 accepts only that form.
    static std::vector<std::uint8_t> vsh_parameter_block(std::vector<std::uint8_t> parameter);
    std::optional<LoadExecRequest> load_exec;
    // sceIoDevctl(device, command) without buffers, for loadexec+0x21E0's boot device permission check.
    std::function<std::int64_t(const std::string&,unsigned)> device_permission;
    bool interrupts_enabled{true};
    bool volatile_locked{};
    // Diagnostic: log every HLE call with its first arguments, caller and result (PSP_NATIVE_TRACE_ALL_HLE,
    // or a firmware savedata request under PSP_NATIVE_TRACE_SAVEDATA).
    bool trace_all_hle{};
    bool dispatch_enabled() const {return dispatch_enabled_;}
    std::uint64_t ticks{};
    std::vector<std::string> hle_names;std::vector<std::uint64_t> hle_calls;  // per bound import, in bind order
    // Per import: threads found waiting in it at each 1 ms idle sleep (every guest thread blocked, GE idle).
    std::vector<std::uint64_t> idle_waits;
    bool host_busy{};
    unsigned compiled_sdk{}, compiler_version{}, exit_callback{};
    std::array<std::uint8_t,8> qtgp2{};
    unsigned cache_mode{};  // coprocessor 0 register 24, bit 0; init clears it on a PSP-1000 and a PSP-2000
    // Main interrupt handlers (interruptman+0x123C). Only sources listed in
    // register_services() are accepted; none of them is raised yet.
    struct MainInterrupt {unsigned entry{},argument{},gp{};bool enabled{};};
    std::map<unsigned,MainInterrupt> main_interrupts;  // sceKernelSetQTGP2 record (strncpy of 8 bytes)
    unsigned pll_mhz{222},cpu_mhz{222},bus_mhz{111};
    std::uint64_t power_idle_tick{};
    // power.prx's tick handler (scePowerTick), which sysmem's sceKernelPowerTick forwards to.
    std::function<void(unsigned)> power_tick;
    unsigned application_type{};  // InitForKernel sceKernelApplicationType: 0x100 VSH, 0x200 game, 0 unset
    // sysmem's game information (+0x4AC), byte for byte; the VSH fills it before starting a title.
    // sysmem's SceKernelGameInfo: 0xDC bytes (size word first) in kernel memory. loadexec+0xAC8 passes it to
    // the next boot (boot parameter type 0x20) when its flags word (+4) is set; the seed is that copy.
    unsigned game_info();
    std::vector<std::uint8_t> carried_game_info();
    std::vector<std::uint8_t> game_info_seed;
private:
    friend class AotModules;
    std::map<unsigned,unsigned> prx_targets_;  // 0 once the exporting module is unloaded
    std::map<std::pair<std::string,unsigned>,std::pair<std::string,std::function<void()>>> services_;
    static void prx_jump(psprecomp::Runtime&,psprecomp::AllegrexContext&);
    // Suspended is READY|SUSPEND; a suspended waiting thread stays Waiting with suspended set (WAIT|SUSPEND).
    enum class State { Dormant, Ready, Running, Waiting, Dead, Suspended };
    enum class Wait { None=0, Sleep=1, Delay=2, Semaphore=3, Event=4, Mailbox=5, VarPool=6, FixedPool=7, MessagePipe=8, ThreadEnd=9, Mutex=13, LwMutex=14, Device=-1 };
    struct WaitState {
        Wait type{};unsigned id{},count{},mode{},out{},timeout{};std::uint64_t due{};bool callbacks{};
        std::function<std::optional<unsigned>()> poll;unsigned moved_to{};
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
        unsigned moved_to{};  // message pipes: where the bytes moved so far are stored, or 0
        std::uint64_t due{}, order{};
        bool callbacks{},suspended{};
        // sceKernelExitDeleteThread: removed (stack released) once another thread runs.
        bool delete_on_exit{},host_call{};
        int exit_status{static_cast<int>(0x800201a2)};  // DORMANT until started, then NOT_DORMANT until it ends
        std::vector<CallbackFrame> returns;
        std::function<std::optional<unsigned>()> poll;
        bool replace_context{};
        unsigned wait_hle{UINT32_MAX};  // import whose call made this thread wait
    };
    struct Semaphore { int count{}, maximum{}; unsigned attributes{}; int initial{}; std::string name; };
    struct Event { unsigned bits{}, attributes{},initial{};std::string name; };
    struct Callback { unsigned owner{}, entry{}, argument{}, count{}, notify_arg{}; };
    struct Pool { unsigned base{}, stride{}, count{}, attributes{}, next{}; std::set<unsigned> free; };
    struct Mailbox { unsigned attributes{}; std::deque<unsigned> messages; };
    // A ring of bytes. `started` is a waiter that already moved some: it stays ahead of better priorities.
    struct MessagePipe { std::string name; unsigned base{}, size{}, attributes{}, read{}, used{}, started{}; };
    // Variable-size pool: 8-byte granules, an 8-byte header per block, blocks
    // taken from the top of the highest free range that fits.
    struct VarPool { std::string name; unsigned base{}, size{}, attributes{}; std::map<unsigned,unsigned> free, used; };
    // An alarm (one deadline on the system clock) or a VTimer (its own clock, running while active).
    struct Timer {
        bool alarm{},active{};unsigned handler{},argument{},gp{};
        std::uint64_t base{},schedule{};  // the clock reads base, plus the system time while active
    };
    struct Mutex { std::string name; unsigned attributes{}, owner{}, initial{}; int count{}; };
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
    std::map<unsigned, MessagePipe> pipes_;
    Thread* pipe_waiter(unsigned id,const MessagePipe& pipe,bool receiving,unsigned* uid=nullptr);
    unsigned pipe_transfer(unsigned id,MessagePipe& pipe,bool receiving,unsigned& address,unsigned& left,bool whole);
    void use_pipe(bool receiving,bool blocking,bool callbacks);
    std::map<unsigned, VarPool> vpls_;
    std::map<unsigned, Mutex> mutexes_;
    std::map<unsigned, Timer> timers_;
    unsigned running_timer_{};  // whose handler is running
    std::set<std::string> traced_;
    bool dispatch_enabled_{true};
    unsigned object_records_{},object_record_{};  // recent sysmem UID blocks shown to drivers
    unsigned current_{}, next_id_{0x100}, gp_{}, return_pc_{}, callback_return_pc_{};
    unsigned device_event_{};  // shared by device waits whose service names no event
    unsigned interrupt_thread_{},calling_hle_{UINT32_MAX};
    std::uint64_t order_{};
    std::chrono::steady_clock::time_point epoch_{std::chrono::steady_clock::now()},next_observation_{};
    static void idle_sleep(std::uint64_t microseconds);  // host sleep while every guest thread waits
    unsigned new_thread(std::string name, unsigned entry, unsigned priority, unsigned stack_size, unsigned attributes,
                        unsigned stack_partition=2);
    unsigned game_info_{};
    unsigned allocate_firmware(unsigned partition,unsigned size,unsigned alignment,bool high);
    // The error a caller gets for asking a stack or pool from a partition it may not use, 0 when it may.
    unsigned partition_error(unsigned partition) const;
    void start(unsigned id, unsigned size, unsigned pointer);
    void reserve(unsigned first, unsigned size);
    void schedule(bool rotate=false);
    std::string object_name(unsigned address) const;  // up to 31 characters, as the firmware keeps of a longer name
    void update_waiters();
    std::uint64_t timer_due(const Timer& timer) const;  // system time of the next handler call, 0 for none
    void dispatch_timers();
    unsigned take_fpl(Pool& pool);
    void allocate_fpl(bool blocking,bool callbacks);
    unsigned take_vpl(VarPool& pool,unsigned size);
    void allocate_vpl(bool blocking,bool callbacks);
    void lock_mutex(bool blocking,bool callbacks);
    bool grant_mutex(Mutex& mutex,unsigned id);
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
