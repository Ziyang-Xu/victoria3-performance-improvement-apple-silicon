#include "db_access.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <time.h>
#include <utility>

// Every look at a game database asks for the thread's current transaction level three times and for
// the previous one once, each through one or two thread-local variables. Another level than the first
// is only open while databases are loaded anew. Until then each database stays where it is, so the
// place is remembered, and the accessors only compare. They are so short then that they are written
// over the old ones: a hook would cost more than they do.
namespace v3mac::db_access {
namespace {

using Access = void* (*)(void* resource);
using FromIndex = const void* (*)(int index);
using IsIndex = bool (*)(int index);

#define V3_DATABASE(name) \
    "__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI" name "NS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_"
// Those that showed up in profiles, most expensive first: they are hooked instead when checks are on.
constexpr const char* kNames[] = {
    V3_DATABASE("14CGoodsDatabase"), V3_DATABASE("16CPopTypeDatabase"), V3_DATABASE("17CBuildingDatabase"),
    V3_DATABASE("19CBuyPackageDatabase"), V3_DATABASE("16CLawTypeDatabase"), V3_DATABASE("26CInterestGroupTypeDatabase"),
    V3_DATABASE("16CPopNeedDatabase"), V3_DATABASE("20CSocialClassDatabase"), V3_DATABASE("22CBuildingGroupDatabase"),
    V3_DATABASE("17CReligionDataBase"), V3_DATABASE("17CIdeologyDataBase"), V3_DATABASE("25CStrategicRegionsDatabase"),
    V3_DATABASE("24CCountryCreationDatabase"), V3_DATABASE("25CInterestTierTypeDatabase"),
    V3_DATABASE("28CStateRegionTemplateDatabase"), V3_DATABASE("25CPrestigeGoodTypeDatabase"),
    V3_DATABASE("19CAIStrategyDataBase"), V3_DATABASE("26CCountryDefinitionDatabase"), V3_DATABASE("25CAcceptanceStatusDatabase"),
    "__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrIN15NJominiModifier31CModifierTypeDefinitionDatabaseENS1_14default_deleteIS4_EEEEE18AccessOrSetEmplaceIJEEERS7_DpOT_",
};
#undef V3_DATABASE
constexpr std::size_t kCount = std::size(kNames);

// All of them. They are the same code; one is left as it is and stands for the old code of all.
constexpr std::uint32_t kAccessors[] = {
    0x60aac, 0x63d30, 0x63e04, 0x63ed8, 0x8cdb4, 0x8ea90, 0x9f2ec, 0x9f6bc, 0x9fa60, 0xa1184, 0xb50e8, 0xc37c4, 0xcfa68, 0xd3598, 0xd366c, 0xd3eac,
    0xd8d0c, 0xddb70, 0xde4e4, 0xde9f0, 0xdeefc, 0xdf408, 0xe4208, 0xe46fc, 0xe9500, 0xe99f4, 0xee8c4, 0xeedd0, 0xef2dc, 0xf4120, 0xf462c, 0xf9434,
    0xf9940, 0xfe770, 0xfec7c, 0x103b3c, 0x108a04, 0x108f10, 0x10941c, 0x10e328, 0x10eaec, 0x10eff8, 0x110248, 0x115098, 0x1155a4, 0x115ab0, 0x11a914,
    0x11f754, 0x12457c, 0x124d40, 0x129b84, 0x12a090, 0x12a59c, 0x12aaa8, 0x12afb4, 0x12b778, 0x1305c4, 0x130ad0, 0x130fdc, 0x1314e8, 0x1319f4, 0x131f00,
    0x13240c, 0x137250, 0x13775c, 0x13c590, 0x1413f0, 0x1418fc, 0x14675c, 0x146c68, 0x147174, 0x14bfa8, 0x150dc0, 0x1512cc, 0x1517d8, 0x151ce4, 0x1524c4,
    0x1529d8, 0x152ef4, 0x15800c, 0x15cf7c, 0x1620d0, 0x166f14, 0x1672a0, 0x16c224, 0x1712d0, 0x1717e4, 0x171cf0, 0x1721fc, 0x177188, 0x17771c, 0x177c28,
    0x178134, 0x17d060, 0x181fc0, 0x186ee8, 0x18be80, 0x190d30, 0x191314, 0x191820, 0x191d2c, 0x192238, 0x192744, 0x192c50, 0x19315c, 0x193668, 0x193b74,
    0x194080, 0x19458c, 0x19979c, 0x199ca8, 0x1a3cc0, 0x1a8b08, 0x1ad92c, 0x1b2834, 0x1b7688, 0x1bc35c, 0x1c1018, 0x1c5e5c, 0x1cac88, 0x1cb194, 0x1cb6a0,
    0x1cbbac, 0x1d09d8, 0x1d9ff8, 0x1dee5c, 0x1e3c6c, 0x1e4160, 0x1e485c, 0x1e9720, 0x1ee754, 0x1eec60, 0x1ef16c, 0x1f3fb0, 0x1f44bc, 0x1f49c8, 0x1f4ed4,
    0x1f53e0, 0x1f58ec, 0x1f5df8, 0x1f6304, 0x1f6810, 0x1fb624, 0x20047c, 0x2052dc, 0x20a120, 0x20f014, 0x213ef0, 0x218d54, 0x21db98, 0x2229fc, 0x58f5b0,
    0xa61864, 0xaa4ec4, 0xc6f4e8, 0x12b2724, 0x1336bc4, 0x14504cc, 0x15a612c, 0x163c240, 0x16a1c84, 0x1bb11bc, 0x1bb1410, 0x1bb1664, 0x25316e8, 0x2789c40,
    0x318d85c, 0x32a1bec, 0x34f6528, 0x366c8c8, 0x391e964, 0x392dc9c, 0x3abcd04, 0x3adc48c, 0x3bebf30, 0x3cdfb04, 0x3d0688c, 0x3d07748, 0x3d0f218,
    0x3d0f820, 0x3d20820, 0x3d21700, 0x3d2c224, 0x3ea0708, 0x3ea1294, 0x411c0fc, 0x41b1918, 0x41b2650, 0x41b2f10, 0x41e86d8, 0x4209a60, 0x4220468,
    0x4ceaac0, 0x4ceafcc, 0x4f4c6d0,
};
constexpr std::uintptr_t kText = 0x100000000, kIntact = 0x100063d30, kGoodsAccessor = 0x100108f10, kGoods = 0x106c6cf10;
constexpr std::size_t kWords = 53, kAll = std::size(kAccessors);

void* targets[kCount];
Access native[kCount];
FromIndex from_index_target, native_from_index;
IsIndex is_index_target, native_is_index;
const std::int32_t* (*current_level)();  // address of a thread-local variable of the game

std::uint64_t shadow = 0;  // compare every Nth call with the native result; 0 = never
bool count = false;
std::atomic<std::uint64_t> checked, mismatched, scopes;
struct alignas(128) Counter { std::atomic<std::uint64_t> calls, fallback; } counters[kCount + 2];
thread_local std::uint64_t turn;

std::int32_t level() {
    thread_local const std::int32_t* address = nullptr;
    if (!address) [[unlikely]] address = current_level();
    return *address;
}

Entry entries[kAll];
std::atomic<int> open_levels;  // besides the first. Changed, like all that is remembered, under the lock.
std::mutex mutex;
Database* known = nullptr;

using Open = void (*)(void* scope, const void* name);
using Close = void (*)(void* scope);
using End = void (*)();
void *open_at, *close_at, *end_at;
Open native_open;
Close native_close;
End native_end;

void* slow(void* resource, Entry* entry) {
    void* place = existing(resource, level());
    if (!place) return at<Access>(kIntact)(resource);
    if (open_levels.load(std::memory_order_relaxed)) return place;
    std::lock_guard guard(mutex);
    if (!open_levels) {
        entry->place.store(place, std::memory_order_relaxed);
        entry->resource.store(resource, std::memory_order_release);
    }
    return place;
}

} // namespace

void forget() {
    for (auto& entry : entries) entry.resource.store(nullptr, std::memory_order_relaxed);
    for (; known; known = known->next_) known->place_.store(nullptr, std::memory_order_relaxed);
}

void* Database::find() {
    if (multiplayer()) return nullptr;
    void* place = existing(at<void*>(resource_), level());
    if (!place || open_levels.load(std::memory_order_relaxed)) return place;
    std::lock_guard guard(mutex);
    if (!open_levels && !place_.load(std::memory_order_relaxed)) {
        next_ = known, known = this;
        place_.store(place, std::memory_order_release);
    }
    return place;
}

Goods goods() {
    static constinit Database all(kGoods);
    return {all.get()};
}

void want_goods(std::vector<Symbol>& symbols) {
    symbols.push_back({"__ZN16NPdxTransactions34AccessCurrentTransactionScopeIndexEv", reinterpret_cast<void**>(&current_level)});
}

namespace {

// Every task on a worker thread also carries a scope, but one that only takes over the level of the
// thread that started it. Only a scope that owns its level has opened one, and closes it.
constexpr std::size_t kState = 0x18;
bool owns_level(const void* scope) { return read<std::uint8_t>(scope, kState) == 0; }

void stop_remembering() {
    std::lock_guard guard(mutex);
    ++open_levels;
    forget();
}
void remember_again() {
    std::lock_guard guard(mutex);
    --open_levels;
}
void on_open(void* scope, const void* name) {
    stop_remembering();  // before: a level is opened by one thread and seen by the tasks it starts
    native_open(scope, name);
    if (owns_level(scope)) scopes.fetch_add(1, std::memory_order_relaxed), databases_change = true;
    else remember_again();  // the name was known, the level stays
}
void on_end() {  // the game quits and takes all databases down
    stop_remembering();
    databases_change = true;
    native_end();
}
void on_close(void* scope) {
    const bool closes = owns_level(scope);
    native_close(scope);
    if (closes) remember_again();
}

template<class Result, class Native>
Result verified(std::size_t which, bool ours, Result result, Native again) {
    auto& c = counters[which];
    c.calls.fetch_add(1, std::memory_order_relaxed);
    if (!ours) c.fallback.fetch_add(1, std::memory_order_relaxed);
    if (ours && shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (again() != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("db_access MISMATCH %zu", which);
    }
    return result;
}

// Only with checks on: the same answer as the short code gives.
template<std::size_t I>
void* on_access(void* resource) {
    static Entry& entry = entries[I];
    const bool ours = entry.resource.load(std::memory_order_acquire) == resource;
    void* place = ours ? entry.place.load(std::memory_order_relaxed) : slow(resource, &entry);
    return verified(I, ours, place, [&] { return native[I](resource); });
}

const void* on_from_index(int index) {
    const Goods all = goods();
    const bool ours = all.usable() && index >= 0 && index < all.count();
    const void* result = ours ? all[index] : native_from_index(index);
    if (count) [[unlikely]] return verified(kCount, ours, result, [&] { return native_from_index(index); });
    return result;
}

bool on_is_index(int index) {
    const Goods all = goods();
    const bool ours = all.usable();
    const bool result = ours ? index >= 0 && index < all.count() : native_is_index(index);
    if (count) [[unlikely]] return verified(kCount + 1, ours, result, [&] { return native_is_index(index); });
    return result;
}

template<std::size_t... I>
void collect_databases(std::vector<Symbol>& symbols, std::vector<Hook>& hooks, std::index_sequence<I...>) {
    (symbols.push_back({kNames[I], &targets[I]}), ...);
    (hooks.push_back({&targets[I], reinterpret_cast<void*>(on_access<I>), reinterpret_cast<void**>(&native[I])}), ...);
}

template<class Call>
double nanoseconds(Call call) {
    constexpr int kRounds = 2'000'000;
    const auto begin = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (int i = 0; i < kRounds; ++i) {
        const void* result = call(i % 32);
        asm volatile("" : : "r"(result));
    }
    return static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin) / kRounds;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    count = counting() && !Split::on();
    want_goods(symbols);
    symbols.push_back({"__ZN16NPdxTransactions17CTransactionScopeC1ERK14CPdxStringView", &open_at});
    symbols.push_back({"__ZN16NPdxTransactions17CTransactionScopeD2Ev", &close_at});
    symbols.push_back({"__ZN16NPdxTransactions29DestroyGlobalTransactionScopeEv", &end_at});
    hooks.push_back({&end_at, reinterpret_cast<void*>(on_end), reinterpret_cast<void**>(&native_end)});
    hooks.push_back({&open_at, reinterpret_cast<void*>(on_open), reinterpret_cast<void**>(&native_open)});
    hooks.push_back({&close_at, reinterpret_cast<void*>(on_close), reinterpret_cast<void**>(&native_close)});
    symbols.push_back({"__ZN10CGoodsPool14GoodsFromIndexEi", reinterpret_cast<void**>(&from_index_target)});
    symbols.push_back({"__ZN10CGoodsPool17IsValidGoodsIndexEi", reinterpret_cast<void**>(&is_index_target)});
    hooks.push_back({&from_index_target, reinterpret_cast<void*>(on_from_index), reinterpret_cast<void**>(&native_from_index)});
    hooks.push_back({&is_index_target, reinterpret_cast<void*>(on_is_index), reinterpret_cast<void**>(&native_is_index)});
    if (count) return collect_databases(symbols, hooks, std::make_index_sequence<kCount>{});
    std::size_t shorter = 0;
    const auto* const intact = at<const std::uint32_t*>(kIntact);
    for (std::size_t i = 0; i < kAll; ++i) {
        const auto* const code = at<const std::uint32_t*>(kText + kAccessors[i]);
        if (code == intact || !same_code(code, intact, kWords)) continue;
        const auto words = short_accessor(&entries[i], reinterpret_cast<const void*>(slow));
        overwrite(code, words.data(), words.size());
        ++shorter;
    }
    log("db_access shortened: %zu of %zu", shorter, kAll);
}

void report() {
    if (count) {
        std::uint64_t calls = 0, fallback = 0;
        for (const auto& c : counters) calls += c.calls.load(), fallback += c.fallback.load();
        log("db_access calls=%llu goods=%llu by_index=%llu is_index=%llu fallback=%llu levels opened=%llu open=%d checked=%llu mismatched=%llu", calls, counters[0].calls.load(),
            counters[kCount].calls.load(), counters[kCount + 1].calls.load(), fallback, scopes.load(), open_levels.load(), checked.load(), mismatched.load());
    }
    static bool timed = false;  // a single call is too short to be timed in the game
    void* resource = at<void*>(kGoods);
    if (!Split::on() || timed || multiplayer() || !existing(resource, level())) return;
    timed = true;
    log("db_access per call: database %.2f -> %.2f ns, goods by index %.2f -> %.2f ns",
        nanoseconds([&](int) { return at<Access>(kIntact)(resource); }), nanoseconds([&](int) { return at<Access>(kGoodsAccessor)(resource); }),
        nanoseconds([](int i) { return native_from_index(i); }), nanoseconds([](int i) { return on_from_index(i); }));
}

} // namespace v3mac::db_access
