#include "food_info.hpp"
#include "features.hpp"
#include "need_pack.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

extern "C" {
void* v3mac_food_exits[3];  // of a level: the native code, the next level (100cdedfc); after the table is empty (100cde9ac)
void v3mac_food_start(void* cache);
int v3mac_food_level(void* cache, std::int64_t next_level, void* pool, const std::uint8_t* frame);

// In UpdatePopNeeds, once the table is empty (100cde934): the game would make room for 128 entries.
__attribute__((naked)) void v3mac_food_start_point() {
    __asm__("mov x0, x28\n"
            "bl _v3mac_food_start\n"
            "adrp x17, _v3mac_food_exits@PAGE\n"
            "add x17, x17, _v3mac_food_exits@PAGEOFF\n"
            "ldr x17, [x17, #16]\n"
            "br x17\n");
}
// For one level, when its pool is full (100cdf16c): the game would add an entry to the table.
__attribute__((naked)) void v3mac_food_level_point() {
    __asm__("mov x0, x28\n"
            "ldr x1, [sp, #0x60]\n"
            "mov x2, x21\n"
            "mov x3, sp\n"
            "bl _v3mac_food_level\n"
            "adrp x17, _v3mac_food_exits@PAGE\n"
            "add x17, x17, _v3mac_food_exits@PAGEOFF\n"
            "ldr x17, [x17, w0, uxtw #3]\n"
            "br x17\n");
}
}

// Every week the game empties and fills these tables for every culture in every state. They are so large
// and so many that on a machine with 16 GB, macOS compresses them in between and has to restore them
// each time.
namespace v3mac::food_info {
namespace {

struct Info {  // CMarketCulturePopNeedCache::SPopNeedInfo
    Item* items;
    std::int32_t capacity, count;
    Allocator* allocator;
    std::uint8_t unused[0xd8];
    std::int64_t total;
};
static_assert(offsetof(Info, total) == 0xf0);

using Get = const Info& (*)(const void* cache, const void* package);
void *start_at, *level_at, *get_at, *start_original;
Get native_get;
std::int64_t (*total_cost)(const void* pool);
const void* const* (*buy_packages)(void* resource);

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> stored, asked, missing, checked, mismatched;

const void* no_entries() { return at(0x106c605f8); }
std::int32_t levels() { return *at<const std::int32_t*>(0x106ddb5a0); }
bool fits() {
    static const bool result = levels() <= Block::kLevels && db_access::goods().count() <= Block::kGoods;
    return result;
}

// When the results are compared, the game keeps its tables, and ours are elsewhere. The pools of a cache
// stay where they are, but a new cache may get the place of an old one.
thread_local bool new_cache = false;
struct Aside {
    std::mutex lock;
    std::unordered_map<const void*, Table> tables;
} aside[64];
template<class Work>
void with_table(void* cache, Work&& work) {
    if (!shadow) [[likely]] return work(*reinterpret_cast<Table*>(static_cast<std::uint8_t*>(cache) + 0x20));
    const auto* pools = read<const void*>(cache, 8);
    if (!pools) return;
    auto& part = aside[reinterpret_cast<std::uintptr_t>(pools) >> 13 & 63];
    std::lock_guard guard(part.lock);
    work(part.tables.try_emplace(pools, Table{const_cast<void*>(no_entries()), 0, 0, 0, 0, at<Allocator*>(0x106c96b60)}).first->second);
}

std::int32_t level_of(const void* package) {
    const void* packages = *buy_packages(at<void*>(0x106c55180));
    if (!packages) return -1;
    const auto count = read<std::int32_t>(packages, 0xbc);
    const auto* all = read<const void* const*>(packages, 0xb0);
    if (const auto index = read<std::int32_t>(package, 8); index >= 0 && index < count && all[index] == package) return index;
    const auto* const found = std::find(all, all + count, package);
    return found == all + count ? -1 : static_cast<std::int32_t>(found - all);
}

const Info& ours(const void* cache, const void* package) {
    static thread_local struct {
        Info info;
        Item items[Block::kGoods];
    } answer;
    const auto goods = db_access::goods();
    auto& info = answer.info;
    info.items = answer.items;
    info.count = 0;
    info.total = -1;
    with_table(const_cast<void*>(cache), [&](const Table& table) {
        info.total = load(table, no_entries(), level_of(package), [&](int good, std::int64_t amount) {
            answer.items[info.count++] = {goods[good], amount, nullptr, 0, 0, nullptr};
        });
    });
    if (info.total < 0 && !info.count) info.total = 0;  // as in the empty entry that the game has for this case
    return info;
}

const Info& on_get(const void* cache, const void* package) {
    if (!fits()) [[unlikely]] return native_get(cache, package);
    const auto& result = ours(cache, package);
    if (!counting()) [[likely]] return result;
    asked.fetch_add(1, std::memory_order_relaxed);
    if (!result.total) missing.fetch_add(1, std::memory_order_relaxed);
    if (!shadow) return result;
    const auto& expected = native_get(cache, package);
    checked.fetch_add(1, std::memory_order_relaxed);
    bool same = expected.count == result.count && expected.total == result.total;
    for (std::int32_t i = 0; same && i < result.count; ++i) same = expected.items[i].good == result.items[i].good && expected.items[i].amount == result.items[i].amount;
    if (!same && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("food_info MISMATCH goods %d / %d total %lld / %lld", expected.count, result.count, expected.total, result.total);
    return expected;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    db_access::want_goods(symbols);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK10CGoodsPool18CalculateTotalCostEv", total_cost);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI19CBuyPackageDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", buy_packages);
    symbols.push_back({"__ZNK26CMarketCulturePopNeedCache16GetBasicFoodInfoERK11CBuyPackage", &get_at});
    hooks.push_back({&get_at, reinterpret_cast<void*>(on_get), reinterpret_cast<void**>(&native_get)});
    start_at = at(0x100cde934);
    level_at = at(0x100cdf16c);
    v3mac_food_exits[1] = at(0x100cdedfc);
    v3mac_food_exits[2] = at(0x100cde9ac);
    hooks.push_back({&start_at, reinterpret_cast<void*>(v3mac_food_start_point), &start_original});
    hooks.push_back({&level_at, reinterpret_cast<void*>(v3mac_food_level_point), &v3mac_food_exits[0]});
}

void report() {
    log("food_info stored=%llu asked=%llu missing=%llu checked=%llu mismatched=%llu", stored.load(), asked.load(), missing.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::food_info

void v3mac_food_start(void* cache) {
    using namespace v3mac;
    using namespace v3mac::food_info;
    new_cache = !read<const void*>(cache, 8);
    auto* const pools = read<goods_pool::Pool*>(cache, 8);
    const auto count = read<std::int32_t>(cache, 0x14);
    with_table(cache, [&](Table& table) {
        forget(table, no_entries(), [&](std::int32_t level) {
            if (need_pack::slab && level < count) need_pack::idle(pools[level]);
        });
    });
}

int v3mac_food_level(void* cache, std::int64_t next_level, void* pool, const std::uint8_t* frame) {
    using namespace v3mac;
    using namespace v3mac::food_info;
    if (!fits()) return 0;
    const auto* need = read<const void*>(frame, 0x18);
    const auto& lists = *reinterpret_cast<const Array<Bought>*>(frame + 0x178);
    std::span<const Item> items;
    for (std::int32_t i = 0; i < lists.count; ++i)
        if (lists.data[i].need == need) {
            items = {lists.data[i].items, static_cast<std::size_t>(lists.data[i].count)};
            break;
        }
    const auto total = total_cost(pool);
    with_table(cache, [&](Table& table) {
        if (new_cache) forget(table, no_entries(), [](std::int32_t) {});
        new_cache = false;
        store(table, no_entries(), static_cast<std::int32_t>(next_level) - 1, levels(), std::clamp(read<std::int32_t>(need, 0x3c), 0, 32), items, total);
    });
    // Only if this is about the levels that have pops, not about all of them.
    if (need_pack::slab && read<std::int32_t>(frame, 0x34)) need_pack::filled(*static_cast<goods_pool::Pool*>(pool));
    if (counting()) [[unlikely]] stored.fetch_add(1, std::memory_order_relaxed);
    return shadow ? 0 : 1;
}
