#include "features.hpp"
#include "pop_set.hpp"
#include "pops.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace v3mac::pop_set {
namespace {

using Remove = void (*)(std::uint8_t* self, const void* pop);
using Add = std::uint64_t (*)(std::uint8_t* self, const void* pop);
using Access = void* (*)(const std::uint32_t* ref);
using IncreaseCounter = void (*)(void* counters, std::uint32_t index);
Access access_group;
IncreaseCounter increase_counter;

struct Layout { std::size_t buckets, used, mask, max_distance, ids, count; };
constexpr Layout kMovement{0xf8, 0x100, 0x104, 0x108, 0x158, 0x164};
constexpr Layout kGroup{0x30, 0x38, 0x3c, 0x40, 0x1b0, 0x1bc};

Places places;
std::uint64_t shadow = 0;  // compare every Nth removal with the native result; 0 = never
thread_local std::uint64_t turn = 0;

struct Kind {
    const char* name;
    Layout at;
    Remove target, native;
    std::atomic<std::uint64_t> calls, scanned, checked, mismatched;
    Split split;
};
Kind movement{"movement", kMovement, {}, {}, {}, {}, {}, {}, {}}, group{"group", kGroup, {}, {}, {}, {}, {}, {}, {}};

Set view(const Kind& kind, std::uint8_t* self) {
    return {read<Bucket*>(self, kind.at.buckets), *reinterpret_cast<std::int32_t*>(self + kind.at.used),
            read<std::int32_t>(self, kind.at.mask), read<std::uint32_t*>(self, kind.at.ids),
            *reinterpret_cast<std::int32_t*>(self + kind.at.count)};
}

// Removes from a copy, lets the native code change the real set, and compares every byte of both.
void check(Kind& kind, std::uint8_t* self, const void* pop) {
    const Set real = view(kind, self);
    const std::size_t slots = static_cast<std::size_t>(real.mask) + self[kind.at.max_distance] + 2;
    std::vector<Bucket> buckets(real.buckets, real.buckets + slots);
    std::vector<std::uint32_t> ids(real.ids, real.ids + real.count);
    std::int32_t used = real.used, count = real.count;
    remove({buckets.data(), used, real.mask, ids.data(), count}, read<std::uint32_t>(pop, 8), places, self);
    kind.native(self, pop);
    const Set after = view(kind, self);
    const bool same = after.buckets == real.buckets && after.ids == real.ids && used == after.used && count == after.count &&
                      !std::memcmp(buckets.data(), after.buckets, slots * sizeof(Bucket)) &&
                      (ids.empty() || !std::memcmp(ids.data(), after.ids, ids.size() * sizeof(ids[0])));
    kind.checked.fetch_add(1, std::memory_order_relaxed);
    if (!same && kind.mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("pop_set MISMATCH %s used %d/%d count %d/%d", kind.name, after.used, used, after.count, count);
}

template<class After>
void replace(Kind& kind, std::uint8_t* self, const void* pop, After after) {
    if (multiplayer()) return kind.native(self, pop);
    const auto ours = [&] {
        if (remove(view(kind, self), read<std::uint32_t>(pop, 8), places, self)) after();
    };
    if (!counting()) return ours();
    const auto length = static_cast<std::uint64_t>(view(kind, self).count);
    kind.calls.fetch_add(1, std::memory_order_relaxed);
    kind.scanned.fetch_add(length, std::memory_order_relaxed);
    if (shadow && ++turn % shadow == 0) return check(kind, self, pop);
    if (Split::on()) return kind.split.run(length, [&] { kind.native(self, pop); }, ours);
    ours();
}

void remove_supporter(std::uint8_t* self, const void* pop) {
    replace(movement, self, pop, [] {});
}

void remove_member(std::uint8_t* self, const void* pop) {
    replace(group, self, pop, [&] {
        const auto ref = read<std::uint32_t>(self, 8);
        void* owner = access_group(&ref);
        using IsValid = bool (*)(const void*);
        if (read<IsValid>(read<const void*>(owner, 0), 0x10)(owner))
            increase_counter(static_cast<std::uint8_t*>(owner) + 0x2d8, 0);
    });
}

std::atomic<std::uint64_t> members, added;  // of those to be added: already in, new

// A new pop goes to the end of the array.
Add add_supporter, add_member;
void note(const Kind& kind, std::uint8_t* self, const void* pop) {
    const Set set = view(kind, self);
    const auto id = read<std::uint32_t>(pop, 8);
    if (set.count > 0 && set.ids[set.count - 1] == id) places.put(self, id, set.count - 1);
}
// Before it looks whether the pop is a member already, as most are, the game looks twice whether the pop
// is about to die. Neither changes anything for a member.
void enter(Kind& kind, Add native, std::uint8_t* self, const void* pop) {
    if (!multiplayer() && find(view(kind, self), read<std::uint32_t>(pop, 8))) {
        if (!counting()) return;
        members.fetch_add(1, std::memory_order_relaxed);
        if (!shadow) return;
        const auto before = view(kind, self).count;
        native(self, pop);
        if (view(kind, self).count != before && kind.mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("pop_set MISMATCH %s: a member was added", kind.name);
        return;
    }
    native(self, pop);
    note(kind, self, pop);
    if (counting()) added.fetch_add(1, std::memory_order_relaxed);
}
void on_add_supporter(std::uint8_t* self, const void* pop) { enter(movement, add_supporter, self, pop); }
void on_add_member(std::uint8_t* self, const void* pop) { enter(group, add_member, self, pop); }

// A pop that dies or changes hands leaves all political movements and interest groups. The game tries to
// take it out of each one in the country, though it is in a few at most. For movements the pop knows
// which: it keeps a table of them. For groups it does not: now and then a pop none of whose people
// support a group any longer is still a member. So all of those are asked, with their tables fetched ahead.
struct SupportEntry {
    std::int32_t unused;
    std::uint8_t distance;  // 0: empty
    std::uint32_t movement;
    std::int64_t people;
};
static_assert(sizeof(SupportEntry) == 0x18 && offsetof(SupportEntry, movement) == 8);
struct SupportTable {
    SupportEntry* entries;
    std::int32_t used, mask;
};
using Clear = void (*)(void* pop);
using Lookup = const void* (*)(const void* ref);
using Groups = const void* (*)(const void* country);
void *clear_at, *clear_all_at, *groups_at, *access_movement_at, *lookup_state_at, *lookup_country_at;
Clear native_clear, native_clear_all;
std::atomic<std::uint64_t> clears, clears_checked, clears_mismatched;
Split split_clear, split_clear_all;

const void* country_of(const void* pop) {
    const auto* const state = reinterpret_cast<Lookup>(lookup_state_at)(static_cast<const std::uint8_t*>(pop) + 0x40);
    const auto country = read<std::uint32_t>(state, 0xe68);
    return reinterpret_cast<Lookup>(lookup_country_at)(&country);
}

bool clear(void* pop, bool check) {
    const auto id = pops::id(pop);
    const auto columns = pops::Columns::current();
    if (id == 0xffffffff || !columns.has(id)) return false;
    auto& table = *reinterpret_cast<SupportTable*>(const_cast<std::uint8_t*>(columns.cell(0x90, 0x20, id)));
    if (!table.used && !check) return true;
    std::uint32_t joined[32];
    std::int32_t count = 0;
    if (table.used > 32) return false;
    for (const auto* entry = table.entries; count < table.used; ++entry)
        if (entry->distance) joined[count++] = entry->movement;
    const auto* const country = country_of(pop);
    const auto* const movements = read<const std::uint32_t*>(country, 0x3f8);
    for (std::int32_t i = 0; i < read<std::int32_t>(country, 0x404); ++i) {
        const auto ref = movements[i];
        const bool in = std::find(joined, joined + count, ref) != joined + count;
        if (!in && !check) continue;
        auto* const self = static_cast<std::uint8_t*>(const_cast<void*>(reinterpret_cast<Lookup>(access_movement_at)(&ref)));
        if (in) remove_supporter(self, pop);
        else if (find(view(movement, self), id) && clears_mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("pop_set MISMATCH: pop %u is in movement %u unknown to it", id, ref);
    }
    for (auto* entry = table.entries; table.used > 0; ++entry)
        if (entry->distance) entry->distance = 0, --table.used;
    return true;
}

bool leave_groups(const void* pop) {
    const auto id = pops::id(pop);
    const auto columns = pops::Columns::current();
    if (id == 0xffffffff || !columns.has(id)) return false;
    const auto* const list = reinterpret_cast<Groups>(groups_at)(country_of(pop));
    auto* const* const groups = read<std::uint8_t* const*>(list, 0);
    const auto count = read<std::int32_t>(list, 0xc);
    const auto home = hash(id);
    for (std::int32_t i = 0; i < count; ++i) {
        const Set set = view(group, groups[i]);
        __builtin_prefetch(set.buckets + static_cast<std::int32_t>(home & static_cast<std::uint32_t>(set.mask)));
    }
    for (std::int32_t i = 0; i < count; ++i) remove_member(groups[i], pop);
    if (const auto kinds = read<std::int32_t>(columns.cell(0x78, 0x68, id), 0xc); kinds > 0)
        std::memset(const_cast<std::int64_t*>(columns.supporters(id)), 0, static_cast<std::size_t>(kinds) * sizeof(std::int64_t));
    return true;
}

void on_clear_all(void* pop) {
    if (multiplayer()) return native_clear_all(pop);
    const auto ours = [&] { if (leave_groups(pop)) reinterpret_cast<Clear>(clear_at)(pop); else native_clear_all(pop); };
    if (Split::on()) return split_clear_all.run(1, [&] { native_clear_all(pop); }, ours);
    ours();
}

void on_clear(void* pop) {
    if (multiplayer()) return native_clear(pop);
    if (Split::on()) return split_clear.run(1, [&] { native_clear(pop); }, [&] { if (!clear(pop, false)) native_clear(pop); });
    const bool check = shadow && ++turn % shadow == 0;
    if (counting()) clears.fetch_add(1, std::memory_order_relaxed), clears_checked.fetch_add(check, std::memory_order_relaxed);
    if (!clear(pop, check)) native_clear(pop);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    symbols.push_back({"__ZNK7TPdxRefI14CInterestGroupE6AccessEv", reinterpret_cast<void**>(&access_group)});
    symbols.push_back({"__ZN17NGamestateCounter15IncreaseCounterER9CPdxArrayI10CPdxAtomicIjEiEj",
                       reinterpret_cast<void**>(&increase_counter)});
    symbols.push_back({"__ZN18CPoliticalMovement22TryRemoveSupportingPopEPK4CPop", reinterpret_cast<void**>(&movement.target)});
    symbols.push_back({"__ZN14CInterestGroup18TryRemoveMemberPopEPK4CPop", reinterpret_cast<void**>(&group.target)});
    static void *add_supporter_at, *add_member_at;
    symbols.push_back({"__ZN18CPoliticalMovement19TryAddSupportingPopEPK4CPop", &add_supporter_at});
    symbols.push_back({"__ZN14CInterestGroup15TryAddMemberPopEPK4CPop", &add_member_at});
    hooks.push_back({&add_supporter_at, reinterpret_cast<void*>(on_add_supporter), reinterpret_cast<void**>(&add_supporter)});
    hooks.push_back({&add_member_at, reinterpret_cast<void*>(on_add_member), reinterpret_cast<void**>(&add_member)});
    symbols.push_back({"__ZN4CPop20ClearAllMovementDataEv", &clear_at});
    symbols.push_back({"__ZNK7TPdxRefI18CPoliticalMovementE6AccessEv", &access_movement_at});
    symbols.push_back({"__ZNK7TPdxRefI6CStateE6LookupEv", &lookup_state_at});
    symbols.push_back({"__ZNK7TPdxRefI8CCountryE6LookupEv", &lookup_country_at});
    symbols.push_back({"__ZN4CPop36ClearAllInterestGroupAndMovementDataEv", &clear_all_at});
    symbols.push_back({"__ZNK8CCountry20GetAllInterestGroupsEv", &groups_at});
    hooks.push_back({&clear_all_at, reinterpret_cast<void*>(on_clear_all), reinterpret_cast<void**>(&native_clear_all)});
    hooks.push_back({&clear_at, reinterpret_cast<void*>(on_clear), reinterpret_cast<void**>(&native_clear)});
    hooks.push_back({&movement.target, reinterpret_cast<void*>(remove_supporter), reinterpret_cast<void**>(&movement.native)});
    hooks.push_back({&group.target, reinterpret_cast<void*>(remove_member), reinterpret_cast<void**>(&group.native)});
}

void report() {
    for (const Kind* k : {&movement, &group}) {
        log("pop_set %-8s calls=%llu scanned=%llu checked=%llu mismatched=%llu", k->name, k->calls.load(),
            k->scanned.load(), k->checked.load(), k->mismatched.load());
        k->split.report(k->name);
    }
    log("pop_set added=%llu members already=%llu", added.load(), members.load());
    log("pop_set clears=%llu checked=%llu mismatched=%llu", clears.load(), clears_checked.load(), clears_mismatched.load());
    split_clear.report("clear movements");
    split_clear_all.report("clear all");
}

} // namespace v3mac::pop_set
