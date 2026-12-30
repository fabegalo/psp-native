#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <filesystem>

namespace pspnative {
// special holds kernel-only buttons (HOME 0x10000) that user-mode reads never see.
struct ControllerState {unsigned buttons{};std::uint8_t x{128},y{128};unsigned special{};};
// Preserve the held level for firmware ctrl, but latch only the press for direct sessions.
class XInputHome {
public:
    bool sample(unsigned buttons,ControllerState& state);
    void reset(){phase_=Phase::wait_release;}
private:
    enum class Phase {ready,held,wait_release};
    Phase phase_{Phase::ready};
};
// The 480x272 image scaled to fit a client area, centred, and the black bars around it.
struct Area {int left{},top{},right{},bottom{};};
Area letterbox(int width,int height);
std::array<Area,4> letterbox_bars(int width,int height);
// Adapter helpers: XInput button bits and left-stick axes to PSP state, the initial scale, a private frame bitmap.
void apply_gamepad(unsigned buttons,int x,int y,ControllerState& state);
unsigned window_scale();
void write_capture(const std::filesystem::path& directory,std::span<const std::uint32_t> pixels);
class HostWindow {
public:
    explicit HostWindow(std::string_view console="PSP-1000");  // the model its title names
    ~HostWindow();
    void show();
    void pump();
    void present(std::span<const std::uint32_t> pixels);
    void capture(const std::filesystem::path& directory) const;
    ControllerState controls() const;
    bool take_home();
    bool take_raster_toggle();
    bool closing() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
