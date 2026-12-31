#include "features.hpp"
#include "fixed.hpp"
#include "modifier_table.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <limits>

// The speed, crew, supplies and so on of a ship add up the same modifiers from up to six tables. The
// game prepares the text of a tooltip for every single one, even when nobody asked for it. It also
// works out how far the nearest friendly port is and what the prestige goods of the fleet are worth
// before checking that they count for this figure, which they rarely do.
namespace v3mac::ship_stats {
namespace {

using Value = std::int64_t (*)(const void* ship, std::uint32_t stat, void* text, const void* const* extra, std::uint64_t distance);
using Limit = std::int32_t (*)(const void* ship, const void* const* version, const void* const* formation, const void* const* battle, const void* level, void* text);
void *value_at, *limit_at;
Value native_value;
Limit native_limit;

using Lookup = const void* (*)(const void* ref);
Lookup version_of, formation_of, battle_of;
using Of = const void* (*)(const void*);
Of logistics_center, input_goods;
std::uint32_t (*type_pair)(std::uint32_t stat);
std::int64_t (*prestige_share)(const void* pool, std::uint8_t category);
const void* (*static_modifiers)();
bool (*battle_ended)(const void*);
std::int32_t (*port_distance)(const void* formation);
const void* const* (*level_database)(void* resource);
const void* (*level_for)(const void* database, std::int64_t experience);
std::int64_t (*calculate)(const void* calculator);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> values, limits, in_battle, shares, distances, checked, mismatched;
Split split_value, split_limit;

void add(std::atomic<std::uint64_t>& count) { if (counting()) count.fetch_add(1, std::memory_order_relaxed); }
const std::uint8_t* offset(const void* p, std::size_t n) { return static_cast<const std::uint8_t*>(p) + n; }
const void* deref(const void* p, std::size_t n) { return read<const void*>(p, n); }
template<std::size_t N>
bool ask(const void* object) { return (*static_cast<bool (***)(const void*)>(const_cast<void*>(object)))[N](object); }
bool valid(const void* object) { return ask<2>(object); }

struct Calculator {  // CValueCalculator
    std::int64_t base = 0, sum = 0, factor = 0, multiplier = fixed::kOne;
    std::int64_t least = std::numeric_limits<std::int64_t>::min(), most = std::numeric_limits<std::int64_t>::max();
    std::uint8_t negative = 0, mode = 0;
    void* text = nullptr;
};

std::int32_t limit(const ModifierTable* tables, int count) {
    Calculator calculator;
    const auto sum = [&](std::uintptr_t type) {
        std::int64_t total = 0;
        if (const auto t = *at<const std::uint16_t*>(type); t != 0xffff)
            for (int i = 0; i < count; ++i) total = fixed::wrap_add(total, tables[i][ModifierKey(t)]);
        return total;
    };
    calculator.sum = sum(0x106c68020);
    calculator.factor = sum(0x106c73f14);
    return static_cast<std::int32_t>(calculate(&calculator) / fixed::kOne);
}

// False if only the game can do it.
bool ours(std::int64_t& result, const void* ship, std::uint32_t stat, const void* const* extra, std::uint64_t known_distance) {
    const void* formation = formation_of(offset(ship, 0x4c));
    if (!valid(formation)) return result = 0, true;
    if (const void* battle = battle_of(offset(ship, 0x50)); valid(battle) && !battle_ended(battle)) return add(in_battle), false;
    const void* version = version_of(offset(ship, 0x48));
    const void* type = deref(version, 0x78);
    const void* level = deref(ship, 0x28);
    if (!level || !ask<7>(level)) {
        const void* levels = *level_database(at<void*>(0x106c5c668));
        if (!levels) return false;
        level = level_for(levels, read<std::int64_t>(ship, 0x40));
    }
    ModifierTable tables[4];
    int count = 0;
    tables[count++] = ModifierTable::of_object(deref(version, 0x18));
    tables[count++] = ModifierTable::of_object(deref(formation, 0x390));
    tables[count++] = ModifierTable::at(offset(level, 0x38));
    const int own = count;
    if (extra) tables[count++] = ModifierTable::of_object(*extra);
    const auto prestige = ModifierTable::at(offset(deref(static_modifiers(), 0x330), 0x38));
    const auto far = ModifierTable::at(offset(type, 0x200));

    std::int64_t share = -1;  // not known yet
    int too_far = -1;
    const auto one = [&](std::uint32_t modifier) -> std::int64_t {
        const auto t = static_cast<std::uint16_t>(modifier);
        if (t == 0xffff) return 0;
        const ModifierKey key(t);
        std::int64_t total = 0;
        for (int i = 0; i < count; ++i) total = fixed::wrap_add(total, tables[i][key]);
        if (const auto value = prestige[key]) {
            if (share < 0) {
                add(shares);
                share = std::max<std::int64_t>(prestige_share(input_goods(logistics_center(formation)), 0), 0);
            }
            if (share >= 1) total = fixed::wrap_add(total, fixed::mul(value, share));
        }
        if (const auto value = far[key]) {
            if (too_far < 0) {
                add(distances);
                const auto most = limit(tables, own);
                too_far = most > 0 && (known_distance >> 32 & 1 ? static_cast<std::int32_t>(known_distance) : port_distance(formation)) > most;
            }
            if (too_far) total = fixed::wrap_add(total, value);
        }
        return total;
    };
    const auto general = type_pair(stat), special = read<std::uint32_t>(deref(type, 0x60), std::size_t{stat} * 4);
    Calculator calculator;
    calculator.sum = fixed::wrap_add(one(general), one(special));
    calculator.factor = fixed::wrap_add(one(general >> 16), one(special >> 16));
    result = calculate(&calculator);
    return true;
}

template<class Result, class Original, class Replacement, class Report>
Result run(std::atomic<std::uint64_t>& count, Split& split, Original&& original, Replacement&& replacement, Report&& differs) {
    count.fetch_add(1, std::memory_order_relaxed);
    Result result;
    if (Split::on()) {
        split.run(1, [&] { result = original(); }, [&] { result = replacement(); });
        return result;
    }
    result = replacement();
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = original(); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) differs(expected, result);
    }
    return result;
}

std::int64_t on_value(const void* ship, std::uint32_t stat, void* text, const void* const* extra, std::uint64_t distance) {
    const auto original = [&] { return native_value(ship, stat, text, extra, distance); };
    if (text) return original();
    const auto replacement = [&] {
        std::int64_t result;
        return ours(result, ship, stat, extra, distance) ? result : original();
    };
    if (!counting()) [[likely]] return replacement();
    return run<std::int64_t>(values, split_value, original, replacement, [&](std::int64_t expected, std::int64_t result) {
        log("ship_stats MISMATCH stat=%u native=%lld ours=%lld extra=%d distance=%llx", stat, expected, result, extra != nullptr, distance);
    });
}

std::int32_t on_limit(const void* ship, const void* const* version, const void* const* formation, const void* const* battle, const void* level, void* text) {
    const auto original = [&] { return native_limit(ship, version, formation, battle, level, text); };
    if (text) return original();
    const auto replacement = [&] {
        ModifierTable tables[4] = {ModifierTable::of_object(*version), ModifierTable::of_object(*formation), ModifierTable::at(level)};
        if (*battle) tables[3] = ModifierTable::of_object(*battle);
        return limit(tables, *battle ? 4 : 3);
    };
    if (!counting()) [[likely]] return replacement();
    return run<std::int32_t>(limits, split_limit, original, replacement, [&](std::int32_t expected, std::int32_t result) {
        log("ship_stats MISMATCH limit native=%d ours=%d battle=%d", expected, result, *battle != nullptr);
    });
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI20CShipTemplateVersionE6LookupEv", version_of);
    want("__ZNK7TPdxRefI18CMilitaryFormationE6LookupEv", formation_of);
    want("__ZNK7TPdxRefI12CNavalBattleE6LookupEv", battle_of);
    want("__ZNK18CMilitaryFormation18GetLogisticsCenterEv", logistics_center);
    want("__ZNK9CBuilding13GetInputGoodsEv", input_goods);
    want("__ZN10NShipStats23GetShipModifierTypePairE9EShipStat", type_pair);
    want("__ZNK10CGoodsPool33CalcTotalPrestigeGoodCostFractionEN13GoodsCategory5ValueE", prestige_share);
    want("__ZN15NStaticModifier8GetCacheEv", static_modifiers);
    want("__ZNK12CNavalBattle8HasEndedEv", battle_ended);
    want("__ZNK18CMilitaryFormation39GetSeaNodeDistanceToClosestFriendlyPortEv", port_distance);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI27CShipVeterancyLevelDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", level_database);
    want("__ZNK27CShipVeterancyLevelDatabase21GetLevelForExperienceE11CFixedPoint", level_for);
    want("__ZNK16CValueCalculator8GetValueEv", calculate);
    symbols.push_back({"__ZN10NShipStats9CalcValueERK5CShip9EShipStatP7CStringPK7CPdxPtrIKN15NJominiModifier15CObjectModifierEENSt3__18optionalIiEE", &value_at});
    symbols.push_back({"__ZNK5CShip21CalcMaxDistanceToPortERK7CPdxPtrIKN15NJominiModifier15CObjectModifierEES6_S6_RKNS1_17CDatabaseModifierEP7CString", &limit_at});
    hooks.push_back({&value_at, reinterpret_cast<void*>(on_value), reinterpret_cast<void**>(&native_value)});
    hooks.push_back({&limit_at, reinterpret_cast<void*>(on_limit), reinterpret_cast<void**>(&native_limit)});
}

void report() {
    log("ship_stats values=%llu in battle=%llu prestige asked=%llu port distance asked=%llu limits=%llu checked=%llu mismatched=%llu", values.load(), in_battle.load(), shares.load(),
        distances.load(), limits.load(), checked.load(), mismatched.load());
    split_value.report("ship_stats.value");
    split_limit.report("ship_stats.limit");
}

} // namespace v3mac::ship_stats
