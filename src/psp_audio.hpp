#pragma once
#include "psp_kernel.hpp"
#include <memory>

namespace pspnative {
class AudioServices {
public:
    explicit AudioServices(Kernel& kernel);
    ~AudioServices();
    struct Statistics {std::uint64_t submitted{},played{},nonzero{};};
    Statistics statistics() const;
private:
    struct State;
    Kernel& kernel_;
    std::unique_ptr<State> state_;
    void output(bool panned,bool blocking);
};
}
