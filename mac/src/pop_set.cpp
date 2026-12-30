#include "features.hpp"
#include "pop_set.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>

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

// A new pop goes to the end of the array.
Add add_supporter, add_member;
void note(const Kind& kind, std::uint8_t* self, const void* pop) {
    const Set set = view(kind, self);
    const auto id = read<std::uint32_t>(pop, 8);
    if (set.count > 0 && set.ids[set.count - 1] == id) places.put(self, id, set.count - 1);
}
std::uint64_t on_add_supporter(std::uint8_t* self, const void* pop) {
    const auto result = add_supporter(self, pop);
    note(movement, self, pop);
    return result;
}
std::uint64_t on_add_member(std::uint8_t* self, const void* pop) {
    const auto result = add_member(self, pop);
    note(group, self, pop);
    return result;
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
    hooks.push_back({&movement.target, reinterpret_cast<void*>(remove_supporter), reinterpret_cast<void**>(&movement.native)});
    hooks.push_back({&group.target, reinterpret_cast<void*>(remove_member), reinterpret_cast<void**>(&group.native)});
}

void report() {
    for (const Kind* k : {&movement, &group}) {
        log("pop_set %-8s calls=%llu scanned=%llu checked=%llu mismatched=%llu", k->name, k->calls.load(),
            k->scanned.load(), k->checked.load(), k->mismatched.load());
        k->split.report(k->name);
    }
}

} // namespace v3mac::pop_set
