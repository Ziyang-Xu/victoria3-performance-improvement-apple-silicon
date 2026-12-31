#include "features.hpp"
#include "fixed.hpp"
#include "modifier_table.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <limits>

// The strength, morale and losses of a unit add up the same modifiers from up to eight tables. The
// game prepares the text of a tooltip for every single one, even when nobody asked for it, and works
// out what the unit's prestige goods and war support are worth before checking that they count here.
namespace v3mac::unit_modifier {
namespace {

struct Types { const std::uint16_t *begin, *end; };
using Value = std::int64_t (*)(const void* unit, const Types* sums, const Types* factors, void* text, const void* const* extra, int without_battle);
using Scaled = std::int64_t (*)(const void* unit, std::int64_t base, const Types* factors, void* text);
void *target, *scaled_at;
Value native;
Scaled native_scaled;

using Lookup = const void* (*)(const void* ref);
Lookup formation_of, building_of, battle_of, war_of, country_of, character_of;
using Of = const void* (*)(const void*);
Of battle_side, logistics_center, goods_data;
std::int64_t (*prestige_share)(const void* pool, std::uint8_t category);
const void* (*static_modifiers)();
bool (*battle_ended)(const void*);
std::int64_t (*low_support)(const void* war, std::uint32_t country);
std::int64_t (*profession_ratio)(const void* method, const void* pop_type);
const void* const* (*pop_types)(void* resource);
std::int64_t (*calculate)(const void* calculator);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, declined, scaled, checked, mismatched;
Split split, split_scaled;

const std::uint8_t* offset(const void* p, std::size_t n) { return static_cast<const std::uint8_t*>(p) + n; }
const void* deref(const void* p, std::size_t n) { return read<const void*>(p, n); }
bool valid(const void* object) { return (*static_cast<bool (***)(const void*)>(const_cast<void*>(object)))[2](object); }

struct Calculator {  // CValueCalculator
    std::int64_t base = 0, sum = 0, factor = 0, multiplier = fixed::kOne;
    std::int64_t least = std::numeric_limits<std::int64_t>::min(), most = std::numeric_limits<std::int64_t>::max();
    std::uint8_t negative = 0, mode = 0;
    void* text = nullptr;
};

template<class Each>
void each(const Types& types, Each&& f) {
    for (const auto* t = types.begin; t != types.end; ++t)
        if (*t != 0xffff) f(ModifierKey(*t));
}

// Fewer officers for each soldier than the barracks are meant to have cost some strength. False if
// only the game can do it.
bool staffing(const void* building, std::int64_t& multiplier) {
    multiplier = fixed::kOne;
    if (!valid(offset(building, 8))) return true;
    const void* types = *pop_types(at<void*>(0x106c54008));
    if (!types) return false;
    const void *officers = deref(types, 0xf98), *soldiers = deref(types, 0xfa8);
    const auto* methods = read<const void* const*>(building, 0x1e8);
    const auto count = read<std::int32_t>(building, 0x1f4);
    const auto ratio = [&](const void* type) {
        for (std::int32_t i = 0; i < count; ++i)
            if (const auto value = profession_ratio(methods[i], type); value >= 1) return value;
        return std::int64_t{0};
    };
    const auto wanted_officers = ratio(officers), wanted_soldiers = ratio(soldiers);
    if (!wanted_officers || !wanted_soldiers) return true;
    const auto employed = [&](const void* type) {
        const auto index = read<std::int32_t>(type, 8);
        return index >= 0 && index < read<std::int32_t>(building, 0x74) ? read<const std::int64_t*>(building, 0x68)[index] : 0;
    };
    const auto has_soldiers = employed(soldiers);
    if (has_soldiers < 1) return true;
    const auto has = fixed::div(employed(officers), has_soldiers);
    const auto needed = fixed::mul(*at<const std::int64_t*>(0x106dd82c8), fixed::div(wanted_officers, wanted_soldiers));
    if (has >= needed) return true;
    if (needed < 1) return false;
    const auto least = *at<const std::int64_t*>(0x106dd82e0), most = *at<const std::int64_t*>(0x106dd82f8);
    multiplier = fixed::kOne + least + fixed::mul(most - least, fixed::div(has, needed));
    return true;
}

bool ours(std::int64_t& result, const void* unit, const Types& sums, const Types& factors, const void* const* extra, bool without_battle) {
    const void* formation = formation_of(offset(unit, 0x58));
    const void* building = building_of(offset(unit, 0x4c));
    ModifierTable tables[6];
    int count = 0;
    tables[count++] = ModifierTable::of_object(deref(formation, 0x390));
    tables[count++] = ModifierTable::at(deref(deref(unit, 0x30), 0xe0));
    tables[count++] = ModifierTable::of_object(deref(deref(building, 0x260), 0x30));
    tables[count++] = ModifierTable::at(deref(deref(unit, 0x40), 0x40));
    if (!without_battle) tables[count++] = ModifierTable::of_object(deref(battle_side(unit), 0xa8));
    if (extra) tables[count++] = ModifierTable::of_object(*extra);
    const void* fixed_modifiers = static_modifiers();
    const auto prestige = ModifierTable::at(offset(deref(fixed_modifiers, 0x320), 0x38));
    const auto support = ModifierTable::at(offset(deref(fixed_modifiers, 0x340), 0x38));

    std::int64_t multiplier;
    if (!staffing(building, multiplier)) return false;
    std::int64_t share = -1, severity = -1;  // not known yet
    const auto add = [&](const Types& types) {
        std::int64_t total = 0;
        each(types, [&](const ModifierKey& key) {
            for (int i = 0; i < count; ++i) total = fixed::wrap_add(total, tables[i][key]);
            if (const auto value = prestige[key]) {
                if (share < 0) share = prestige_share(goods_data(logistics_center(formation)), 0);
                if (share >= 1) total = fixed::wrap_add(total, fixed::mul(value, share));
            }
            if (const auto value = support[key]) {
                if (severity < 0) {
                    severity = 0;
                    if (const void* battle = battle_of(offset(unit, 0x50)); valid(battle) && !battle_ended(battle))
                        if (const void* war = war_of(offset(battle, 0x1c)); valid(war))
                            severity = std::max<std::int64_t>(low_support(war, read<std::uint32_t>(unit, 0x48)), 0);
                }
                if (severity >= 1) total = fixed::wrap_add(total, fixed::mul(value, severity));
            }
        });
        return total;
    };
    Calculator calculator;
    calculator.sum = add(sums);
    calculator.factor = add(factors);
    calculator.multiplier = multiplier;
    result = calculate(&calculator);
    return true;
}

// A given value times what the unit's country, barracks, goods and, once it is fully organised, its
// experience and commander make of it: supplies used and fitness for naval invasions.
std::int64_t scale(const void* unit, std::int64_t base, const Types& factors) {
    const void* formation = formation_of(offset(unit, 0x58));
    ModifierTable tables[4];
    int count = 0;
    tables[count++] = ModifierTable::of_object(deref(country_of(offset(unit, 0x48)), 0x9b0));
    tables[count++] = ModifierTable::of_object(deref(deref(building_of(offset(unit, 0x4c)), 0x260), 0x30));
    if (read<std::int64_t>(unit, 0x28) == fixed::kOne) {
        tables[count++] = ModifierTable::at(deref(deref(unit, 0x40), 0x40));
        if (const void* commander = character_of(offset(formation, 0x4c)); valid(commander))
            if (const void* modifier = deref(deref(commander, 0xb8), 0x30)) tables[count++] = ModifierTable::of_object(modifier);
    }
    const auto prestige = ModifierTable::at(offset(deref(static_modifiers(), 0x320), 0x38));
    std::int64_t share = -1;  // not known yet
    Calculator calculator;
    calculator.sum = base;
    each(factors, [&](const ModifierKey& key) {
        for (int i = 0; i < count; ++i) calculator.factor = fixed::wrap_add(calculator.factor, tables[i][key]);
        if (const auto value = prestige[key]) {
            if (share < 0) share = std::max<std::int64_t>(prestige_share(goods_data(logistics_center(formation)), 0), 0);
            if (share >= 1) calculator.factor = fixed::wrap_add(calculator.factor, fixed::mul(value, share));
        }
    });
    return calculate(&calculator);
}

std::int64_t on_scaled(const void* unit, std::int64_t base, const Types* factors, void* text) {
    if (text) return native_scaled(unit, base, factors, text);
    if (!counting()) [[likely]] return scale(unit, base, *factors);
    scaled.fetch_add(1, std::memory_order_relaxed);
    std::int64_t result;
    if (Split::on()) {
        split_scaled.run(1, [&] { result = native_scaled(unit, base, factors, text); }, [&] { result = scale(unit, base, *factors); });
        return result;
    }
    result = scale(unit, base, *factors);
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_scaled(unit, base, factors, text); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("unit_modifier MISMATCH scaled native=%lld ours=%lld base=%lld", expected, result, base);
    }
    return result;
}

std::int64_t on_value(const void* unit, const Types* sums, const Types* factors, void* text, const void* const* extra, int without_battle) {
    const auto original = [&] { return native(unit, sums, factors, text, extra, without_battle); };
    if (text) return original();
    std::int64_t result;
    const auto replacement = [&] {
        if (ours(result, unit, *sums, *factors, extra, without_battle != 0)) return;
        if (counting()) declined.fetch_add(1, std::memory_order_relaxed);
        result = original();
    };
    if (!counting()) [[likely]] return replacement(), result;
    calls.fetch_add(1, std::memory_order_relaxed);
    if (Split::on()) {
        split.run(static_cast<std::uint64_t>(sums->end - sums->begin + (factors->end - factors->begin)), [&] { result = original(); }, replacement);
        return result;
    }
    replacement();
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = original(); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("unit_modifier MISMATCH native=%lld ours=%lld battle=%d extra=%d", expected, result, !without_battle, extra != nullptr);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI18CMilitaryFormationE6LookupEv", formation_of);
    want("__ZNK7TPdxRefI9CBuildingE6LookupEv", building_of);
    want("__ZNK7TPdxRefI7CBattleE6LookupEv", battle_of);
    want("__ZNK7TPdxRefI4CWarE6LookupEv", war_of);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", country_of);
    want("__ZNK7TPdxRefI10CCharacterE6LookupEv", character_of);
    want("__ZNK11CCombatUnit17GetBattleSideDataEv", battle_side);
    want("__ZNK18CMilitaryFormation18GetLogisticsCenterEv", logistics_center);
    want("__ZNK9CBuilding15LookupComponentIN19NBuildingComponents10SGoodsDataEEERKT_v", goods_data);
    want("__ZNK10CGoodsPool33CalcTotalPrestigeGoodCostFractionEN13GoodsCategory5ValueE", prestige_share);
    want("__ZN15NStaticModifier8GetCacheEv", static_modifiers);
    want("__ZNK7CBattle8HasEndedEv", battle_ended);
    want("__ZNK4CWar31CalcLowWarSupportBattleSeverityE7TPdxRefI8CCountryE", low_support);
    want("__ZNK17CProductionMethod18GetProfessionRatioERK8CPopType", profession_ratio);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI16CPopTypeDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", pop_types);
    want("__ZNK16CValueCalculator8GetValueEv", calculate);
    symbols.push_back({"__ZNK11CCombatUnit20GetModifierValueImplERK8CPdxSpanIKN15NJominiModifier13EModifierTypeEES6_P7CStringPK7CPdxPtrIKNS1_15CObjectModifierEENS_26EIncludeBattleSideModifierE", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_value), reinterpret_cast<void**>(&native)});
    symbols.push_back({"__ZNK11CCombatUnit20GetModifierValueImplE11CFixedPointRK8CPdxSpanIKN15NJominiModifier13EModifierTypeEEP7CString", &scaled_at});
    hooks.push_back({&scaled_at, reinterpret_cast<void*>(on_scaled), reinterpret_cast<void**>(&native_scaled)});
}

void report() {
    log("unit_modifier calls=%llu declined=%llu scaled=%llu checked=%llu mismatched=%llu", calls.load(), declined.load(), scaled.load(), checked.load(), mismatched.load());
    split.report("unit_modifier");
    split_scaled.report("unit_modifier.scaled");
}

} // namespace v3mac::unit_modifier
