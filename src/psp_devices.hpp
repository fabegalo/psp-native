#pragma once
#include "psp_kernel.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pspnative {
// Kernel driver services that original flash modules (VSH, impose, vshbridge)
// import from drivers the runtime does not execute. Each service mirrors the
// state of the corresponding 6.61 driver for the PSP-1000 (01g) variants; values a
// driver reads from hardware at init are recorded with their source.
class DriverServices {
public:
    explicit DriverServices(Kernel& kernel);
    // codec_01g output state: volume step 0..30 (0 at power-on, silent until the
    // firmware applies the registry volume), attenuation table row and mute.
    unsigned codec_volume() const {return codec_volume_;}
    bool codec_muted() const {return codec_muted_;}
private:
    Kernel& kernel_;
    unsigned codec_volume_{},codec_row_{};
    // hpremote state+0x1EC..0x1FC: pressed and released edges, keys seen down and up, and remote samples
    // since the last read. Only remote key packets write it; the host console never attaches a remote.
    std::array<unsigned,4> hprm_latch_{};unsigned hprm_samples_{};
    std::uint8_t hprm_output_{};
    bool codec_muted_{};
};
class DeviceServices {
public:
    DeviceServices(Kernel& kernel,bool disc_present);
    ~DeviceServices();
    void savedata_kirk();
    // KIRK 0x0E's host entropy: fills every byte or returns false. The system source (BCryptGenRandom or getentropy)
    // unless a test replaces it to exercise the provider failure and the sample limit.
    using EntropySource=bool(*)(std::uint8_t* bytes,std::size_t size);
    static bool system_entropy(std::uint8_t* bytes,std::size_t size);
    static constexpr unsigned entropy_attempts=8;  // samples drawn before an invalid run stops the machine
    void use_entropy_source(EntropySource source){entropy_=source;}
    void bind_vsh_boot();
    void bind_game_boot();
    // A mesg_led resource container and the plaintext decrypted outside the runtime (scripts/psp.py).
    void add_decrypted_resource(std::vector<std::uint8_t> container,std::vector<std::uint8_t> plaintext);
    // The console's own IdStorage leaves (512 bytes per key), imported by the user from their PSP.
    // Without them the logical console reports unformatted IdStorage.
    void load_idstorage(std::map<unsigned,std::vector<std::uint8_t>> leaves);
    // The logical console's regional configuration when it holds no original IdStorage: only chkreg's UMD
    // region table (keys 0x102-0x106 and copies 0x122-0x126). No certificate, serial, MAC or other key exists,
    // so their readers keep the missing-key error. "us": PSP-1000 (01g) North America.
    void configure_region(const std::string& region);
    enum class IdStorageSource{absent,regional,original};
    IdStorageSource idstorage_source()const{return idstorage_source_;}
    // Media Engine boot control of me_wrapper. Codec work stays in the HLE media services;
    // this tracks the booted ME image, which must exist in flash0.
    // Ends the init boot phase: callbacks from sceKernelSetInitCallback, ordered by
    // list (levels 0-3, then 4+) and level as init.prx runs them, as {entry, gp}.
    std::vector<std::pair<unsigned,unsigned>> finish_init();
    void load_font_registry(const psprecomp::Elf32Image& vsh);
    void pump();
private:
    void bind_init_callbacks();
    Kernel& kernel_;
    EntropySource entropy_{&system_entropy};
    std::array<unsigned,16> power_callbacks_{};
    unsigned power_locks_{},power_flags_{0x1000|0x80|100},umd_callback_{},umd_error_{};
    bool disc_present_{},disc_active_{};
    // umdman's disc replacement state (-0x5A58): 1 prohibited, 2 permitted.
    std::optional<unsigned> umd_replace_;
    // usb.prx without a cable: the bus driver can start and stop, its state stays 0x111 (deactivated, cable
    // disconnected, no connection) and one state callback may be registered.
    unsigned dma_operations_{};  // dmacman pool, its free list head after the 32 records
    bool usb_bus_started_{},usb_active_{},usb_accessory_{},usb_accessory_request_{};
    // The controller of a console that has one: usb_host's bus, bsman's radio switch, volume and per-device settings.
    void bind_bluetooth();
    bool usb_host_{},bluetooth_on_{};unsigned bluetooth_volume_{};std::array<unsigned,8> bluetooth_settings_{};
    std::uint64_t bluetooth_search_end_{};std::array<unsigned,6> bluetooth_listeners_{};
    unsigned usb_cancels_{};
    std::vector<unsigned> usb_registered_,usb_started_;  // class drivers (sceUsbbdRegister descriptors)
    // Bus 0x200 active or 0x100, cable 0x10 unplugged, connection 1 idle: no host computer is ever attached.
    unsigned usb_state() const {return (usb_active_?0x200u:0x100u)|0x11u;}
    std::vector<std::pair<std::vector<std::uint8_t>,std::vector<std::uint8_t>>> decrypted_resources_;
    std::map<unsigned,std::vector<std::uint8_t>> idstorage_;
    IdStorageSource idstorage_source_{IdStorageSource::absent};
    unsigned read_idstorage_leaf(unsigned key,unsigned output,unsigned offset,unsigned size);
    std::optional<unsigned> usb_callback_;
    std::array<int,10> system_parameters_{0,0,0,1,2,0,0,0,1,1};
    // sceRtcSetConf words; original rtc local time is UTC plus words 2 and 3 in minutes.
    std::optional<std::array<unsigned,4>> rtc_conf_;
    std::optional<unsigned> rtc_callback_;
    std::uint64_t rtc_alarm_{};
    bool rtc_alarmed_{};
    static std::uint64_t rtc_tick();
    unsigned power_suspend_word_{},power_request_{};
    // The system events of a sleep that ends at once (scePower_driver_D79B0122), one handler at a time.
    struct Sleep {unsigned step{},call{},tries{};bool busy{};std::uint64_t next{};std::vector<std::pair<unsigned,unsigned>> handlers;};
    std::optional<Sleep> sleep_;unsigned sleep_block_{};
    void advance_sleep();
    unsigned impose_language_{1},impose_buttons_{1};
    std::array<unsigned,2> impose_record_{};
    bool init_running_{};
    unsigned umd_resume_mode_{};
    struct InitCallback {unsigned entry,level,gp;};
    std::vector<InitCallback> init_callbacks_;
    unsigned registry_users_{},next_category_{1};
    // power_01g idle timers, evaluated by its VBlank subinterrupt handler: a slot
    // calls entry(slot, elapsed, argument) once idle reaches threshold, and
    // entry(slot, 0, argument) when activity follows. On AC power slots without
    // flag 0x100 restart every VBlank; scePowerTick(0) skips flag 0x200.
    struct IdleSlot {unsigned flags{},entry{},gp{},argument{};bool reset{};int fired{};std::uint64_t start{},threshold{};};
    struct IdleCall {unsigned entry,slot,elapsed,gp,argument;};
    std::array<IdleSlot,8> idle_{};
    unsigned idle_enabled_{0xff};
    std::uint64_t idle_now_{},idle_vblank_{};
    std::deque<IdleCall> idle_calls_;
    std::map<unsigned,std::string> categories_;
    struct FontKey {std::string category,name;unsigned type,size,value;std::string text;};
    std::vector<FontKey> font_keys_;
    void register_registry();
    unsigned umd_state() const;
    void power_tick(unsigned type);
};
}
