#include "content.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
int run(const std::vector<std::filesystem::path>& args) {
    if (args.size() == 2 && args[1] == "--version") {
        std::cout << "psp-content " << PSP_NATIVE_VERSION << '\n';
        return 0;
    }
    if (args.size() < 3) {
        std::cerr << "Usage: psp-content inspect <ISO/PBP/ELF/PRX>\n"
                     "       psp-content extract <source> <entry> <new-output>\n";
        return 2;
    }
    pspnative::Content source(args[2]);
    const auto command = args[1].string();
    if (command == "inspect" && args.size() == 3) {
        std::cout << "{\"container\":" << pspnative::json_string(source.container()) << ",\"entries\":[";
        bool first = true;
        for (const auto& entry : source.entries()) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "\n{\"path\":" << pspnative::json_string(entry.path)
                << ",\"offset\":" << entry.offset << ",\"size\":" << entry.size
                << ",\"format\":" << pspnative::json_string(source.format(entry)) << '}';
        }
        std::cout << "\n]}\n";
        return 0;
    }
    if (command == "extract" && args.size() == 5) {
        const auto name = args[3].generic_string();
        const auto found = std::find_if(source.entries().begin(), source.entries().end(), [&](const auto& e) { return e.path == name; });
        if (found == source.entries().end()) throw std::runtime_error("Entry not found");
        source.extract(*found, args[4]);
        std::cout << "Extracted " << found->size << " bytes\n";
        return 0;
    }
    throw std::runtime_error("Unknown command or invalid arguments");
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        std::vector<std::filesystem::path> args;
        for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);
        return run(args);
    } catch (const std::exception& e) {
        std::cerr << "psp-content: " << e.what() << '\n';
        return 1;
    }
}
