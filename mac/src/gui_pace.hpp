#pragma once
// When the interface may keep its numbers for another frame. Free of game dependencies.
#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace v3mac::gui_pace {

inline constexpr int kDefault = 200, kMaximum = 1000;

inline int interval(const char* text) {
    if (!text || !*text) return kDefault;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    return *end ? kDefault : static_cast<int>(std::clamp(value, 0L, long{kMaximum}));
}

// Somebody at the mouse sees new numbers sooner, but no sooner than the days go by.
inline int due(int interval, bool idle) { return idle ? interval : interval / 2; }

struct Frame {
    const void* context;
    std::int64_t now;  // milliseconds
    bool pressed;      // a key, a mouse button or the wheel a moment ago
    bool racing;
    bool changed;      // the layout is to be rebuilt, or another widget has the focus
};

class Refresh {
public:
    bool keep(const Frame& f, int interval) const {
        return context_ == f.context && !f.pressed && f.racing && !f.changed && f.now >= at_ && f.now - at_ < interval;
    }
    void done(const Frame& f) { context_ = f.context, at_ = f.now; }

private:
    const void* context_ = nullptr;
    std::int64_t at_ = 0;
};

} // namespace v3mac::gui_pace
