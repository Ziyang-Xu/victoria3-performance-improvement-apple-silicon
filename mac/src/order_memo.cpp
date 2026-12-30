#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Countries place their private investments one order at a time, and after every order the game works
// out again how efficiently each state builds. That follows from the modifiers of the state, which
// stay as they are until all countries have placed their orders, unless an order adds the first
// building of its type to a state.
namespace v3mac::order_memo {
namespace {

using Task = void (*)(void* self, std::uint64_t range);
using Efficiency = void (*)(void* country, const void* state);
using Privatize = std::uint64_t (*)(void* building, void* country, const void* identity);
using Create = void* (*)(void* manager, void* state, const void* type);
void *task_at, *efficiency_at, *privatize_at, *create_at;
Task native_task;
Efficiency native_efficiency;
Privatize native_privatize;
Create native_create;

struct Seen { std::uint64_t round; const void *country, *state; };
constexpr std::size_t kSeen = 4096;  // direct mapped; a collision only calculates again
struct Memo {
    std::uint64_t round = 0;
    Seen seen[kSeen];
};
Memo memo;
thread_local bool open = false;  // only on the thread that runs the task

std::uint64_t shadow = 0, turn = 0;
std::atomic<std::uint64_t> tasks, efficiency_hits, efficiency_misses, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& counter) { if (counting()) counter.fetch_add(1, std::memory_order_relaxed); }

std::size_t mix(const void* a, const void* b) {
    return (reinterpret_cast<std::uintptr_t>(a) * 0x9e3779b97f4a7c15u ^ reinterpret_cast<std::uintptr_t>(b) * 0xc2b2ae3d27d4eb4fu) >> 40;
}

// What the country remembers of the state's efficiency: a base and one value for each building group.
std::uint64_t remembered(const void* country, const void* state) {
    const auto id = read<std::uint32_t>(state, 8);
    const auto* slot = read<const std::uint8_t*>(country, 0x1e0);
    const auto* end = slot + (read<std::int32_t>(country, 0x1ec) + 1 + read<std::uint8_t>(country, 0x1f0)) * std::ptrdiff_t{0x38};
    for (; slot != end; slot += 0x38) {
        if (!slot[4] || read<std::uint32_t>(slot, 8) != id) continue;
        std::uint64_t sum = read<std::uint64_t>(slot, 0x30);
        const auto* group = read<const std::uint8_t*>(slot, 0x10);
        for (int i = read<std::int32_t>(slot, 0x1c) + 1 + slot[0x20]; i > 0; --i, group += 0x18)
            if (group[4]) sum += read<std::uint64_t>(group, 8) * 0x9e3779b97f4a7c15u ^ read<std::uint64_t>(group, 0x10) * 0xc2b2ae3d27d4eb4fu;
        return sum;
    }
    return 0;
}

void on_efficiency(void* country, const void* state) {
    if (!open) return native_efficiency(country, state);
    auto& seen = memo.seen[mix(country, state) % kSeen];
    if (seen.round != memo.round || seen.country != country || seen.state != state) {
        add(efficiency_misses);
        native_efficiency(country, state);
        seen = {memo.round, country, state};
        return;
    }
    add(efficiency_hits);
    if (Split::on()) return split.run(1, [&] { native_efficiency(country, state); }, [] {});  // the same again
    if (!shadow || !counting() || ++turn % shadow) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    const auto kept = remembered(country, state);
    native_efficiency(country, state);
    if (const auto fresh = remembered(country, state); (fresh != kept || !fresh) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("order_memo MISMATCH efficiency country=%u state=%u", read<std::uint32_t>(country, 0x18), read<std::uint32_t>(state, 8));
}

std::uint64_t on_privatize(void* building, void* country, const void* identity) {
    const auto done = native_privatize(building, country, identity);
    if (open) ++memo.round;  // a building changed hands
    return done;
}

void* on_create(void* manager, void* state, const void* type) {
    void* building = native_create(manager, state, type);
    if (open) ++memo.round;  // its modifiers count for the state at once
    return building;
}

void on_task(void* self, std::uint64_t range) {
    if (open) return native_task(self, range);
    add(tasks);
    ++memo.round;
    open = true;
    native_task(self, range);
    open = false;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNSt3__110__function6__funcIZN19CSimplifiedTickTaskIN12_GLOBAL__N_136CTickTask_HandleAutonomousInvestmentEPK30SPotentialBuildingConstructionL26ESimplifiedTickTaskLocking1EE18RangeExecuteHelperI8CPdxSpanIKP8CCountryEEEvRS4_T_iR31CJominiTickTaskExecutionContextRK9CPdxRangeI20CPdxCountingIteratorSL_NS_26random_access_iterator_tagEEbEUlSJ_E_NS_9allocatorISQ_EEFvSJ_EEclESJ_", &task_at});
    symbols.push_back({"__ZN8CCountry41CacheConstructionEfficiencyFactorForStateERK6CState", &efficiency_at});
    symbols.push_back({"__ZN9CBuilding18PrivatizeBestLevelER8CCountry26CBuildingOwnershipIdentity", &privatize_at});
    hooks.push_back({&task_at, reinterpret_cast<void*>(on_task), reinterpret_cast<void**>(&native_task)});
    hooks.push_back({&efficiency_at, reinterpret_cast<void*>(on_efficiency), reinterpret_cast<void**>(&native_efficiency)});
    symbols.push_back({"__ZN16CBuildingManager21CreateBuildingInStateER6CStatePK13CBuildingType", &create_at});
    hooks.push_back({&create_at, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
    hooks.push_back({&privatize_at, reinterpret_cast<void*>(on_privatize), reinterpret_cast<void**>(&native_privatize)});
}

void report() {
    log("order_memo tasks=%llu known=%llu calculated=%llu checked=%llu mismatched=%llu", tasks.load(), efficiency_hits.load(),
        efficiency_misses.load(), checked.load(), mismatched.load());
    split.report("order_memo");
}

} // namespace v3mac::order_memo
