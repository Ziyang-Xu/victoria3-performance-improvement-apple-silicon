#include "merge_support.hpp"
#include "features.hpp"
#include "pop_set.hpp"
#include "pops.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include "support_table.hpp"
#include <atomic>
#include <cstdlib>
#include <vector>

// Whenever people change jobs, migrate, are born or die in battle, pops merge, about ten thousand times a
// day late in a game and always one after the other. Most of that time went into the people who support
// interest groups and political movements: for each group and movement the game finds both pops, their
// country and the group again, and waits for the memory of each member table in turn. Here all new
// numbers are worked out first, which also asks for all the tables at once, and written then.
namespace v3mac::merge_support {
namespace {

using support_table::Table;
struct List { char* const* items; std::int32_t capacity, count; };
using Merge = void (*)(I* const* from_groups, void*, Table* from_movements, void*, const void* const* pops, const Size* moved);
using Change = void (*)(char* set, const void* pop);
using Lookup = const char* (*)(const void* ref);
using Groups = const List* (*)(const void* country);
using SetSupporters = void (*)(const void* pop, std::uint32_t movement, I people, I most);
Merge native;
Change add_member, remove_member, add_supporter, remove_supporter;
Lookup lookup_state, lookup_country;
Groups groups_of;
SetSupporters set_supporters;
void* merge_at;
std::uint64_t shadow = 0;  // compare every Nth merge with the native result; 0 = never
std::atomic<std::uint64_t> turn, merges, declined, checked, mismatched;
Split split;

struct Members { std::size_t buckets, mask, ids, count; };
constexpr Members kMovement{0xf8, 0x104, 0x158, 0x164}, kGroup{0x30, 0x3c, 0x1b0, 0x1bc};

pop_set::Bucket* home(const char* set, const Members& at, std::uint32_t hash) {
    return read<pop_set::Bucket*>(set, at.buckets) + static_cast<std::int32_t>(hash & read<std::uint32_t>(set, at.mask));
}

constexpr int kMost = 64;
struct Plan {
    struct Group { char* group; std::int32_t type; bool joins, leaves; I to, from; };
    struct Movement { std::uint32_t ref; char* movement; I part, to, from; };
    int groups = 0, movements = 0;
    I most_to = 0, most_from = 0;
    bool same_country = false;
    std::uint32_t from_hash = 0, to_hash = 0;
    Group group[kMost];
    Movement movement[kMost];
};

// The object behind a reference to a political movement, or nullptr.
char* movement_of(std::uint32_t ref) {
    const auto* const all = *at<const char* const*>(0x106c64af8);
    if (!all || (ref & 0xffffff) >= read<std::uint32_t>(all, 0x2c)) return nullptr;
    const auto* const slot = read<const char*>(all, 0x20) + (ref & 0xffffff) * std::size_t{16};
    return read<std::uint32_t>(slot, 4) == (ref & 0xff000000) ? read<char*>(slot, 8) : nullptr;
}

// False: left to the game.
bool plan(Plan& p, const I* from_groups, const I* to_groups, const Table& from_movements, const Table& to_movements, const void* from, const void* to, Size moved) {
    const auto columns = pops::Columns::current();
    const auto from_id = pops::id(from), to_id = pops::id(to);
    if (from_id == ~0u || to_id == ~0u || !columns.has(from_id) || !columns.has(to_id)) return false;
    if (pops::without_politics(read<const void*>(from, 0x10)) || pops::without_politics(read<const void*>(to, 0x10))) return false;
    if (from_movements.used > kMost) return false;
    const auto size = [&](std::uint32_t id) { const auto s = columns.size(id); return Size{s.workers, s.dependents}; };
    const Size whole = size(from_id);
    if (whole.workers + whole.dependents <= 0) return false;
    const char *const from_state = lookup_state(static_cast<const char*>(from) + 0x40), *const to_state = lookup_state(static_cast<const char*>(to) + 0x40);
    const auto from_ratio = read<I>(from_state, 0xc88);
    if (nobody(moved, from_ratio)) return true;
    p.most_from = participants(whole, from_ratio);
    if (p.most_from < 1) return true;
    const auto going = share(moved, whole);
    p.most_to = part(going, p.most_from) + participants(size(to_id), read<I>(to_state, 0xc88));
    const auto from_country = read<std::uint32_t>(from_state, 0xe68);
    p.same_country = from_country == read<std::uint32_t>(to_state, 0xe68);
    if (!p.same_country) return false;
    const auto& groups = *groups_of(lookup_country(&from_country));
    if (groups.count > kMost) return false;
    p.from_hash = pop_set::hash(from_id), p.to_hash = pop_set::hash(to_id);
    for (std::int32_t i = 0; i < groups.count; ++i) {
        char* const group = groups.items[i];
        if (read<std::uint32_t>(group, 8) == ~0u) return false;
        const auto type = read<std::int32_t>(read<const void*>(group, 0xd8), 8);
        const auto people = from_groups[type], n = part(going, people);
        if (n < 1) continue;
        const auto before = to_groups[type], after = before + n, rest = people - n;
        const bool joins = after >= 1 ? before < 1 : false, leaves = rest < 1;
        if (after < 1) return false;  // a negative number before
        if (joins) __builtin_prefetch(home(group, kGroup, p.to_hash), 1);
        if (leaves) __builtin_prefetch(home(group, kGroup, p.from_hash), 1);
        p.group[p.groups++] = {group, type, joins, leaves, limited(after, p.most_to), limited(rest, p.most_from)};
    }
    support_table::each(from_movements, [&](std::uint32_t ref, I people) {
        const auto n = part(going, people);
        if (n < 1) return;
        int i = p.movements++;  // in the order of their references, like the game
        for (; i > 0 && p.movement[i - 1].ref > ref; --i) p.movement[i] = p.movement[i - 1];
        p.movement[i] = {ref, nullptr, n, 0, limited(people - n, p.most_from)};
    });
    for (int i = 0; i < p.movements; ++i) {
        auto& m = p.movement[i];
        m.movement = movement_of(m.ref);
        if (!m.movement || read<std::uint32_t>(m.movement, 8) == ~0u) return false;
        const auto* const entry = support_table::find(to_movements, m.ref);
        m.to = limited((entry ? entry->people : 0) + m.part, p.most_to);
        __builtin_prefetch(home(m.movement, kMovement, p.to_hash), 1);
        __builtin_prefetch(home(m.movement, kMovement, p.from_hash), 1);
    }
    return true;
}

void fetch_place(const char* set, const Members& at, std::uint32_t hash, std::uint32_t id) {
    const auto* const bucket = home(set, at, hash);
    const auto count = read<std::int32_t>(set, at.count);
    const auto* const ids = read<const std::uint32_t*>(set, at.ids);
    if (const auto place = bucket->place(); bucket->distance && bucket->id == id && place < count) __builtin_prefetch(ids + place, 1), __builtin_prefetch(ids + count - 1);
}

void write(const Plan& p, I* from_groups, I* to_groups, Table& from_movements, Table& to_movements, const void* from, const void* to) {
    const auto from_id = pops::id(from);
    for (int i = 0; i < p.groups; ++i)
        if (p.group[i].leaves) fetch_place(p.group[i].group, kGroup, p.from_hash, from_id);
    for (int i = 0; i < p.movements; ++i)
        if (p.movement[i].from < 1) fetch_place(p.movement[i].movement, kMovement, p.from_hash, from_id);
    for (int i = 0; i < p.groups; ++i) {
        const auto& g = p.group[i];
        to_groups[g.type] = g.to;
        if (g.joins) add_member(g.group, to);
        from_groups[g.type] = g.from;
        if (g.leaves) remove_member(g.group, from);
    }
    for (int i = 0; i < p.movements; ++i) {
        const auto& m = p.movement[i];
        auto* const entry = m.to < 1 ? nullptr : support_table::find(to_movements, m.ref);
        if (entry) entry->people = m.to, add_supporter(m.movement, to);
        else set_supporters(to, m.ref, m.to, p.most_to);
        auto* const old = support_table::find(from_movements, m.ref);
        if (m.from >= 1) old->people = m.from, add_supporter(m.movement, from);
        else support_table::erase(from_movements, old), remove_supporter(m.movement, from);
    }
}

// Did the game write what we planned?
bool equals(const Plan& p, const std::vector<I> (&before)[2], const I* from_groups, const I* to_groups, const Table& from_movements, const Table& to_movements, std::uint32_t from, std::uint32_t to) {
    const auto in = [](const char* set, const Members& at, std::uint32_t id) {
        std::int32_t used = 0, count = 0;
        return pop_set::find({read<pop_set::Bucket*>(set, at.buckets), used, read<std::int32_t>(set, at.mask), nullptr, count}, id) != nullptr;
    };
    const auto people = [](const Table& table, std::uint32_t ref) { const auto* e = support_table::find(table, ref); return e ? e->people : 0; };
    auto from_after = before[0], to_after = before[1];
    for (int i = 0; i < p.groups; ++i) {
        const auto& g = p.group[i];
        from_after[static_cast<std::size_t>(g.type)] = g.from, to_after[static_cast<std::size_t>(g.type)] = g.to;
        if ((g.joins && !in(g.group, kGroup, to)) || (g.leaves && in(g.group, kGroup, from))) return false;
    }
    if (!std::equal(from_after.begin(), from_after.end(), from_groups) || !std::equal(to_after.begin(), to_after.end(), to_groups)) return false;
    for (int i = 0; i < p.movements; ++i) {
        const auto& m = p.movement[i];
        if (people(from_movements, m.ref) != m.from || people(to_movements, m.ref) != m.to) return false;
        if (in(m.movement, kMovement, from) != (m.from >= 1) || in(m.movement, kMovement, to) != (m.to >= 1)) return false;
    }
    return true;
}

// The game never looks at the second and the fourth argument, so its compiler does not pass them.
void on_merge(I* const* from_groups, void*, Table* from_movements, void*, const void* const* pops, const Size* moved) {
    const auto theirs = [&] { native(from_groups, nullptr, from_movements, nullptr, pops, moved); };
    const auto columns = pops::Columns::current();
    const auto to = pops::id(pops[1]);
    if (multiplayer() || to == ~0u || !columns.has(to)) return theirs();
    auto* const to_groups = const_cast<I*>(columns.supporters(to));
    auto& to_movements = *reinterpret_cast<Table*>(const_cast<std::uint8_t*>(columns.cell(0x90, 0x20, to)));
    const auto ours = [&] {
        Plan p;
        const bool known = plan(p, *from_groups, to_groups, *from_movements, to_movements, pops[0], pops[1], *moved);
        if (counting()) (known ? merges : declined).fetch_add(1, std::memory_order_relaxed);
        if (!known) return theirs();
        write(p, *from_groups, to_groups, *from_movements, to_movements, pops[0], pops[1]);
    };
    if (Split::on()) return split.run(1, theirs, ours);
    if (!counting() || !shadow || turn.fetch_add(1, std::memory_order_relaxed) % shadow) return ours();
    Plan p;
    if (!plan(p, *from_groups, to_groups, *from_movements, to_movements, pops[0], pops[1], *moved)) return declined.fetch_add(1, std::memory_order_relaxed), theirs();
    merges.fetch_add(1, std::memory_order_relaxed), checked.fetch_add(1, std::memory_order_relaxed);
    const auto kinds = [&](const void* pop) { return read<std::int32_t>(columns.cell(0x78, 0x68, pops::id(pop)), 0xc); };
    const std::vector<I> before[2] = {{*from_groups, *from_groups + kinds(pops[0])}, {to_groups, to_groups + kinds(pops[1])}};
    theirs();
    if (!equals(p, before, *from_groups, to_groups, *from_movements, to_movements, pops::id(pops[0]), to) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("merge_support MISMATCH pops %u -> %u, %d groups, %d movements, moved %lld + %lld", pops::id(pops[0]), pops::id(pops[1]), p.groups, p.movements, moved->workers, moved->dependents);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZN14CInterestGroup15TryAddMemberPopEPK4CPop", add_member);
    want("__ZN14CInterestGroup18TryRemoveMemberPopEPK4CPop", remove_member);
    want("__ZN18CPoliticalMovement19TryAddSupportingPopEPK4CPop", add_supporter);
    want("__ZN18CPoliticalMovement22TryRemoveSupportingPopEPK4CPop", remove_supporter);
    want("__ZNK7TPdxRefI6CStateE6LookupEv", lookup_state);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", lookup_country);
    want("__ZNK8CCountry20GetAllInterestGroupsEv", groups_of);
    want("__ZN4CPop33SetNumPoliticalMovementSupportersE7TPdxRefI18CPoliticalMovementExx", set_supporters);
    want("__ZN4CPop35MergePopsUpdateIGAndMovementSupportERN14NPopComponents21SInterestGroupSupportES2_RNS0_25SPoliticalMovementSupportES4_RK17SMergePopsContextRK8SPopSizeIxE", merge_at);
    hooks.push_back({&merge_at, reinterpret_cast<void*>(on_merge), reinterpret_cast<void**>(&native)});
}

void report() {
    log("merge_support merges=%llu left to the game=%llu checked=%llu mismatched=%llu", merges.load(), declined.load(), checked.load(), mismatched.load());
    split.report("merge_support");
}

} // namespace v3mac::merge_support
