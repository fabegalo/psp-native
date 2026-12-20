#pragma once
#if __has_include(<native_achievements.hpp>)
#include <native_achievements.hpp>
#include <psprecomp/guest_memory.hpp>
#include <cstdlib>
#include <filesystem>

namespace pspnative {
// Owned by a single game boot. Session teardown precedes destruction of RAM.
// Only interactive play from a verified disc may use a saved account.
template<class Client = native_ra::Session>
class GameAchievements {
public:
    void start(const std::filesystem::path& disc, unsigned seconds, std::uint64_t presentations,
               const char* input = std::getenv("PSP_NATIVE_INPUT_FILE")) noexcept {
        if(disc.empty() || seconds || (input && *input)) return;
        try {
            const auto utf8 = disc.u8string();
            client_.start(native_ra::Console::PSP, reinterpret_cast<const char*>(utf8.c_str()));
            last_ = presentations;
            started_ = true;
        } catch (...) {} // An unrepresentable media path must not stop the game.
    }

    void pump(std::uint64_t presentations, const psprecomp::GuestMemory& memory) noexcept {
        if(!started_ || last_ == presentations) return;
        last_ = presentations;
        // One sample per scanout, even when the image repeats. Physical RAM
        // starts at 0x08000000. Observers must never flush the guest D-cache.
        static_assert(psprecomp::GuestMemory::kPhysicalBase == 0x08000000u);
        client_.frame({memory.bytes().data(), memory.size()});
    }
private:
    Client client_;
    std::uint64_t last_{};
    bool started_{};
};
} // namespace pspnative
#endif
