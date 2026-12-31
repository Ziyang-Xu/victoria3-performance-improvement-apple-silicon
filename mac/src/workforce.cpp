#include "db_access.hpp"
#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

// Whenever a pop grows, shrinks, comes or goes, its building counts all of its employees again: 40
// million of them in three weeks of a large game. Here each building keeps its sums and adjusts them
// when one of its pops changes, and the count only copies them.
//
// The sums depend on the list of employees, on their types and on their sizes. The list is changed in
// two places, each time by one pop and right before a count. Sizes and types are written in three
// places. Whenever something does not fit, the building counts again.
namespace v3mac::workforce {
namespace {

struct Data {  // SBuildingEmploymentData, from 0x38 in the building
    std::int64_t all, paid;
    void* unknown;
    const void* const* pops;
    std::int32_t capacity, count;
    void* allocator;
    std::int64_t* sums;  // by type of pop
    std::int32_t sums_capacity, types;
};
static_assert(offsetof(Data, pops) == 0x18 && offsetof(Data, sums) == 0x30 && offsetof(Data, types) == 0x3c);

using Update = void (*)(Data& data, const void* building);
using CanUse = bool (*)(const void* type);
using Role = const void* (*)(const void* type);
using UpdateSize = void (*)(void* pop, const pops::Columns::Size& size, std::int64_t change);
using SetTotal = void (*)(void* pop, std::int64_t size);
using InitType = void (*)(void* pop, const void* type);
using Remove = bool (*)(void* building, const void* pop);
void *update_at, *can_use_at, *role_at, *update_size_at, *set_total_at, *init_type_at, *remove_at;
Update native;
UpdateSize native_update_size;
SetTotal native_set_total;
InitType native_init_type;
Remove native_remove;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, known, pops_counted, checked, mismatched;
Split split;

constexpr std::uint32_t kBuildings = 1 << 18, kTypes = 24;
struct Sums {
    const void* building;  // its address, too, tells games apart
    std::uint32_t id;
    std::int32_t count;    // of pops
    std::atomic<bool> right;
    std::atomic<std::int64_t> by_type[kTypes];
} all_sums[kBuildings];  // by the number of the building; most of it is never touched

Sums* sums_of(std::uint32_t building) { return (building & 0xffffff) < kBuildings ? &all_sums[building & 0xffffff] : nullptr; }
Sums* workplace(const void* pop) {
    auto* const sums = sums_of(read<std::uint32_t>(pop, 0x44));
    return sums && sums->right.load(std::memory_order_acquire) ? sums : nullptr;
}
std::uint32_t type_of(const void* pop) { return read<std::uint32_t>(read<const void*>(pop, 0x10), 8); }

// Takes a pop in or out. False: it is not where it should be.
bool move(Sums& sums, const void* pop, std::int64_t sign) {
    if (!pops::valid(pop)) return true;  // counts as nobody
    const auto columns = pops::Columns::current();
    const auto type = type_of(pop);
    if (type >= kTypes || !columns.has(pops::id(pop))) return false;
    sums.by_type[type].fetch_add(sign * columns.size(pops::id(pop)).workers, std::memory_order_relaxed);
    return true;
}

void on_update_size(void* pop, const pops::Columns::Size& size, std::int64_t change) {
    auto* const sums = workplace(pop);
    const auto columns = pops::Columns::current();
    const auto id = pops::id(pop);
    if (!sums || id == 0xffffffff || !columns.has(id)) return native_update_size(pop, size, change);
    const auto before = columns.size(id);
    native_update_size(pop, size, change);
    const auto after = columns.size(id);
    const auto type = type_of(pop);
    if (type >= kTypes || before.workers + before.dependents <= 0) return sums->right.store(false, std::memory_order_release);  // the empty are not on the list
    if (after.workers != before.workers) sums->by_type[type].fetch_add(after.workers - before.workers, std::memory_order_relaxed);
}
// The rare ones. The first tells the building itself, before it returns.
void forget(const void* pop) { if (auto* const sums = workplace(pop)) sums->right.store(false, std::memory_order_release); }
void on_set_total(void* pop, std::int64_t size) { forget(pop), native_set_total(pop, size), forget(pop); }
void on_init_type(void* pop, const void* type) { forget(pop), native_init_type(pop, type), forget(pop); }

thread_local const void* leaving;  // the pop that is being taken off the list
bool on_remove(void* building, const void* pop) {
    leaving = pop;
    const bool result = native_remove(building, pop);
    leaving = nullptr;
    return result;
}

// How many of them are paid also depends on whether the building has slaves among its workforce.
std::int64_t paid(const Data& data, const void* building, const void* types) {
    const auto* type = read<const void*>(building, 0xf0);
    if (!reinterpret_cast<CanUse>(can_use_at)(type)) return data.all;
    const auto role = read<std::int32_t>(reinterpret_cast<Role>(role_at)(type), 8);
    const bool slaves = role >= 0 && role < read<std::int32_t>(building, 0x8c) && read<const std::int64_t*>(building, 0x80)[role] > 0;
    return slaves ? data.all - data.sums[read<std::int32_t>(read<const void*>(types, 0xf78), 8)] : data.all;
}

// True: there was no need to count.
bool ours(Data& data, const void* building) {
    const auto id = read<std::uint32_t>(building, 0x10);
    auto* const sums = sums_of(id);
    static constinit db_access::Database types_database(0x106c54008);  // CPopTypeDatabase
    const auto* const types = types_database.get();
    if (!sums || !types) return native(data, building), false;
    bool right = sums->right.load(std::memory_order_acquire) && sums->building == building && sums->id == id && data.types > 0 && data.types <= static_cast<std::int32_t>(kTypes);
    if (right && data.count != sums->count) {
        if (data.count == sums->count + 1) right = move(*sums, data.pops[sums->count], 1);
        else right = data.count == sums->count - 1 && leaving && move(*sums, leaving, -1);
    }
    sums->count = data.count;
    if (right) {
        data.all = 0;
        for (std::int32_t i = 0; i < data.types; ++i) data.all += data.sums[i] = sums->by_type[i].load(std::memory_order_relaxed);
        data.paid = paid(data, building, types);
        return true;
    }
    native(data, building);
    sums->building = building, sums->id = id;
    for (std::int32_t i = 0; i < static_cast<std::int32_t>(kTypes); ++i) sums->by_type[i].store(i < data.types ? data.sums[i] : 0, std::memory_order_relaxed);
    sums->right.store(true, std::memory_order_release);
    return false;
}

void on_update(Data& data, const void* building) {
    if (Split::on()) {  // by building: the sums have to see every change
        const bool mine = read<std::uint32_t>(building, 0x10) * 0x9e3779b9u >> 31;
        return split.one(mine, static_cast<std::uint64_t>(data.count), [&] { mine ? void(ours(data, building)) : native(data, building); });
    }
    const bool done = ours(data, building);
    if (!counting()) return;
    (done ? known : pops_counted).fetch_add(done ? 1 : static_cast<std::uint64_t>(data.count), std::memory_order_relaxed);
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!done || !shadow || turn % shadow) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    const auto before = data;
    std::int64_t sums[64]{};
    const auto size = std::min<std::size_t>(static_cast<std::size_t>(data.types), 64) * sizeof *sums;
    std::memcpy(sums, data.sums, size);
    native(data, building);
    if ((std::memcmp(&before, &data, sizeof data) || std::memcmp(sums, data.sums, size)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("workforce MISMATCH: %lld %lld of %d pops, native %lld %lld", before.all, before.paid, before.count, data.all, data.paid);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    db_access::want_goods(symbols);
    symbols.push_back({"__ZN23SBuildingEmploymentData22UpdateCurrentEmployeesERK9CBuilding", &update_at});
    symbols.push_back({"__ZNK13CBuildingType12CanUseSlavesEv", &can_use_at});
    symbols.push_back({"__ZNK13CBuildingType13GetSlavesRoleEv", &role_at});
    symbols.push_back({"__ZN4CPop10UpdateSizeERK8SPopSizeIxEx", &update_size_at});
    symbols.push_back({"__ZN4CPop12SetTotalSizeEx", &set_total_at});
    symbols.push_back({"__ZN4CPop8InitTypeEPK8CPopType", &init_type_at});
    symbols.push_back({"__ZN9CBuilding23RemoveEmployeeFromCacheERK4CPop", &remove_at});
    hooks.push_back({&remove_at, reinterpret_cast<void*>(on_remove), reinterpret_cast<void**>(&native_remove)});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native)});
    hooks.push_back({&update_size_at, reinterpret_cast<void*>(on_update_size), reinterpret_cast<void**>(&native_update_size)});
    hooks.push_back({&set_total_at, reinterpret_cast<void*>(on_set_total), reinterpret_cast<void**>(&native_set_total)});
    hooks.push_back({&init_type_at, reinterpret_cast<void*>(on_init_type), reinterpret_cast<void**>(&native_init_type)});
}

void report() {
    log("workforce calls=%llu known=%llu, pops counted=%llu, checked=%llu mismatched=%llu", calls.load(), known.load(), pops_counted.load(), checked.load(), mismatched.load());
    split.report("workforce");
}

} // namespace v3mac::workforce
