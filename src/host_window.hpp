#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <filesystem>

namespace pspnative {
struct ControllerState {unsigned buttons{};std::uint8_t x{128},y{128};};
class HostWindow {
public:
    HostWindow();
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
