#pragma once
// When the map may keep its cities, fronts and roads for another picture. Free of game dependencies.
#include "gui_pace.hpp"
#include <cstdint>
#include <cstring>
#include <utility>

namespace v3mac::map_pace {

using gui_pace::interval;

struct View { unsigned char bytes[36]; };  // where the camera stands and where it looks

struct Picture {
    const void* map;
    std::int64_t now;  // milliseconds
    bool racing;       // highest speed, not paused
    bool pressed;      // a key or mouse button moments ago
    View view;
};

class Rest {
public:
    // Whether this picture may show the cities, fronts and roads of an earlier one.
    bool keep(const Picture& p, int interval) {
        const bool still = map_ == p.map && !std::memcmp(&view_, &p.view, sizeof view_);
        map_ = p.map, view_ = p.view;
        if (still && p.racing && !p.pressed && p.now >= at_ && p.now - at_ < interval) return true;
        at_ = p.now;
        return false;
    }

private:
    const void* map_ = nullptr;
    View view_{};
    std::int64_t at_ = 0;
};

// Smoke, dust and fire: their steps grow longer while the camera rests, whatever the frame rate.
class Steps {
public:
    // The length of the step to take now, or 0 to leave it to a later picture.
    double take(double seconds, bool resting, bool idle) {
        missed_ += seconds;
        if (resting && missed_ >= 0 && missed_ < (idle ? .15 : .09)) return 0;
        return std::exchange(missed_, 0.);
    }

private:
    double missed_ = 0;
};

} // namespace v3mac::map_pace
