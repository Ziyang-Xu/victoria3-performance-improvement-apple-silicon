#pragma once
// Tells a sound mixer that stands still from one that runs. Free of game dependencies.
#include <cstdint>

namespace v3mac::sound_guard {

class MixerClock {
public:
    // The samples mixed so far, and the time in milliseconds. A mixer that mixed nothing between two
    // looks at least three seconds apart stands still.
    bool stands(std::uint64_t samples, std::int64_t now) {
        if (!looked_ || samples != samples_) looked_ = true, samples_ = samples, since_ = now;
        return now - since_ >= 3000;
    }

private:
    bool looked_ = false;
    std::uint64_t samples_ = 0;
    std::int64_t since_ = 0;
};

} // namespace v3mac::sound_guard
