#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

namespace pspnative::host {
// A path from the environment; empty when unset. Windows reads it wide, so non-ASCII user folders stay intact.
inline std::filesystem::path env_path(const char* name) {
#ifdef _WIN32
    const auto* value=_wgetenv(std::wstring(name,name+std::char_traits<char>::length(name)).c_str());
#else
    const auto* value=std::getenv(name);
#endif
    return value?std::filesystem::path(value):std::filesystem::path{};
}
}
