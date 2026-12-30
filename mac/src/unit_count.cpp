#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <utility>

// Two places add up the strength of a country's conscripts: for every army and every kind of unit
// the game goes through the whole army to count that kind. Here one pass counts all kinds at once,
// and the other questions about the same army are answered from it. Only within these two functions,
// which change no army, so the counts cannot go stale.
namespace v3mac::unit_count {
namespace {

using Count = std::int32_t (*)(const void* formation, const void* filter);
using Potential = std::int64_t (*)(const void* country);
using Update = void (*)(void* country);
using Lookup = const void* (*)(const std::uint32_t* reference);
using Service = std::int32_t (*)(const void* unit);
void *count_at, *potential_at, *update_at;
Count native_count;
Potential native_potential;
Update native_update;
Lookup lookup;
Service service;

constexpr std::size_t kKinds = 64;
thread_local struct Tally {
    bool open;
    const void* formation;
    std::int32_t service;
    std::size_t used;
    struct { const void* type; std::int32_t count; } kinds[kKinds];
} tally;
thread_local std::uint64_t turn;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> asked, passes, checked, mismatched;
Split split;

// CountUnits: `wanted` is 0 for regulars, 1 for conscripts, anything else for both.
bool take(const void* formation, std::int32_t wanted) {
    tally.formation = nullptr;
    tally.used = 0;
    const auto* references = read<const std::uint32_t*>(formation, 0x50);
    std::size_t last = 0;
    for (std::int32_t i = 0, n = read<std::int32_t>(formation, 0x5c); i < n; ++i) {
        const std::uint32_t reference = references[i];
        const void* unit = lookup(&reference);
        if ((wanted == 0 || wanted == 1) && (service(unit) & 1) != wanted) continue;
        const auto* type = read<const void*>(unit, 0x30);
        if (last >= tally.used || tally.kinds[last].type != type) {
            for (last = 0; last < tally.used && tally.kinds[last].type != type; ++last) {}
            if (last == kKinds) return false;
            if (last == tally.used) tally.kinds[tally.used++] = {type, 0};
        }
        ++tally.kinds[last].count;
    }
    tally.formation = formation;
    tally.service = wanted;
    return true;
}

std::int32_t on_count(const void* formation, const void* filter) {
    if (!tally.open) return native_count(formation, filter);
    const auto* type = read<const void*>(filter, 8);
    if (!type || read<std::int64_t>(filter, 0x10) != -1) return native_count(formation, filter);  // of one barracks or one state
    const auto valid = read<std::int32_t (*)(const void*)>(read<const void*>(type, 0), 0x38);
    if (!valid(type)) return native_count(formation, filter);
    const auto wanted = read<std::int32_t>(filter, 0);
    if (tally.formation != formation || tally.service != wanted) {
        if (counting()) passes.fetch_add(1, std::memory_order_relaxed);
        if (!take(formation, wanted)) return native_count(formation, filter);
    }
    std::int32_t result = 0;
    for (std::size_t i = 0; i < tally.used; ++i)
        if (tally.kinds[i].type == type) result = tally.kinds[i].count;
    if (counting()) asked.fetch_add(1, std::memory_order_relaxed);
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_count(formation, filter); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("unit_count MISMATCH native=%d ours=%d", expected, result);
    }
    return result;
}

template<class Call>
void within(Call&& call) {
    if (multiplayer()) return call();
    const auto ours = [&] {
        tally.formation = nullptr;
        tally.open = true;
        call();
        tally.open = false;
    };
    if (Split::on()) split.run(1, call, ours);
    else ours();
}

std::int64_t on_potential(const void* country) {
    std::int64_t result;
    within([&] { result = native_potential(country); });
    return result;
}

void on_update(void* country) {
    within([&] { native_update(country); });
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK18CMilitaryFormation10CountUnitsERK16SUnitCountFilter", &count_at});
    symbols.push_back({"__ZN12NAIGoalUtils38CalcPotentialConscriptMilitaryStrengthERK8CCountry", &potential_at});
    symbols.push_back({"__ZN8CCountry37UpdateCachedPotentialMilitaryStrengthEv", &update_at});
    symbols.push_back({"__ZNK7TPdxRefI11CCombatUnitE6LookupEv", reinterpret_cast<void**>(&lookup)});
    symbols.push_back({"__ZNK11CCombatUnit14GetServiceTypeEv", reinterpret_cast<void**>(&service)});
    hooks.push_back({&count_at, reinterpret_cast<void*>(on_count), reinterpret_cast<void**>(&native_count)});
    hooks.push_back({&potential_at, reinterpret_cast<void*>(on_potential), reinterpret_cast<void**>(&native_potential)});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native_update)});
}

void report() {
    log("unit_count asked=%llu passes=%llu checked=%llu mismatched=%llu", asked.load(), passes.load(), checked.load(), mismatched.load());
    split.report("unit_count");
}

} // namespace v3mac::unit_count
