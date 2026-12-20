#include "psp_achievements.hpp"
#include <array>
#include <cstdlib>
#include <string_view>

namespace {
void check(bool success) { if(!success) std::abort(); }

struct Probe {
    static inline unsigned starts{}, frames{}, stops{};
    bool running{};
    void start(native_ra::Console console, const char* path) {
        check(console == native_ra::Console::PSP);
        check(std::string_view(path) == "UMD-\xC3\xA1.iso");
        running = true;
        ++starts;
    }
    void frame(native_ra::Memory memory) {
        check(running && memory.size == 32u << 20 && !memory.extra_size);
        std::array<std::uint8_t, 4> word{};
        check(memory.read(0x00800000, word.data(), 4) == 4);
        check(word[0] == 0x78 && word[3] == 0x12);
        check(memory.read(0, word.data(), 1) == 1 && word[0] == 0x42);
        check(memory.read(memory.size - 1, word.data(), 1) == 1 && word[0] == 0x55);
        check(!memory.read(memory.size - 1, word.data(), 2));
        check(!memory.read(0x02000000, word.data(), 1));
        ++frames;
    }
    ~Probe() { if(running) ++stops; }
};
}

int main() {
    psprecomp::GuestMemory memory;
    memory.store8(0x08000000, 0x42);
    memory.store32(0x08800000, 0x12345678);
    memory.store8(0x09ffffff, 0x55);
    memory.enable_data_cache();
    memory.store32(0x08800000, 0xffffffff);
    const auto before = memory.cache_statistics();
    const std::filesystem::path disc = L"UMD-\u00e1.iso";
    using Game = pspnative::GameAchievements<Probe>;
    {
        Game offline;
        offline.start({}, 0, 0, nullptr);
        offline.start(disc, 0, 0, "input.txt");
        offline.start(disc, 60, 0, nullptr);
        offline.pump(1, memory);
        check(!Probe::starts && !Probe::frames);
    }
    for(int i = 0; i < 2; ++i) {
        Game game;
        game.start(disc, 0, 11, nullptr);
        game.pump(11, memory);
        game.pump(12, memory);
        game.pump(12, memory);
        game.pump(13, memory);
    }
    check(Probe::starts == 2 && Probe::frames == 4 && Probe::stops == 2);
    const auto after = memory.cache_statistics();
    check(before.writebacks == after.writebacks && before.invalidations == after.invalidations);
    check(memory.load32(0x08800000) == 0xffffffff);
}
