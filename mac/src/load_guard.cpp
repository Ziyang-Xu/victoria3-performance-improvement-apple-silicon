#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>

// While a save loads, the game explains a random concept. In Victorian Century one of them names a
// state region, and looking it up needs a game state, which does not exist yet: the game reads
// through a null pointer and dies. Here such a lookup finds nothing, as it does for a name that no region has.
namespace v3mac::load_guard {
namespace {

using Region = void* (*)(const void* name);
using Access = void* (*)(const std::uint32_t* reference);
using Instance = const void* (*)();
Region region_target, native_region;
Access access;
Instance instance;
std::atomic<std::uint64_t> avoided;

void* on_region(const void* name) {
    if (read<const void*>(instance(), 0x5a0)) [[likely]] return native_region(name);
    if (!avoided.fetch_add(1, std::memory_order_relaxed)) log("load_guard: a loading tip asked for a state region");
    constexpr std::uint32_t kNone = 0xffffffff;
    return access(&kNone);
}

// V3PERF_TEST_TIPS=N: shows one tip after the other while loading, from the Nth.
using Tip = void (*)(char* manager);
using Update = void (*)(void* context);
Tip tip_target, native_tip;
Update update_target, native_update;
char* tips = nullptr;
int shown = 0;

void on_tip(char* manager) {
    native_tip(manager);
    tips = manager;
}
void on_update(void* context) {
    static const int first = std::atoi(std::getenv("V3PERF_TEST_TIPS"));
    const int count = tips ? read<int>(tips, 8) + read<int>(tips, 0x1c) : 0;
    if (shown < 0) return native_update(context);
    if (count && read<const void*>(instance(), 0x5a0)) {
        log("load_guard: showed tips %d to %d of %d, %llu lookups avoided", first, first + shown - 1, count, avoided.load());
        shown = -1;
    } else if (count) {
        *reinterpret_cast<int*>(tips + 0x28) = (first + shown++) % count;
    }
    native_update(context);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    const auto hook = [&](const char* name, auto& target, auto* replacement, auto& native) {
        want(name, target);
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    want("__ZN16CGameApplication18AccessGameInstanceEv", instance);
    want("__ZN19TDataWrapperManagerI16CDataStateRegion7TPdxRefI12CStateRegionEE6AccessERKS3_", access);
    hook("__ZN12_GLOBAL__N_114GetStateRegionERK7CString", region_target, on_region, native_region);
    if (!std::getenv("V3PERF_TEST_TIPS")) return;
    hook("__ZN21CLoadingScreenManager19RandomizeLoadingTipEv", tip_target, on_tip, native_tip);
    hook("__ZN14CPdxGuiContext20UpdateDataPropertiesEv", update_target, on_update, native_update);
}

void report() { log("load_guard avoided=%llu", avoided.load()); }

} // namespace v3mac::load_guard
