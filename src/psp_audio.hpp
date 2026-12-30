#pragma once
#include <array>
#include "psp_kernel.hpp"
#include <memory>

namespace pspnative {
class AudioServices {
public:
    explicit AudioServices(Kernel& kernel);
    ~AudioServices();
    void pump();
    struct Statistics {std::uint64_t submitted{},played{},nonzero{},mixed{},sent{},device{},padding{},clipped{},empty{},drained{};std::array<std::uint64_t,8> channel_submitted{},channel_samples{};};
    Statistics statistics() const;
private:
    struct State;
    Kernel& kernel_;
    std::unique_ptr<State> state_;
    void output(bool panned,bool blocking);
    void bind_input();
    void pump_input();
};
}
