#include "db_access.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <time.h>
#include <utility>

// Every look at a game database asks for the thread's current transaction level three times and for
// the previous one once, each through one or two thread-local variables. The databases of a running
// game exist already, so asking once is enough. The address returned is the same.
namespace v3mac::db_access {
namespace {

using Access = void* (*)(void* resource);
using FromIndex = const void* (*)(int index);
using IsIndex = bool (*)(int index);

#define V3_DATABASE(name) \
    "__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI" name "NS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_"
// Those that showed up in profiles, most expensive first. All 195 copies in the game are the same code.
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

void* targets[kCount];
Access native[kCount];
FromIndex from_index_target, native_from_index;
IsIndex is_index_target, native_is_index;
const std::int32_t* (*current_level)();  // address of a thread-local variable of the game

std::uint64_t shadow = 0;  // compare every Nth call with the native result; 0 = never
bool count = false;
std::atomic<std::uint64_t> checked, mismatched;
struct alignas(128) Counter { std::atomic<std::uint64_t> calls, fallback; } counters[kCount + 2];
thread_local std::uint64_t turn;

std::int32_t level() {
    thread_local const std::int32_t* address = nullptr;
    if (!address) [[unlikely]] address = current_level();
    return *address;
}

} // namespace

const void* database(void* resource) {
    void* place = multiplayer() ? nullptr : existing(resource, level());
    return place ? read<const void*>(place, 0) : nullptr;
}

Goods goods() { return {database(at<void*>(0x106c6cf10))}; }

void want_goods(std::vector<Symbol>& symbols) {
    symbols.push_back({"__ZN16NPdxTransactions34AccessCurrentTransactionScopeIndexEv", reinterpret_cast<void**>(&current_level)});
}

namespace {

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

template<std::size_t I>
void* on_access(void* resource) {
    void* place = multiplayer() ? nullptr : existing(resource, level());
    if (count) [[unlikely]] return verified(I, place, place ? place : native[I](resource), [&] { return native[I](resource); });
    return place ? place : native[I](resource);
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
    symbols.push_back({"__ZN10CGoodsPool14GoodsFromIndexEi", reinterpret_cast<void**>(&from_index_target)});
    symbols.push_back({"__ZN10CGoodsPool17IsValidGoodsIndexEi", reinterpret_cast<void**>(&is_index_target)});
    hooks.push_back({&from_index_target, reinterpret_cast<void*>(on_from_index), reinterpret_cast<void**>(&native_from_index)});
    hooks.push_back({&is_index_target, reinterpret_cast<void*>(on_is_index), reinterpret_cast<void**>(&native_is_index)});
    collect_databases(symbols, hooks, std::make_index_sequence<kCount>{});
}

void report() {
    if (count) {
        std::uint64_t calls = 0, fallback = 0;
        for (const auto& c : counters) calls += c.calls.load(), fallback += c.fallback.load();
        log("db_access calls=%llu goods=%llu by_index=%llu is_index=%llu fallback=%llu checked=%llu mismatched=%llu", calls, counters[0].calls.load(),
            counters[kCount].calls.load(), counters[kCount + 1].calls.load(), fallback, checked.load(), mismatched.load());
    }
    static bool timed = false;  // a single call is too short to be timed in the game
    void* resource = at<void*>(0x106c6cf10);
    if (!Split::on() || timed || multiplayer() || !existing(resource, level())) return;
    timed = true;
    log("db_access per call: database %.2f -> %.2f ns, goods by index %.2f -> %.2f ns",
        nanoseconds([&](int) { return native[0](resource); }), nanoseconds([&](int) { return on_access<0>(resource); }),
        nanoseconds([](int i) { return native_from_index(i); }), nanoseconds([](int i) { return on_from_index(i); }));
}

} // namespace v3mac::db_access
