#include "goods_pool.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>

// What pops, buildings, states and markets make and use are pools of goods, and all statistics,
// prices and predictions add them up. For every single good the game goes back to the database of
// goods twice, to turn a number into the good and the good into the same number.
namespace v3mac::goods_pool {
namespace {

using Combine = Pool& (*)(Pool& pool, const Pool& more);
using AddScaled = void (*)(Pool& pool, const Pool& more, std::int64_t factor);
using Change = void (*)(Pool& pool, const void* good, std::int64_t by);
using List = void (*)(const Pool& pool, Items& items);
using Value = std::int64_t (*)(const void* pricing, const Pool& pool, std::int64_t share);
using Total = std::int64_t (*)(const Pool& pool);
void *plus_at, *minus_at, *scaled_at, *change_at, *list_at, *price_at, *total_at;
Combine native_plus, native_minus;
AddScaled native_scaled;
Change native_change;
List native_list;
Value native_price;
Total native_total;
Pool& (*copy)(Pool& pool, const Pool& other);
Native game;

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
thread_local bool plain = false;  // inside the game's own code while it is timed or compared
enum Kind { kPlus, kMinus, kScaled, kChange, kList, kPrice, kTotal, kKinds };
constexpr const char* kNames[kKinds] = {"goods_pool.plus", "goods_pool.minus", "goods_pool.scaled", "goods_pool.change", "goods_pool.list", "goods_pool.price", "goods_pool.total"};
thread_local std::vector<Priced>* noted = nullptr;
struct alignas(128) Counter { std::atomic<std::uint64_t> calls, declined; } counters[kKinds];
std::atomic<std::uint64_t> checked, mismatched;
Split split[kKinds];

bool same(const Items& a, const Items& b, std::int32_t from) {
    if (a.count != b.count + from) return false;
    for (std::int32_t i = 0; i < b.count; ++i)
        if (std::memcmp(a.data + from + i, b.data + i, sizeof(Item))) return false;
    return true;
}
void compared(Kind kind, bool equal) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (!equal && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("goods_pool MISMATCH %s", kNames[kind]);
}

// Runs ours(pool), or original(pool) where only the game can.
template<class Ours, class Native>
void counted(Kind kind, Pool& pool, Ours&& ours, Native&& native) {
    if (plain) return native(pool);
    counters[kind].calls.fetch_add(1, std::memory_order_relaxed);
    const auto original = [&](Pool& to) {
        plain = true;
        native(to);
        plain = false;
    };
    const auto replacement = [&] {
        if (ours(pool)) return;
        counters[kind].declined.fetch_add(1, std::memory_order_relaxed);
        original(pool);
    };
    if (Split::on()) return split[kind].run(1, [&] { original(pool); }, replacement);
    if (!shadow || ++turn % shadow) return replacement();
    Pool expected = Pool::empty_like(pool);
    expected.allocator = expected.prestige_allocator = static_cast<Allocator*>(at<void*>(0x106c96b60));
    copy(expected, pool);
    original(expected);
    replacement();
    compared(kind, same(pool, expected));
}

template<Kind kKind, std::int64_t kSign>
Pool& on_combine(Pool& pool, const Pool& more) {
    const auto original = [&](Pool& to) { (kSign > 0 ? native_plus : native_minus)(to, more); };
    const auto ours = [&](Pool& to) {
        const auto goods = db_access::goods();
        return goods.usable() && add(to, more, kSign * fixed::kOne, [](std::int64_t v) { return fixed::wrap_mul(v, kSign); }, goods.count(), game);
    };
    if (counting()) [[unlikely]] return counted(kKind, pool, ours, original), pool;
    if (!ours(pool)) original(pool);
    return pool;
}

void on_scaled(Pool& pool, const Pool& more, std::int64_t factor) {
    if (!factor) return;
    const auto original = [&](Pool& to) { native_scaled(to, more, factor); };
    const auto ours = [&](Pool& to) {
        const auto goods = db_access::goods();
        return goods.usable() && add(to, more, factor, [factor](std::int64_t v) { return fixed::mul(v, factor); }, goods.count(), game);
    };
    if (counting()) [[unlikely]] return counted(kScaled, pool, ours, original);
    if (!ours(pool)) original(pool);
}

void on_change(Pool& pool, const void* good, std::int64_t by) {
    const auto original = [&](Pool& to) { native_change(to, good, by); };
    const auto ours = [&](Pool& to) {
        const auto goods = db_access::goods();
        const auto index = read<std::int32_t>(good, 8);
        if (!goods.usable() || index < 0 || index >= std::min(goods.count(), 128)) return false;
        change(to, index, by, game);
        return true;
    };
    if (counting()) [[unlikely]] return counted(kChange, pool, ours, original);
    if (!ours(pool)) original(pool);
}

void on_list(const Pool& pool, Items& items) {
    const auto ours = [&] {
        const auto goods = db_access::goods();
        return goods.usable() && list(pool, items, goods, at<void*>(0x106c96b60));
    };
    if (!counting()) [[likely]] {
        if (!ours()) native_list(pool, items);
        return;
    }
    counters[kList].calls.fetch_add(1, std::memory_order_relaxed);
    const auto replacement = [&] {
        if (ours()) return;
        counters[kList].declined.fetch_add(1, std::memory_order_relaxed);
        native_list(pool, items);
    };
    if (Split::on()) return split[kList].run(1, [&] { native_list(pool, items); }, replacement);
    if (!shadow || ++turn % shadow) return replacement();
    const auto before = items.count;
    Items expected{nullptr, 0, 0, static_cast<Allocator*>(at<void*>(0x106c96b60))};
    native_list(pool, expected);
    replacement();
    compared(kList, same(items, expected, before));
    if (expected.data) expected.allocator->release(expected.data);
}

std::int64_t on_price(const void* pricing, const Pool& pool, std::int64_t share) {
    const auto& prices = *reinterpret_cast<const Pool*>(static_cast<const std::uint8_t*>(pricing) + 0x9a0);
    const auto goods = db_access::goods();
    const bool usable = goods.usable() && all_exist(pool, goods.count());
    if (noted) [[unlikely]]
        for (int good = 0; good < 128; ++good)
            if (pool.bits[good >> 6] & prices.bits[good >> 6] & std::uint64_t{1} << (good & 63)) noted->push_back({pool.amounts[good], prices.amounts[good]});
    if (!usable) return native_price(pricing, pool, share);
    if (!counting()) [[likely]] return price(pool, prices, share);
    counters[kPrice].calls.fetch_add(1, std::memory_order_relaxed);
    std::int64_t sum = 0;
    if (Split::on()) return split[kPrice].run(1, [&] { sum = native_price(pricing, pool, share); }, [&] { sum = price(pool, prices, share); }), sum;
    sum = price(pool, prices, share);
    if (shadow && !(++turn % shadow)) compared(kPrice, sum == native_price(pricing, pool, share));
    return sum;
}

std::int64_t on_total(const Pool& pool) {
    const auto goods = db_access::goods();
    if (!goods.usable() || !all_exist(pool, goods.count())) return native_total(pool);
    const auto* all = read<const void* const*>(goods.self, 0xb0);
    if (!counting()) [[likely]] return total_cost(pool, all);
    counters[kTotal].calls.fetch_add(1, std::memory_order_relaxed);
    std::int64_t sum = 0;
    if (Split::on()) return split[kTotal].run(1, [&] { sum = native_total(pool); }, [&] { sum = total_cost(pool, all); }), sum;
    sum = total_cost(pool, all);
    if (shadow && !(++turn % shadow)) compared(kTotal, sum == native_total(pool));
    return sum;
}

} // namespace

void note_prices(std::vector<Priced>* list) { noted = list; }

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    db_access::want_goods(symbols);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    const auto replace = [&](const char* name, void*& target, auto* replacement, auto& native) {
        symbols.push_back({name, &target});
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    want("__ZN10CGoodsPoolaSERKS_", copy);
    want("__ZN10CGoodsPool15EnsureAllocatedEv", game.allocate);
    want("__ZN10CGoodsPool14RemovePrestigeEi", game.remove_prestige);
    want("__ZN10CGoodsPool18MergePrestigeEntryERKNS_14SPrestigeEntryE11CFixedPoint", game.merge_prestige);
    replace("__ZN10CGoodsPoolpLERKS_", plus_at, on_combine<kPlus, 1>, native_plus);
    replace("__ZN10CGoodsPoolmIERKS_", minus_at, on_combine<kMinus, -1>, native_minus);
    replace("__ZN10CGoodsPool3AddERKS_11CFixedPoint", scaled_at, on_scaled, native_scaled);
    replace("__ZN10CGoodsPool6ChangeINSt3__14plusIvEEEEvRK6CGoods11CFixedPointT_", change_at, on_change, native_change);
    replace("__ZNK10CGoodsPool23BuildGoodsDataUnorderedER9CPdxArrayI10SGoodsDataiE", list_at, on_list, native_list);
    replace("__ZNK17CStatePricingData18GetProductionPriceERK10CGoodsPool11CFixedPoint", price_at, on_price, native_price);
    replace("__ZNK10CGoodsPool18CalculateTotalCostEv", total_at, on_total, native_total);
}

void report() {
    for (int i = 0; i < kKinds; ++i) {
        if (const auto calls = counters[i].calls.load()) log("%s calls=%llu declined=%llu", kNames[i], calls, counters[i].declined.load());
        split[i].report(kNames[i]);
    }
    log("goods_pool checked=%llu mismatched=%llu", checked.load(), mismatched.load());
}

} // namespace v3mac::goods_pool
