#include "features.hpp"
#include "modifier_table.hpp"
#include "objects.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>

// Two tasks go through every pop and need the modifiers of its workplace, state and country:
// five steps through memory, each to a place that depends on the one before, and all of them far apart.
// Pops next to each other in the list have nothing to do with each other, so nearly every step waits for
// memory. Here the steps of 16 pops are taken side by side before the game goes through these pops.
namespace v3mac::pop_ahead {
namespace {

constexpr int kGroup = 16;
struct Range { std::int32_t begin, end; };
using Pops = const std::uint8_t* const*;

using Loyalty = void (*)(const void* self, void* context, const Range& range, bool last);
using Satisfaction = void (*)(const void* self);
void *loyalty_at, *satisfaction_at;
Loyalty native_loyalty;
Satisfaction native_satisfaction;
std::int64_t (*satisfaction_of)(const void* pop, void* text);
const std::uint8_t* (*culture_of)(const void* ref);
const std::uint8_t* (*bought)(const void* state, const void* culture_type, int wealth);
const void* const* (*pop_types)(void* resource);
std::atomic<std::uint64_t> groups;
Split split_loyalty, split_satisfaction;

void fetch(const void* p, std::size_t offset = 0) { __builtin_prefetch(static_cast<const std::uint8_t*>(p) + offset); }
void fetch(const ModifierTable& table, std::uint16_t type) {
    __builtin_prefetch(table.slots + static_cast<std::ptrdiff_t>(static_cast<std::int32_t>(ModifierKey(type).hash) & table.mask) * static_cast<std::ptrdiff_t>(ModifierTable::kSlot));
}
bool valid_group(const std::uint8_t* group) { return (*reinterpret_cast<bool (***)(const void*)>(const_cast<std::uint8_t*>(group)))[7](group); }

void look_ahead(Pops pops, int count) {
    struct Step {
        const std::uint8_t *state, *culture_type, *building, *modifiers, *status;
        std::uint32_t id;
    } steps[kGroup];
    const Objects buildings(Objects::kBuildings), states(Objects::kStates);
    const auto columns = pops::Columns::current();
    const auto* types = static_cast<const std::uint8_t*>(*pop_types(at<void*>(0x106c54008)));
    if (!types) return;
    for (int i = 0; i < count; ++i) fetch(pops[i]), fetch(pops[i], 0x40);
    for (int i = 0; i < count; ++i) {
        auto& s = steps[i];
        s.id = pops::id(pops[i]);
        if (!columns.has(s.id)) s.id = 0xffffffff;
        buildings.fetch(read<std::uint32_t>(pops[i], 0x44));
        if ((s.state = states.get(read<std::uint32_t>(pops[i], 0x40)))) fetch(s.state, 0x17e8), fetch(s.state, 0xad8);
        if (s.id != 0xffffffff) fetch(columns.cell(0x108, 16, s.id)), fetch(columns.cell(0x120, 8, s.id));
    }
    for (int i = 0; i < count; ++i) {
        auto& s = steps[i];
        if ((s.building = buildings.get(read<std::uint32_t>(pops[i], 0x44)))) fetch(s.building), fetch(s.building, 0xf0), fetch(s.building, 0x260);
        s.culture_type = read<const std::uint8_t*>(culture_of(pops[i] + 0x48), 0x38);
        if (!s.state) continue;
        const auto table = ModifierTable::of_object(read<const void*>(s.state, 0x17e8));
        fetch(table, read<std::uint16_t>(s.culture_type, 0x222));
        fetch(table, read<std::uint16_t>(read<const void*>(pops[i], 0x18), 0xc0));
        const auto* packages = read<const std::uint8_t*>(s.state, 0xad8);
        fetch(packages + (read<std::uint32_t>(s.state, 0xae4) & read<std::uint32_t>(s.culture_type, 0xc)) * std::size_t{0x50});
    }
    for (int i = 0; i < count; ++i) {
        auto& s = steps[i];
        if (s.building && (s.modifiers = read<const std::uint8_t*>(s.building, 0x260))) fetch(s.modifiers, 0x30);
        else s.building = nullptr;
        if (s.state) fetch(bought(s.state, s.culture_type, read<std::int32_t>(pops[i], 0x50)), 0x3c);
    }
    for (int i = 0; i < count; ++i)
        if (auto& s = steps[i]; s.building) fetch(s.modifiers = read<const std::uint8_t*>(s.modifiers, 0x30), 0x10);
    for (int i = 0; i < count; ++i) {
        const auto& s = steps[i];
        if (!s.building || !s.modifiers) continue;
        const auto table = ModifierTable::of_object(s.modifiers);
        const auto index = read<std::int32_t>(read<const void*>(pops[i], 0x10), 8);
        fetch(table, read<const std::uint16_t*>(types, 0xfd8)[index * 19 + 13]);
        for (const auto* group = read<const std::uint8_t*>(read<const void*>(s.building, 0xf0), 0x158); valid_group(group); group = read<const std::uint8_t*>(group, 0x208)) {
            fetch(table, read<std::uint16_t>(group, 0x1bc));
            if (const auto type = read<const std::uint16_t*>(group, 0x1f0)[index]; type != 0xffff) fetch(table, type);
        }
    }
}

// Does call(range) for 16 pops at a time.
template<class Call>
void in_groups(Split& split, const Range& range, Pops pops, Call&& call) {
    for (Range part{range.begin, 0}; part.begin < range.end; part.begin = part.end) {
        part.end = std::min(part.begin + kGroup, range.end);
        const auto ours = [&] {
            look_ahead(pops + part.begin, part.end - part.begin);
            call(part);
        };
        if (!counting()) [[likely]] ours();
        else if (Split::on()) split.run(part.end - part.begin, [&] { call(part); }, ours);
        else groups.fetch_add(1, std::memory_order_relaxed), ours();
    }
}

void on_loyalty(const void* self, void* context, const Range& range, bool last) {
    in_groups(split_loyalty, range, *read<const Pops*>(self, 8), [&](const Range& part) { native_loyalty(self, context, part, last); });
}

// The whole of what one thread does in CPopManager::UpdateJobSatisfaction.
void on_satisfaction(const void* self) {
    auto* const loop = read<std::uint8_t*>(self, 8);
    const auto end = read<std::int32_t>(loop, 0x18), step = read<std::int32_t>(loop, 0x20);
    const Pops pops = *read<const Pops*>(loop, 0x28);
    for (;;) {
        const auto begin = __atomic_fetch_add(reinterpret_cast<std::int32_t*>(loop), step, __ATOMIC_ACQ_REL);
        if (begin >= end) return;
        in_groups(split_satisfaction, {begin, std::min(begin + step, end)}, pops, [&](const Range& part) {
            for (int i = part.begin; i < part.end; ++i) {
                const auto result = satisfaction_of(pops[i], nullptr);
                const auto* cell = pops::Columns::current().cell(0xc0, 8, pops::id(pops[i]));
                std::memcpy(const_cast<std::uint8_t*>(cell), &result, 8);
            }
        });
    }
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK4CPop19CalcJobSatisfactionEP7CString", satisfaction_of);
    want("__ZNK7TPdxRefI8CCultureE6LookupEv", culture_of);
    want("__ZNK6CState21GetBuyPackageContentsERK12CCultureTypei", bought);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI16CPopTypeDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", pop_types);
    loyalty_at = at(0x10055f72c);
    satisfaction_at = at(0x100a9dfac);
    hooks.push_back({&loyalty_at, reinterpret_cast<void*>(on_loyalty), reinterpret_cast<void**>(&native_loyalty)});
    hooks.push_back({&satisfaction_at, reinterpret_cast<void*>(on_satisfaction), reinterpret_cast<void**>(&native_satisfaction)});
}

void report() {
    log("pop_ahead groups=%llu", groups.load());
    split_loyalty.report("pop_ahead.loyalty");
    split_satisfaction.report("pop_ahead.satisfaction");
}

} // namespace v3mac::pop_ahead
