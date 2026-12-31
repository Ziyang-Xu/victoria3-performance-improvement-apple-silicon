#include "buy_package.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

extern "C" {
void* v3mac_basket_exits[2];  // the native code; what follows once the pool is full (100cdf154)
int v3mac_basket(const std::uint8_t* frame, void* costs, std::int64_t level, void* pool);

// In UpdatePopNeeds, for one wealth level (100cdeecc): x28 has the cache with its pools, x27 the costs,
// x19 the level, and the stack all else.
__attribute__((naked)) void v3mac_basket_point() {
    __asm__("ldur x8, [x28, #0x8]\n"
            "mov w9, #0x50\n"
            "madd x21, x19, x9, x8\n"  // expected there afterwards
            "mov x0, sp\n"
            "mov x1, x27\n"
            "mov x2, x19\n"
            "mov x3, x21\n"
            "bl _v3mac_basket\n"
            "adrp x17, _v3mac_basket_exits@PAGE\n"
            "add x17, x17, _v3mac_basket_exits@PAGEOFF\n"
            "ldr x17, [x17, w0, uxtw #3]\n"
            "br x17\n");
}
}

// Every week each state works out for each culture what a pop buys at some 30 levels of wealth. For
// every level the game looks up the same weights, sums and ratios of the same goods again, although
// only the amounts differ, and writes lists of goods only to add them up in a pool.
namespace v3mac::buy_package {
bool keeps_shares = false;
namespace {

using All = void (*)(void* self, const void* culture, const void* state, void* costs, void* data, std::uint64_t a, std::uint64_t b);
using One = void (*)(const void* self, Array<Cost>& costs, Array<Bought>& amounts, const void* package, const void* data, const Pool& extra);
void *all_at, *point, *kinds_at;
All native_all;
One native_one;
goods_pool::Native game;
void* const* (*kinds_database)(void* resource);
const Array<const void*>& (*kinds_of)(const void* database, const void* good);
void (*clear)(Pool& pool);
void (*add)(Pool& pool, const void* good, std::int64_t amount);
void (*add_kind)(Pool& pool, const void* type, std::int64_t amount);
const goods_pool::Prestige* (*find_prestige)(const Pool& pool, int good);
std::int64_t (*get)(const Pool& pool, const void* good);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
struct Now {
    Book book;
    bool open = false;
    const void* last = nullptr;  // the package before, if its lists are not all there
    Array<Cost>* last_costs = nullptr;
};
thread_local Now now;  // the culture whose needs this thread is working out
std::atomic<std::uint64_t> cultures, packages, declined, checked, mismatched;
Split split;

struct Known {
    static bool valid(const void* good) { return (*static_cast<bool (***)(const void*)>(const_cast<void*>(good)))[7](good); }
    static std::span<const void* const> kinds(const void* good) {
        const auto* database = *kinds_database(kinds_at);
        if (!database) return {};
        const auto& types = kinds_of(database, good);
        return {types.data, static_cast<std::size_t>(std::max(types.count, 0))};
    }
};

// The same as the game does it, step by step, into arrays and a pool of our own.
struct Expected {
    Allocator* allocator = at<Allocator*>(0x106c96b60);
    Array<Cost> costs{nullptr, 0, 0, allocator};
    Array<Bought> amounts{nullptr, 0, 0, allocator};
    Pool pool;

    Expected(const Pool& like, const void* package, const void* data, const Pool& extra, const Pool& state) : pool(Pool::empty_like(like)) {
        pool.allocator = pool.prestige_allocator = allocator;
        native_one(nullptr, costs, amounts, package, data, extra);
        clear(pool);
        for (std::int32_t i = 0; i < amounts.count; ++i)
            for (std::int32_t k = 0; k < amounts.data[i].count; ++k) {
                const auto& item = amounts.data[i].items[k];
                add(pool, item.good, item.amount);
                const auto* entry = find_prestige(state, read<std::int32_t>(item.good, 8));
                if (!entry) continue;
                const auto types = Known::kinds(item.good);
                for (std::size_t kind = 0; kind < std::min<std::size_t>(types.size(), 3); ++kind) {
                    if (entry->amounts[kind] < 1) continue;
                    const auto total = get(state, item.good);
                    add_kind(pool, types[kind], fixed::mul(total ? fixed::div(entry->amounts[kind], total) : -1, item.amount));
                }
            }
    }
    ~Expected() {
        for (std::int32_t i = 0; i < amounts.count; ++i) drop(amounts.data[i]);
        if (amounts.data) allocator->release(amounts.data);
        if (costs.data) allocator->release(costs.data);
    }
    bool same(const Array<Cost>& c, const Array<Bought>& a, const Pool& p, const void* listed) const {
        if (c.count != costs.count || !goods_pool::same(p, pool) || p.count != pool.count) return false;
        for (std::int32_t i = 0; i < c.count; ++i)
            if (c.data[i].need != costs.data[i].need || c.data[i].cost != costs.data[i].cost) return false;
        const auto of = [&](const Array<Bought>& all) -> const Bought* {
            for (std::int32_t i = 0; i < all.count; ++i)
                if (all.data[i].need == listed) return &all.data[i];
            return nullptr;
        };
        const auto *x = of(a), *y = of(amounts);
        if (!x || !y) return x == y;
        if (x->count != y->count) return false;
        for (std::int32_t i = 0; i < x->count; ++i)
            if (std::memcmp(&x->items[i], &y->items[i], sizeof(Item))) return false;
        return true;
    }
};

void on_all(void* self, const void* culture, const void* state, void* costs, void* data, std::uint64_t a, std::uint64_t b) {
    const auto original = [&] { native_all(self, culture, state, costs, data, a, b); };
    const auto ours = [&] {
        now.book.clear();
        now.last = nullptr;
        now.open = true;
        original();
        now.open = false;
    };
    if (!counting()) [[likely]] return ours();
    cultures.fetch_add(1, std::memory_order_relaxed);
    if (Split::on()) return split.run(1, original, ours);
    ours();
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    db_access::want_goods(symbols);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK26CMarketCulturePopNeedCache16UpdateBuyPackageER13SPopNeedCostsR20SPopNeedGoodsAmountsRK11CBuyPackageRK18SMarketPopNeedDataRK10CGoodsPool",
         native_one);
    want("__ZN10CGoodsPool15EnsureAllocatedEv", game.allocate);
    want("__ZN10CGoodsPool14RemovePrestigeEi", game.remove_prestige);
    want("__ZN10CGoodsPool5ClearEv", clear);
    want("__ZN10CGoodsPool3AddERK6CGoods11CFixedPoint", add);
    want("__ZN10CGoodsPool16AddPrestigeGoodsERK17CPrestigeGoodType11CFixedPoint", add_kind);
    want("__ZNK10CGoodsPool12FindPrestigeEi", find_prestige);
    want("__ZNK10CGoodsPool3GetERK6CGoods", get);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI25CPrestigeGoodTypeDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_",
         kinds_database);
    want("__ZNK25CPrestigeGoodTypeDatabase18GetPrestigeGoodsOfERK6CGoods", kinds_of);
    kinds_at = at(0x106c53eb0);
    symbols.push_back({"__ZN26CMarketCulturePopNeedCache14UpdatePopNeedsERK8CCultureRK6CStateR9CPdxArrayI13SPopNeedCostsiER18SMarketPopNeedDatabb", &all_at});
    hooks.push_back({&all_at, reinterpret_cast<void*>(on_all), reinterpret_cast<void**>(&native_all)});
    keeps_shares = true;
    // Of each culture the game keeps the food in a table with 128 places of 264 bytes, and goes through all
    // places every week, although only some 30 are used. A table that grows as needed ends up with 32 or 64.
    static const std::uint32_t skip = 0x1400001c;  // b 100cde9ac, past the call that makes room
    overwrite(at(0x100cde93c), &skip, 1);
    point = at(0x100cdeecc);
    v3mac_basket_exits[1] = at(0x100cdf154);
    hooks.push_back({&point, reinterpret_cast<void*>(v3mac_basket_point), &v3mac_basket_exits[0]});
}

void report() {
    log("buy_package cultures=%llu packages=%llu declined=%llu checked=%llu mismatched=%llu", cultures.load(), packages.load(), declined.load(),
        checked.load(), mismatched.load());
    split.report("buy_package");
}

} // namespace v3mac::buy_package

int v3mac_basket(const std::uint8_t* frame, void* costs_at, std::int64_t level, void* pool_at) {
    using namespace v3mac;
    using namespace v3mac::buy_package;
    auto& pool = *static_cast<Pool*>(pool_at);
    forget_share(pool);
    if (!now.open) return 0;
    static const Defaults defaults{*at<const void**>(0x106c70fa0), at<Allocator*>(0x106c96b60)};
    auto& amounts = *reinterpret_cast<Array<Bought>*>(const_cast<std::uint8_t*>(frame) + 0x178);
    auto& costs = read<Array<Cost>*>(costs_at, 0)[level];
    const auto* package = read<const void*>(frame, 0x50);
    const auto* data = read<const void*>(frame, 0x40);
    const auto* listed = read<const void*>(frame, 0x18);
    const Place place{read<const std::uint8_t*>(data, 0), *read<const Pool*>(frame, 0x38),
                      *reinterpret_cast<const Pool*>(read<const char*>(frame, 0x80) + 0xca0)};
    const auto goods = db_access::goods();
    Amounts wanted;
    const bool count = counting();
    if (count) [[unlikely]] packages.fetch_add(1, std::memory_order_relaxed);
    if (!goods.usable() || listed == defaults.need || !wanted.find(now.book, package, place, Known{})) {
        // The game may leave a list as the level before had it, so that level's lists have to be there.
        if (now.last) native_one(nullptr, *now.last_costs, amounts, now.last, data, place.extra);
        now.last = nullptr;
        if (count) declined.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    buy(now.book, wanted, costs, amounts, pool, listed, goods.count(), defaults, game, add_kind);
    now.last = package;
    now.last_costs = &costs;
    if (count && shadow && !(++turn % shadow)) [[unlikely]] {
        checked.fetch_add(1, std::memory_order_relaxed);
        const Expected expected(pool, package, data, place.extra, place.state);
        if (!expected.same(costs, amounts, pool, listed) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("buy_package MISMATCH");
    }
    return 1;
}
