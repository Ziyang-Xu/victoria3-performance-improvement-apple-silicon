#include "day_lists.hpp"
#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>

// Monthly work on pops is spread over 30 days by the number of the pop: 30 lists in the order of these
// numbers, each with a thirtieth of all pops. When a pop appears or is gone, the game moves half a list
// in memory. But only the list of the day is read, by few tasks and from beginning to end. So changes are
// noted, and made all at once before a list is read.
namespace v3mac::day_lists {
namespace {

constexpr std::uint32_t kDays = 30;
constexpr std::size_t kLists = 0x1c8;  // in CPopManager; there are 30 of them

struct Array {  // CPdxArray<CPop*, int>
    const void** data;
    std::int32_t capacity, count;
    void* allocator;
};
static_assert(sizeof(Array) == 0x18);
using InsertAt = void* (*)(Array* list, int index, const void* const* pop);
InsertAt insert_at;

struct Known : Day {
    bool valid = false;
    const void* const* data = nullptr;  // the list when it was last seen
    std::int32_t count = 0;
    std::vector<const void*> shadow;  // when checking, the game's list changes at once, and ours is this one
};
std::mutex guard;
const std::uint8_t* owner = nullptr;
Known days[kDays];
bool checks = false;
std::atomic<std::uint64_t> noted, flushes, checked, mismatched;
Split split;

Array& list_of(const void* manager, std::uint32_t day) {
    return reinterpret_cast<Array*>(static_cast<std::uint8_t*>(const_cast<void*>(manager)) + kLists)[day];
}

void forget() {
    for (auto& day : days) day.valid = false, day.changes.clear();
}

bool learn(Known& known, const Array& list) {
    known.changes.clear();
    known.ids.resize(static_cast<std::size_t>(list.count));
    for (std::int32_t i = 0; i < list.count; ++i) {
        if (i + 16 < list.count) __builtin_prefetch(list.data[i + 16]);
        known.ids[static_cast<std::size_t>(i)] = pops::id(list.data[i]);
    }
    known.data = list.data, known.count = list.count;
    if (checks) known.shadow.assign(list.data, list.data + list.count);
    return known.valid = std::is_sorted(known.ids.begin(), known.ids.end());
}

// With the lock held.
void flush(const void* manager, std::uint32_t day) {
    auto& known = days[day];
    if (known.changes.empty() || owner != manager) return;
    auto& list = list_of(manager, day);
    static std::vector<const void*> merged;
    if (counting()) flushes.fetch_add(1, std::memory_order_relaxed);
    if (checks) {
        merge(known, known.shadow.data(), merged);
        known.shadow.swap(merged);
        checked.fetch_add(1, std::memory_order_relaxed);
        if ((known.shadow.size() != static_cast<std::size_t>(list.count) || !std::equal(known.shadow.begin(), known.shadow.end(), list.data)) &&
            mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("day_lists MISMATCH day %u: %d pops, ours %zu", day, list.count, known.shadow.size());
        return;
    }
    merge(known, list.data, merged);
    while (static_cast<std::size_t>(list.count) < merged.size()) insert_at(&list, list.count, merged.data());  // for the space
    list.count = static_cast<std::int32_t>(merged.size());
    if (!merged.empty()) std::memcpy(list.data, merged.data(), merged.size() * sizeof(merged[0]));
    known.data = list.data, known.count = list.count;
}

// What the game does, to compare the time.
void natively(Array& list, std::uint32_t id, const void* pop) {
    const auto at = std::lower_bound(list.data, list.data + list.count, id, [](const void* p, std::uint32_t i) { return pops::id(p) < i; });
    if (pop) insert_at(&list, static_cast<int>(at - list.data), &pop);
    else if (at != list.data + list.count) std::memmove(at, at + 1, static_cast<std::size_t>(list.data + --list.count - at) * sizeof(*at));
}

bool note(const void* manager, const void* pop, bool here) {
    const auto id = pops::id(pop);
    const auto day = id % kDays;
    auto& list = list_of(manager, day);
    const std::lock_guard lock(guard);
    auto& known = days[day];
    if (owner != manager) forget(), owner = static_cast<const std::uint8_t*>(manager);
    if (id == 0xffffffff || multiplayer()) {
        flush(manager, day);
        known.valid = false;
        return false;
    }
    if (Split::on() && day % 2) {
        split.one(false, 1, [&] { natively(list, id, here ? pop : nullptr); });
        return true;
    }
    const auto ours = [&] {
        if (!known.valid || (!checks && (known.data != list.data || known.count != list.count))) [[unlikely]]
            if (!learn(known, list)) return false;
        known.changes.push_back({id, here ? pop : nullptr});
        return true;
    };
    if (counting()) noted.fetch_add(1, std::memory_order_relaxed);
    if (!Split::on()) return ours() && !checks;
    bool done;
    split.one(true, 1, [&] { done = ours(); });
    return done;
}

// CJominiHistoricalDate counts hours.
void before_reading(const void* manager, std::int32_t date) {
    if (!manager) return;
    const auto day = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(date) + 0xfd63aa40u) / 24) % kDays;
    const std::lock_guard lock(guard);
    if (Split::on() && !days[day].changes.empty()) split.one(true, 0, [&] { flush(manager, day); });
    else flush(manager, day);
}

using State = const void* (*)();
using Manager = const void* (*)(const void* state);
State state_now;
Manager manager_of;
std::int32_t date_of(const void* state) { return read<std::int32_t>(state, 8); }

void *growth_at, *acceptance_at, *satisfaction_at, *yearly_at, *monthly_at, *merge_at, *write_at, *recalculate_at, *clear_at, *destroy_at;
void (*native_growth)(void*);
void (*native_acceptance)(void*, bool);
void (*native_satisfaction)(void*, bool);
void (*native_yearly)(const void*, const std::int32_t*, void*);
const void* (*native_monthly)(const void*, const std::int32_t*);
void (*native_merge)(void*, void*);
void (*native_write)(void*, void*);
void (*native_recalculate)(void*);
void (*native_clear)(void*);
void* (*native_destroy)(void*);

void on_growth(void* data) {
    const void* state = state_now();
    before_reading(manager_of(state), date_of(state));
    native_growth(data);
}
void on_acceptance(void* manager, bool all) {
    before_reading(manager, date_of(state_now()));
    native_acceptance(manager, all);
}
void on_satisfaction(void* manager, bool all) {
    before_reading(manager, date_of(state_now()));
    native_satisfaction(manager, all);
}
void on_yearly(const void* manager, const std::int32_t* date, void* pops) {
    before_reading(manager, *date);
    native_yearly(manager, date, pops);
}
const void* on_monthly(const void* manager, const std::int32_t* date) {
    before_reading(manager, *date);
    return native_monthly(manager, date);
}
void on_merge(void* task, void* context) {
    const void* state = read<const void*>(context, 8);
    before_reading(manager_of(state), date_of(state));
    native_merge(task, context);
}
void on_write(void* manager, void* writer) {
    {
        const std::lock_guard lock(guard);
        for (std::uint32_t day = 0; day < kDays; ++day) flush(manager, day);
    }
    native_write(manager, writer);
}
void start_anew(const void* manager) {
    const std::lock_guard lock(guard);
    if (owner == manager) forget(), owner = nullptr;
}
void on_recalculate(void* manager) {
    start_anew(manager);
    native_recalculate(manager);
}
void on_clear(void* manager) {
    start_anew(manager);
    native_clear(manager);
}
void* on_destroy(void* manager) {
    start_anew(manager);
    return native_destroy(manager);
}

} // namespace
} // namespace v3mac::day_lists

extern "C" {
void* v3mac_day_exits[4];  // the native code of CreatePop and what comes after; the same for AddDeadObject

__attribute__((used)) int v3mac_day_join(const void* manager, const void* pop) { return v3mac::day_lists::note(manager, pop, true); }
__attribute__((used)) int v3mac_day_leave(const void* manager, const void* pop) { return v3mac::day_lists::note(manager, pop, false); }

// CreatePop, at 100a43f34: x22 is the manager, x21 the pop, w8 its id. Everything after loads anew.
__attribute__((naked)) void v3mac_day_join_point() {
    __asm__("mov x0, x22\n"
            "mov x1, x21\n"
            "bl _v3mac_day_join\n"
            "ldr w8, [x21, #8]\n"
            "adrp x17, _v3mac_day_exits@PAGE\n"
            "add x17, x17, _v3mac_day_exits@PAGEOFF\n"
            "ldr x17, [x17, w0, uxtw #3]\n"
            "br x17\n");
}
// AddDeadObject, at 100a4464c: x20 is the manager, x19 the pop.
__attribute__((naked)) void v3mac_day_leave_point() {
    __asm__("mov x0, x20\n"
            "mov x1, x19\n"
            "bl _v3mac_day_leave\n"
            "adrp x17, _v3mac_day_exits@PAGE\n"
            "add x17, x17, _v3mac_day_exits@PAGEOFF\n"
            "add x17, x17, #16\n"
            "ldr x17, [x17, w0, uxtw #3]\n"
            "br x17\n");
}
}

namespace v3mac::day_lists {

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    checks = std::getenv("V3PERF_SHADOW") != nullptr;
    static void *join = at(0x100a43f34), *leave = at(0x100a4464c);
    v3mac_day_exits[1] = at(0x100a43fa8);
    v3mac_day_exits[3] = at(0x100a44744);
    hooks.push_back({&join, reinterpret_cast<void*>(v3mac_day_join_point), &v3mac_day_exits[0]});
    hooks.push_back({&leave, reinterpret_cast<void*>(v3mac_day_leave_point), &v3mac_day_exits[2]});
    symbols.push_back({"__ZN9CPdxArrayIP4CPopiE15InsertAtEmplaceIJRKS1_EEERS1_iDpOT_", reinterpret_cast<void**>(&insert_at)});
    symbols.push_back({"__Z24LogicGetCurrentGameStatev", reinterpret_cast<void**>(&state_now)});
    symbols.push_back({"__ZNK10CGameState13GetPopManagerEv", reinterpret_cast<void**>(&manager_of)});
    // All that read the lists.
    const auto hook = [&](const char* name, void*& target, auto replacement, auto& native) {
        symbols.push_back({name, &target});
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN10NPopGrowth18SPopUpdateMetaData10InitializeEv", growth_at, on_growth, native_growth);
    hook("__ZN11CPopManager19UpdatePopAcceptanceEb", acceptance_at, on_acceptance, native_acceptance);
    hook("__ZN11CPopManager21UpdateJobSatisfactionEb", satisfaction_at, on_satisfaction, native_satisfaction);
    hook("__ZNK11CPopManager37CollectPopsForDailyUpdateOnceEachYearERK21CJominiHistoricalDateR9CPdxArrayIP4CPopiE", yearly_at, on_yearly, native_yearly);
    hook("__ZNK11CPopManager37AccessPopsForDailyUpdateOnceEachMonthERK21CJominiHistoricalDate", monthly_at, on_monthly, native_monthly);
    hook("__ZN19CSimplifiedTickTaskIN12_GLOBAL__N_124CTickTask_MergeSmallPopsE17SModifyPopContextL26ESimplifiedTickTaskLocking1EE7PrepareER31CJominiTickTaskExecutionContext", merge_at, on_merge, native_merge);
    hook("__ZN11CPopManager18WriteCachedMembersER7CWriter", write_at, on_write, native_write);
    // All that empty or refill them.
    hook("__ZN11CPopManager21RecalculateCachedDataEv", recalculate_at, on_recalculate, native_recalculate);
    hook("__ZN11CPopManager15ClearCachedDataEv", clear_at, on_clear, native_clear);
    hook("__ZN11CPopManagerD2Ev", destroy_at, on_destroy, native_destroy);
}

void report() {
    log("day_lists noted=%llu flushes=%llu checked=%llu mismatched=%llu", noted.load(), flushes.load(), checked.load(), mismatched.load());
    split.report("day_lists");
}

} // namespace v3mac::day_lists
