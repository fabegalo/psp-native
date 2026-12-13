#pragma once
#include "content.hpp"
#include <span>
#include <string_view>

namespace pspnative {
std::string module_digest(std::span<std::uint8_t> bytes);
// Windows session adapter: bind the mounted original to the offline-prepared module.
bool disc_contains_module(Content& disc, std::span<const std::uint8_t> elf, std::string_view source_sha256);
}
