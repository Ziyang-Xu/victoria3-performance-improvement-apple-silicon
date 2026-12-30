#include "features.hpp"
#include "map_pace.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <utility>

// For every picture the map takes over what has changed in the world: buildings and companies in the
// cities, troops along the fronts, battles at sea, the ground beneath them, arrows of supply routes.
// The world is locked meanwhile. At the highest speed a week passes within a second and something
// always has changed. As long as the camera rests, most pictures keep all that of the one before. The
// camera, ships, names, borders and animations go on in every picture; smoke, dust and fire take fewer
// but longer steps then, as they may need more time than all the rest.
namespace v3mac::map_pace {
namespace {

using Update = void (*)(void* map, const void* camera, float seconds);
using Part = void (*)(void* manager);
using Timed = void (*)(void* manager, float seconds);
Update native_update;
Part native_ground, native_front, native_arrows, native_battles;
Timed native_city;
using Particles = void (*)(void* particles, double seconds);
Particles native_particles;

constexpr std::size_t kView = 0x270;       // CJominiCamera: position, direction, up
constexpr std::size_t kRepaint = 0x960;    // CGraphicalMap: the whole ground is to be painted again
constexpr std::size_t kCityFlags = 0x388;  // CCityGraphicsManager: 1 and 2: all cities are to be built again
int milliseconds = 0;
std::atomic<bool> keeping = false;  // set before the map starts the tasks that ask for it
std::atomic<std::uint64_t> kept, renewed, delayed;

void on_update(void* map, const void* camera, float seconds) {
    static Rest rest;  // one map, one picture at a time
    Picture picture{map, pace::now(), !multiplayer() && pace::racing(), pace::recently_pressed(), {}};
    std::memcpy(&picture.view, static_cast<const char*>(camera) + kView, sizeof picture.view);
    const bool keep = rest.keep(picture, pace::idle() ? milliseconds * 2 : milliseconds);
    keeping.store(keep, std::memory_order_release);
    (keep ? kept : renewed).fetch_add(1, std::memory_order_relaxed);
    native_update(map, camera, seconds);
}

bool resting() { return keeping.load(std::memory_order_acquire); }

void on_ground(void* map) {
    if (!resting() || read<std::uint8_t>(map, kRepaint)) native_ground(map);
}

void on_front(void* manager) {
    if (!resting()) native_front(manager);
}

void on_arrows(void* graphics) {
    if (!resting()) native_arrows(graphics);
}

// Which ships take part in the battles at sea, and how damaged they are. How they move goes on.
void on_battles(void* manager) {
    if (!resting()) native_battles(manager);
}

void on_city(void* manager, float seconds) {
    static float missed = 0;
    if (resting() && !(read<std::uint8_t>(manager, kCityFlags) & 3)) {
        missed += seconds;
        return;
    }
    native_city(manager, seconds + std::exchange(missed, 0.f));
}

// Drawing uses what the last step left behind, and whatever starts or stops waits in a queue.
void on_particles(void* particles, double seconds) {
    static Steps steps;
    const double step = steps.take(seconds, resting(), pace::idle());
    if (step == 0 && seconds != 0) delayed.fetch_add(1, std::memory_order_relaxed);
    else native_particles(particles, step);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    milliseconds = interval(std::getenv("V3PERF_MAP_MS"));
    if (!milliseconds) return;
    static void* targets[7];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN13CGraphicalMap6UpdateERK13CJominiCameraf", on_update, native_update);
    hook("__ZN13CGraphicalMap25UpdateDynamicTerrainQueueEv", on_ground, native_ground);
    hook("__ZN20CCityGraphicsManager6UpdateEf", on_city, native_city);
    hook("__ZN21CFrontGraphicsManager6UpdateEv", on_front, native_front);
    hook("__ZN21CNavalGraphicsManager20UpdateBattleDioramasEv", on_battles, native_battles);
    hook("__ZN14CRouteGraphics15UpdateHighlightEv", on_arrows, native_arrows);
    hook("__ZN13CPdxParticle26UpdateEd", on_particles, native_particles);
}

void report() { log("map_pace kept=%llu renewed=%llu, particles kept=%llu", kept.load(), renewed.load(), delayed.load()); }

} // namespace v3mac::map_pace
