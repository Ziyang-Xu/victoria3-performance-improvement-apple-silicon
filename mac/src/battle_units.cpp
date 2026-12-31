#include "battle_units.hpp"
#include "features.hpp"
#include "fixed.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Each side of a battle finds out, every tick, which cultures its soldiers come from. For that the game
// looks at all units of every barracks that sent somebody, and goes through the whole side to see whether
// the unit is there. With hundreds of units on a side that is most of the work. Here the units of the
// side are marked first.
namespace v3mac::battle_units {
namespace {

using I = fixed::I;
struct List { const std::uint32_t* data; std::int32_t capacity, count; };
using Calculate = void (*)(void* data, const List& units);
void* target;
Calculate native;
void (*add_units)(void* data, const List& units);
void (*add_minorities)(void* data, I& others, const void* building, I share);
void (*add_majority)(void* data, std::int32_t units, I others);
const char* (*building_of)(const std::uint32_t* id);
const char* (*unit_of)(const std::uint32_t* id);

constexpr std::size_t kBuildings = 0x60, kUnits = 0x20;  // of the data, of a building: lists of numbers
constexpr std::size_t kId = 8, kManpower = 0x18;         // of a unit

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, asked, left, checked, mismatched;
Split split;

void ours(void* data, const List& units) {
    static thread_local Marks marks;
    const auto count = static_cast<std::size_t>(units.count);
    if (units.count < 1 || !marks.set(units.data, count)) {
        if (counting()) left.fetch_add(1, std::memory_order_relaxed);
        return native(data, units);
    }
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    add_units(data, units);
    I others = 0;
    const auto& buildings = *reinterpret_cast<const List*>(static_cast<const char*>(data) + kBuildings);
    for (std::int32_t b = 0; b < buildings.count; ++b) {
        const auto* const building = building_of(buildings.data + b);
        const auto& all = *reinterpret_cast<const List*>(building + kUnits);
        I here = 0, total = 0;
        for (std::int32_t u = 0; u < all.count; ++u) {
            const auto* const unit = unit_of(all.data + u);
            const auto manpower = read<I>(unit, kManpower);
            total += manpower;
            if (marks.has(read<std::uint32_t>(unit, kId))) here += manpower;
        }
        if (counting()) [[unlikely]] {
            asked.fetch_add(static_cast<std::uint64_t>(all.count), std::memory_order_relaxed);
            if (shadow) {
                I theirs = 0;
                for (std::int32_t u = 0; u < all.count; ++u) {
                    const auto* const unit = unit_of(all.data + u);
                    for (std::size_t i = 0; i < count; ++i) if (units.data[i] == read<std::uint32_t>(unit, kId)) { theirs += read<I>(unit, kManpower); break; }
                }
                checked.fetch_add(1, std::memory_order_relaxed);
                if (theirs != here && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("battle_units MISMATCH: %lld, native %lld", here, theirs);
            }
        }
        if (total >= 1) add_minorities(data, others, building, fixed::div(here, total));
    }
    marks.clear(units.data, count);
    add_majority(data, units.count, others);
}

void on_calculate(void* data, const List& units) {
    if (multiplayer()) return native(data, units);
    if (Split::on()) return split.run(static_cast<std::uint64_t>(units.count), [&] { native(data, units); }, [&] { ours(data, units); });
    ours(data, units);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZN17NBattleCasualties16CalculatePopDataERNS_13SCasualtyDataERK9CPdxArrayI7TPdxRefI11CCombatUnitEiE", target);
    want("__ZN17NBattleCasualties12AddUnitsDataERNS_13SCasualtyDataERK9CPdxArrayI7TPdxRefI11CCombatUnitEiE", add_units);
    want("__ZN17NBattleCasualties24ParseMinorityCultureDataERNS_13SCasualtyDataERxRK9CBuilding11CFixedPoint", add_minorities);
    want("__ZN17NBattleCasualties24ParseMajorityCultureDataERNS_13SCasualtyDataEix", add_majority);
    want("__ZNK7TPdxRefI9CBuildingE6LookupEv", building_of);
    want("__ZNK7TPdxRefI11CCombatUnitE6LookupEv", unit_of);
    hooks.push_back({&target, reinterpret_cast<void*>(on_calculate), reinterpret_cast<void**>(&native)});
}

void report() {
    log("battle_units calls=%llu units=%llu left=%llu, checked=%llu mismatched=%llu", calls.load(), asked.load(), left.load(), checked.load(), mismatched.load());
    split.report("battle_units");
}

} // namespace v3mac::battle_units
