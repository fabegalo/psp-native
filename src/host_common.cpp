// Host window parts shared by the Win32 and SDL adapters.
#include "host_window.hpp"
#include "psprecomp/common.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>

namespace pspnative {
bool XInputHome::sample(unsigned buttons,ControllerState& state) {
    if(!(buttons&0x0080)){phase_=Phase::ready;return false;}  // XINPUT_GAMEPAD_RIGHT_THUMB
    if(phase_==Phase::wait_release)return false;
    state.special|=0x10000;
    const bool pressed=phase_==Phase::ready;
    phase_=Phase::held;
    return pressed;
}
void apply_gamepad(unsigned buttons,int x,int y,ControllerState& state) {
    constexpr std::pair<unsigned,unsigned> map[]={{0x0020,1},{0x0010,8},{0x0001,16},{0x0008,32},{0x0002,64},{0x0004,128},
        {0x0100,256},{0x0200,512},{0x8000,0x1000},{0x2000,0x2000},{0x1000,0x4000},{0x4000,0x8000}};
    for(auto [key,button]:map)if(buttons&key)state.buttons|=button;
    state.x=static_cast<std::uint8_t>((x+32768)>>8);
    state.y=static_cast<std::uint8_t>(std::clamp(32768-y,0,65535)>>8);
}
Area letterbox(int width,int height) {
    const int draw_width=std::max(0,std::min(width,height*480/272)),draw_height=draw_width*272/480;
    const int left=(width-draw_width)/2,top=(height-draw_height)/2;
    return {left,top,left+draw_width,top+draw_height};
}
std::array<Area,4> letterbox_bars(int width,int height) {
    const auto image=letterbox(width,height);
    return {Area{0,0,width,image.top},Area{0,image.bottom,width,height},
            Area{0,image.top,image.left,image.bottom},Area{image.right,image.top,width,image.bottom}};
}
unsigned window_scale() {
    const auto* text=std::getenv("PSP_NATIVE_WINDOW_SCALE");
    if(!text)return 2;
    if(text[0]<'1'||text[0]>'4'||text[1])throw psprecomp::Error("PSP_NATIVE_WINDOW_SCALE must be from 1 to 4");
    return static_cast<unsigned>(text[0]-'0');
}
void write_capture(const std::filesystem::path& directory,std::span<const std::uint32_t> pixels) {
    std::filesystem::create_directories(directory);
    unsigned count=0;
    for(const auto& entry:std::filesystem::directory_iterator(directory))
        if(entry.is_regular_file()&&++count>=200)throw psprecomp::Error("Frame capture diagnostic limit reached");
    const auto tick=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto path=directory/(std::to_string(tick)+"-frame.bmp");
    if(std::filesystem::exists(path))throw psprecomp::Error("Cannot create a new private frame capture");
    // A top-down 32-bit BI_RGB bitmap: a 14-byte file header and a 40-byte BITMAPINFOHEADER, little-endian.
    std::array<std::uint8_t,54> header{'B','M'};
    auto put=[&](std::size_t at,std::uint32_t value){for(unsigned i=0;i<4;++i)header[at+i]=static_cast<std::uint8_t>(value>>(8*i));};
    const auto bytes=static_cast<std::uint32_t>(pixels.size_bytes());
    put(2,54+bytes);put(10,54);put(14,40);put(18,480);put(22,static_cast<std::uint32_t>(-272));put(26,1|32<<16);put(34,bytes);
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(header.data()),header.size());
    file.write(reinterpret_cast<const char*>(pixels.data()),bytes);
    if(!file.flush())throw psprecomp::Error("Cannot finish private frame capture");
}
}
