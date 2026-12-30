#pragma once
#include <cstdint>
#include <string_view>

namespace pspnative {
// One physical console. The firmware picks its _NNg driver variants by `generation` and its own model branches
// by `model`, the value sceKernelGetModel returns (popsman adds one to it to name /kd/pops_NNg.prx).
struct HardwareProfile {
    std::string_view name,title,generation;
    unsigned model{};
    std::uint32_t ram_size{},edram_size{};
    std::uint32_t index_tag{};    // the container tag mesg_led_NNg accepts for vsh/etc/index_NNg.dat
    std::uint32_t remote_state{}; // what sceHprmInit leaves in hpremote_NNg's state word (+0x1BC)
    bool video_out{};             // display_NNg has a TV encoder and hpremote_NNg an accessory that answers
    bool microphone{};            // hpremote_NNg tells every user caller that a microphone is present
    bool panel_modes{};           // display_NNg drives an LCD with two colour spaces and an adaptive backlight
    bool internal_storage{};      // eflash_NNg and fatmsef: a second FAT volume, ef0:, and no UMD drive
    bool bluetooth{};             // usb_host and bsman: a Bluetooth controller on the internal USB bus
    bool slider{};                // ctrl.prx+0x2AC: the screen slides over the buttons, and syscon reports it open
};
inline constexpr HardwareProfile psp_1000{"psp-1000","PSP-1000","01g",0,0x02000000,0x00200000,0x0B2B90F0,0x31};
inline constexpr HardwareProfile psp_2000{"psp-2000","PSP-2000","02g",1,0x04000000,0x00400000,0x0B2B91F0,0x1131,true};
// The first PSP-3000. The later 04g, 07g and 09g boards have other panel, codec and pops variants of the same functions.
inline constexpr HardwareProfile psp_3000{"psp-3000","PSP-3000","03g",2,0x04000000,0x00400000,0x0B2B92F0,0x11131,true,true,true};
// The PSP Go. Its firmware is a separate update package; every module without _05g in its name is the same file.
inline constexpr HardwareProfile psp_go{"psp-go","PSP Go","05g",4,0x04000000,0x00400000,0x0B2B93F0,0x31033,true,true,true,true,true,true};
// The PSP Street, from the same update package as the other models with a drive. Its display_11g has neither the
// encoder nor the panel modes, no wlanfirm_11g exists, and mesg_led_11g is mesg_led_03g with the same tag.
inline constexpr HardwareProfile psp_street{"psp-street","PSP Street","11g",10,0x04000000,0x00400000,0x0B2B92F0,0x20033};
// PSP_NATIVE_MODEL, which scripts/psp.py sets from --model; the PSP-1000 without it.
const HardwareProfile& selected_profile();
}
