#include "features.hpp"
#include "pace.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstring>

// The main loop does two things in turn: the logic step, which posts the next tick once the last one
// is done, and the picture. The picture takes 15 to 30 ms, mostly waiting for the display, so a tick
// that takes 10 ms is followed by idle time, and each picture holds the world lock for a while. With
// nobody at the keyboard, the loop goes on without a picture until the next one is due.
namespace v3mac::frame_pace {
namespace {

using Picture = void (*)(void* idler);
Picture target, native;
std::atomic<std::uint64_t> drawn, skipped;

constexpr std::size_t kApplication = 0x28, kStep = 0x4c0, kFrame = 0x4c8;  // seconds since the last pass of the loop; its number

double& step(void* idler) { return *reinterpret_cast<double*>(read<char*>(idler, kApplication) + kStep); }
std::uint64_t& frame(void* idler) { return *reinterpret_cast<std::uint64_t*>(read<char*>(idler, kApplication) + kFrame); }

void on_picture(void* idler) {
    static std::int64_t last = 0;  // main thread only
    static double missed = 0;
    const auto start = pace::now();
    if (!multiplayer() && pace::idle() && pace::racing()) {
        if (const auto rest = pace::rest(start, last, pace::frame_interval())) {
            missed += step(idler);
            // Pictures must follow each other in number, or the map takes this for a pause and
            // colours every province again, with the world locked.
            --frame(idler);
            if (counting()) skipped.fetch_add(1, std::memory_order_relaxed);
            return pace::sleep_until_tick_ends(rest);
        }
    }
    // Animations and the camera move by the time since the last picture, not the last pass.
    double& time = step(idler);
    const double own = time;
    time += missed;
    missed = 0;
    native(idler);
    time = own;  // the music is updated on every pass
    last = pace::drawn_at(start, pace::now(), pace::frame_interval());
    if (counting()) drawn.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    symbols.push_back({"__ZN24CIngameInterfaceIdlerGfx14UpdateOneFrameEv", reinterpret_cast<void**>(&target)});
    hooks.push_back({&target, reinterpret_cast<void*>(on_picture), reinterpret_cast<void**>(&native)});
}

void report() { log("frame_pace drawn=%llu skipped=%llu", drawn.load(), skipped.load()); }

} // namespace v3mac::frame_pace
