#pragma once
#include "host_window.hpp"
#include <chrono>
#include <optional>
#include <string>
#include <utility>

namespace pspnative {
class HostAutomation {
public:
    using Clock=std::chrono::steady_clock;
    explicit HostAutomation(std::filesystem::path file):file_(std::move(file)){}
    std::optional<ControllerState> update(Clock::time_point now);
    std::uint64_t sequence()const{return sequence_;}
private:
    std::filesystem::path file_;
    std::string last_text_,last_error_;
    std::uint64_t sequence_{};
    ControllerState state_;
    Clock::time_point next_read_{},release_{};
    void reject(const char* reason);
};
}
