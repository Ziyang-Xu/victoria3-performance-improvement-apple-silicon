#include "buy_package.hpp"
#include "db_access.hpp"
#include "features.hpp"
#include "fixed.hpp"
#include "modifier_table.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// What a pop's state, country, faith, culture and work add to its standard of living. Four tasks a
// day ask for every pop. The game keeps the modifiers alive meanwhile by counting their users, and
// all threads fight for the counters of the big states and factories, although nothing changes
// modifiers while pops are calculated.
namespace v3mac::sol_modifiers {
namespace {

using Modifiers = int (*)(const void* pop, void* text, void* parts);
void* target;
Modifiers native;
using Lookup = const std::uint8_t* (*)(const void* ref);
Lookup state_of, country_of, culture_of, building_of;
goods_pool::Pool& (*bought)(const void* state, const void* culture_type, int wealth);
const void* const* (*pop_types)(void* resource);
std::int64_t (*prestige_share)(const void* pool, std::uint8_t category);
constexpr std::uint8_t kAll = 4;  // categories of goods

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, declined, checked, mismatched;
Split split;

const std::uint8_t* deref(const void* p, std::size_t offset) { return read<const std::uint8_t*>(p, offset); }
bool ask(const void* object, std::size_t method) { return (*static_cast<bool (***)(const void*)>(const_cast<void*>(object)))[method](object); }

// CBuildingType::GetSoLAddValue: of the type of building for this type of pop, and of the group of
// the building and all groups above.
std::int64_t of_work(const void* building_type, const void* pop_type, const ModifierTable& modifier, const void* types) {
    const auto index = read<std::int32_t>(pop_type, 8);
    std::int64_t sum = modifier[ModifierKey(read<const std::uint16_t*>(types, 0xfd8)[index * 19 + 13])];
    for (const void* group = deref(building_type, 0x158); ask(group, 7); group = deref(group, 0x208)) {
        sum = fixed::wrap_add(sum, modifier[ModifierKey(read<std::uint16_t>(group, 0x1bc))]);
        if (const auto type = read<const std::uint16_t*>(group, 0x1f0)[index]; type != 0xffff) sum = fixed::wrap_add(sum, modifier[ModifierKey(type)]);
    }
    return sum;
}

bool ours(const void* pop, int& result) {
    const auto* at_pop = static_cast<const std::uint8_t*>(pop);
    const void* types = *pop_types(at<void*>(0x106c54008));
    if (!types) return false;
    const auto* state = state_of(at_pop + 0x40);
    const auto in_state = ModifierTable::of_object(deref(state, 0x17e8));
    auto sum = read<std::int64_t>(state, 0xc00);
    if (pops::valid(pop)) {
        const auto id = pops::id(pop);
        const auto columns = pops::Columns::current();
        if (!columns.has(id)) return false;
        const auto* country = country_of(state + 0xe68);
        sum = fixed::wrap_add(sum, ModifierTable::of_object(deref(country, 0x9b0))[ModifierKey(read<std::uint16_t>(deref(columns.status(id), 0x60), 0x16))]);
        if (const auto level = read<std::int32_t>(columns.social_class(id), 0xe8); level <= 2)  // CSocialClass::GetStrata
            sum = fixed::wrap_add(sum, read<std::int64_t>(state, 0xc08 + static_cast<std::ptrdiff_t>(level) * 8));
    }
    const auto* culture_type = deref(culture_of(at_pop + 0x48), 0x38);
    sum = fixed::wrap_add(sum, in_state[ModifierKey(read<std::uint16_t>(culture_type, 0x222))]);
    sum = fixed::wrap_add(sum, in_state[ModifierKey(read<std::uint16_t>(deref(pop, 0x18), 0xc0))]);
    if (const auto* building = building_of(at_pop + 0x44); ask(building + 8, 2))
        sum = fixed::wrap_add(sum, of_work(deref(building, 0xf0), deref(pop, 0x10), ModifierTable::of_object(deref(deref(building, 0x260), 0x30)), types));

    std::int64_t from_prestige = 0;
    const int wealth = read<std::int32_t>(pop, 0x50);
    if (auto& goods = bought(state, culture_type, wealth); goods.prestige_count > 0) {
        const auto work_out = [](const void* pool) { return prestige_share(pool, kAll); };
        const auto part = buy_package::keeps_shares ? buy_package::share(goods, work_out) : work_out(&goods);
        const auto share = std::min(fixed::mul(*at<const std::int64_t*>(0x106ddba40), part), *at<const std::int64_t*>(0x106ddba58));
        from_prestige = fixed::rounded(fixed::mul(wealth * fixed::kOne, share));
    }
    result = static_cast<int>(static_cast<std::uint32_t>(from_prestige) + static_cast<std::uint32_t>(sum / fixed::kOne));
    return true;
}

int on_modifiers(const void* pop, void* text, void* parts) {
    if (text || parts) return native(pop, text, parts);
    int result;
    if (!counting()) [[likely]] return ours(pop, result) ? result : native(pop, nullptr, nullptr);
    calls.fetch_add(1, std::memory_order_relaxed);
    const auto replacement = [&] {
        if (ours(pop, result)) return;
        declined.fetch_add(1, std::memory_order_relaxed);
        result = native(pop, nullptr, nullptr);
    };
    if (Split::on()) {
        split.run(1, [&] { result = native(pop, nullptr, nullptr); }, replacement);
        return result;
    }
    replacement();
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const int expected = native(pop, nullptr, nullptr); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("sol_modifiers MISMATCH pop=%u native=%d ours=%d", read<std::uint32_t>(pop, 8), expected, result);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI6CStateE6LookupEv", state_of);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", country_of);
    want("__ZNK7TPdxRefI8CCultureE6LookupEv", culture_of);
    want("__ZNK7TPdxRefI9CBuildingE6LookupEv", building_of);
    want("__ZNK6CState21GetBuyPackageContentsERK12CCultureTypei", bought);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI16CPopTypeDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", pop_types);
    want("__ZNK10CGoodsPool33CalcTotalPrestigeGoodCostFractionEN13GoodsCategory5ValueE", prestige_share);
    symbols.push_back({"__ZNK4CPop15GetSoLModifiersEP7CStringP14SPopSoLLogInfo", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_modifiers), reinterpret_cast<void**>(&native)});
}

void report() {
    log("sol_modifiers calls=%llu declined=%llu checked=%llu mismatched=%llu", calls.load(), declined.load(), checked.load(), mismatched.load());
    split.report("sol_modifiers");
}

} // namespace v3mac::sol_modifiers
