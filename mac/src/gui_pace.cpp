#include "features.hpp"
#include "gui_pace.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>

// Once per frame the renderer takes the world lock and brings every bound text and number of the
// interface up to date, while the simulation waits. Nobody can read numbers that change 20 times a
// second, and at the highest speed a day takes about 100 ms: most frames keep the previous ones,
// unless somebody has just clicked, typed or scrolled. Animations, tooltips, map markers and the 3D
// scene are not affected.
namespace v3mac::gui_pace {
namespace {

using Update = void (*)(void* context);
using Walk = void (*)(void* manager, void* root, std::uint16_t stamp, const void** found);
Update update_target, update;
Walk walk_target, walk;

constexpr std::size_t kStamp = 0x484;  // CPdxGuiContext: number of the current walk, compared by the widgets
int milliseconds = 0;
thread_local bool keeping = false;
std::atomic<std::uint64_t> kept, refreshed;

// 104bffc20: the dockable layout is rebuilt; 104bffce0: the focus moves to another widget.
bool changed(const void* context) {
    const void* layout = read<const void*>(read<const void*>(context, 0x410), 0x130);
    return (layout && read<const void*>(layout, 0x50) && read<std::uint8_t>(layout, 0x58) == 1) ||
           read<const void*>(context, 0x648) != read<const void*>(context, 0xf0);
}

void on_update(void* context) {
    static Refresh refresh;  // interface thread only
    if (keeping) {           // called from inside a kept frame
        keeping = false;
        update(context);
        keeping = true;
        return;
    }
    const Frame frame{context, pace::now(), pace::recently_pressed(), pace::racing(), changed(context)};
    if (multiplayer() || !refresh.keep(frame, due(milliseconds, pace::idle()))) {
        update(context);
        refresh.done(frame);
        if (counting()) refreshed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto stamp = read<std::uint16_t>(context, kStamp);
    keeping = true;
    update(context);
    keeping = false;
    std::memcpy(static_cast<char*>(context) + kStamp, &stamp, sizeof stamp);  // as if there had been no frame
    if (counting()) kept.fetch_add(1, std::memory_order_relaxed);
}

void on_walk(void* manager, void* root, std::uint16_t stamp, const void** found) {
    const auto from = __builtin_return_address(0);
    if (keeping && (from == at(0x104bffcc0) || from == at(0x104bffcd4))) return;
    walk(manager, root, stamp, found);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    milliseconds = interval(std::getenv("V3PERF_GUI_MS"));
    const auto hook = [&](const char* name, auto& target, auto replacement, auto& native) {
        symbols.push_back({name, reinterpret_cast<void**>(&target)});
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN14CPdxGuiContext20UpdateDataPropertiesEv", update_target, on_update, update);
    hook("__ZN18CPdxGuiDataManager20UpdateDataPropertiesEP13CPdxGuiWidgettRPKS0_", walk_target, on_walk, walk);
}

void report() { log("gui_pace kept=%llu refreshed=%llu", kept.load(), refreshed.load()); }

} // namespace v3mac::gui_pace
