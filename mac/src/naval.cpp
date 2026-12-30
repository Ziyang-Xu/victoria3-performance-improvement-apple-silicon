#include "features.hpp"
#include "modifier_table.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// In a naval invasion the attack and the defence of every single unit depend on how fit for it the
// ships of the fleet are. The game works that out again for each unit, ship by ship. And each ship
// asks for the nearest friendly port, for which the game first lists the countries that let the
// fleet in and compares every new one with all before it, although none can count twice.
namespace v3mac::naval {
namespace {

using Bonus = std::int64_t (*)(const void* formation);
using Units = void (*)(void* self, void* context, const std::int32_t* range, bool* last);
using Average = void (*)(const void* side, void* sum);
using Closest = const void* (*)(const void* country, std::uint16_t province);
using Lookup = const void* (*)(const void* ref);
Bonus native_bonus;
Units native_units;
Average native_average;
Closest native_friendly, closest;
Lookup country_of, bloc_of;
const void* (*game_state)();
const void* (*relations)(const void* game_state);
const void* (*military_access)(const void* relations, std::uint32_t country);
bool (*valid_port)(const void* data);

// The fleets seen by this thread while it goes through some units of one battle. Only the results
// for the units are written meanwhile.
constexpr int kFleets = 4;
thread_local struct Fleets {
    int open = 0, used = 0;
    struct { const void* formation; std::int64_t bonus; } seen[kFleets];
} fleets;

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> known, calculated, ports, checked, mismatched;
Split split_bonus, split_port;

void add(std::atomic<std::uint64_t>& count) { if (counting()) count.fetch_add(1, std::memory_order_relaxed); }
bool check() { return shadow && counting() && !(++turn % shadow); }

std::int64_t on_bonus(const void* formation) {
    if (!fleets.open) return native_bonus(formation);
    for (int i = 0; i < fleets.used; ++i) {
        if (fleets.seen[i].formation != formation) continue;
        const auto bonus = fleets.seen[i].bonus;
        add(known);
        if (Split::on()) split_bonus.run(1, [&] { native_bonus(formation); }, [] {});  // the same again
        if (check()) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (const auto expected = native_bonus(formation); expected != bonus && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("naval MISMATCH bonus native=%lld ours=%lld", expected, bonus);
        }
        return bonus;
    }
    add(calculated);
    const auto bonus = native_bonus(formation);
    if (fleets.used < kFleets) fleets.seen[fleets.used++] = {formation, bonus};
    return bonus;
}

struct Open {
    Open() { if (!fleets.open++) fleets.used = 0; }
    ~Open() { --fleets.open; }
};
void on_units(void* self, void* context, const std::int32_t* range, bool* last) {
    Open open;
    native_units(self, context, range, last);
}
void on_average(const void* side, void* sum) {
    Open open;
    native_average(side, sum);
}

const void* nearest(const void* country, std::uint16_t province) {
    const void* best = nullptr;
    const auto look = [&](const void* owner) {
        const void* data = closest(owner, province);
        // The first of several equally near ones.
        if ((!best || read<std::int64_t>(data, 8) < read<std::int64_t>(best, 8)) && valid_port(data)) best = data;
    };
    look(country);
    const auto each = [&](const void* list) {
        const auto* refs = read<const std::uint8_t*>(list, 0);
        for (std::int32_t i = 0, n = read<std::int32_t>(list, 0xc); i < n; ++i) look(country_of(refs + i * std::ptrdiff_t{4}));
    };
    each(military_access(relations(game_state()), read<std::uint32_t>(country, 0x18)));
    const void* bloc = bloc_of(static_cast<const std::uint8_t*>(country) + 0x118);
    if (read<bool (*)(const void*)>(read<const void*>(bloc, 0), 0x10)(bloc)) {
        const auto shares = ModifierKey(read<std::uint16_t>(at<const void*>(0x106c697a0), 0));
        if (ModifierTable::of_object(read<const void*>(bloc, 0x290))[shares] > 0) each(static_cast<const std::uint8_t*>(bloc) + 0x50);
    }
    return best ? best : at<const void*>(0x105ef3b58);  // nowhere
}

const void* on_friendly(const void* country, std::uint16_t province) {
    if (!counting()) [[likely]] return nearest(country, province);
    add(ports);
    const void* result;
    if (Split::on()) {
        split_port.run(1, [&] { result = native_friendly(country, province); }, [&] { result = nearest(country, province); });
        return result;
    }
    result = nearest(country, province);
    if (check()) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_friendly(country, province); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("naval MISMATCH port country=%u province=%u", read<std::uint32_t>(country, 0x18), province);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* targets[4];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK8CCountry18GetClosestPortDataE18CProvinceReference", closest);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", country_of);
    want("__ZNK7TPdxRefI10CPowerBlocE6LookupEv", bloc_of);
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZNK10CGameState29GetDiplomaticRelationsManagerEv", relations);
    want("__ZNK27CDiplomaticRelationsManager20GetMilitaryAccessForE7TPdxRefI8CCountryE", military_access);
    want("__ZNK16SClosestPortData7IsValidEv", valid_port);
    hook("__ZNK18CMilitaryFormation36CalcShipNavalInvasionEfficiencyBonusEv", on_bonus, native_bonus);
    hook("__ZNSt3__110__function6__funcIZN19CSimplifiedTickTaskIN12_GLOBAL__N_139CTickTask_UpdateBattlesCachedCombatDataEvL26ESimplifiedTickTaskLocking0EE7PrepareER31CJominiTickTaskExecutionContextEUlS8_RK9CPdxRangeI20CPdxCountingIteratorSA_NS_26random_access_iterator_tagEEbE_NS_9allocatorISF_EEFvS8_SE_bEEclES8_SE_Ob", on_units, native_units);
    hook("__ZNK15SBattleSideData24CalculateAverageUnitDataER11SCombatData", on_average, native_average);
    hook("__ZNK8CCountry26GetClosestFriendlyPortDataE18CProvinceReference", on_friendly, native_friendly);
}

void report() {
    log("naval fleets known=%llu calculated=%llu ports=%llu checked=%llu mismatched=%llu", known.load(), calculated.load(), ports.load(), checked.load(), mismatched.load());
    split_bonus.report("naval fleet");
    split_port.report("naval port");
}

} // namespace v3mac::naval
