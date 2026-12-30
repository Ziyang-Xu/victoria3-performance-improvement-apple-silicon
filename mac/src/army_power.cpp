#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

// Whenever a unit joins or leaves an army, the game adds up the strength of the whole army again. A
// command that moves two hundred units does so for both armies after every single one. Here the
// armies involved are remembered, and added up once when the last unit has moved. Nothing between
// the units reads the strength: prestige, the AI and the interface do, after the command. The same
// goes for the units of a building that changes hands, moves to another state or is resized, which
// used to be half the time an annexation takes.
namespace v3mac::army_power {
namespace {

using Update = void (*)(char* formation);
using Transfer = void (*)(void* manager, const std::uint32_t* begin, const std::uint32_t* end, char* formation);
using TransferOne = void (*)(void* manager, void* unit, char* formation);
using Spawn = void (*)(void* command);
using Resize = void (*)(void* manager, void* building);
using Inherit = void (*)(void* manager, void* building, const void* from, const void* to);
using Recreate = void (*)(const void* closure, const void* building, int levels);
using Remove = void (*)(void* unit);
Update update_target, native_update;
Transfer transfer_target, native_transfer;
TransferOne transfer_one_target, native_transfer_one;
Spawn spawn_target, native_spawn;
Resize resize_target, native_resize;
Inherit inherit_target, native_inherit;
Recreate recreate_target, native_recreate;
Remove remove_target, native_remove;

constexpr std::size_t kPower = 0x18, kPowerBytes = 0x28;  // total, regulars, conscripts, combat power, by hulls

struct Batch {
    std::int64_t transfers;  // still to come, 0 if there are none
    std::vector<char*> waiting{};  // armies to add up
};
thread_local Batch* current = nullptr;
thread_local std::uint64_t batch_number = 0;
thread_local bool native_half = false;  // of a pair being timed

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> batches, asked, done, checked, mismatched;
Split split;

void on_update(char* formation) {
    if (!current) return native_update(formation);
    if (counting()) asked.fetch_add(1, std::memory_order_relaxed);
    auto& waiting = current->waiting;
    if (std::find(waiting.begin(), waiting.end(), formation) == waiting.end()) waiting.push_back(formation);
    if (shadow) native_update(formation);
}

void settle(Batch& batch) {
    for (char* formation : batch.waiting) {
        char before[kPowerBytes];
        std::memcpy(before, formation + kPower, kPowerBytes);
        native_update(formation);
        if (!shadow) continue;
        checked.fetch_add(1, std::memory_order_relaxed);
        if (std::memcmp(before, formation + kPower, kPowerBytes) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("army_power MISMATCH native=%lld ours=%lld", read<long long>(before, 0), read<long long>(formation, kPower));
    }
    if (counting()) done.fetch_add(batch.waiting.size(), std::memory_order_relaxed);
    batch.waiting.clear();
}

template<class Action>
void run(std::int64_t transfers, Action action) {
    if (native_half || multiplayer()) return action();
    const auto ours = [&] {
        static thread_local std::uint64_t last_number = 0;
        Batch batch{transfers};
        Batch* const outer = std::exchange(current, &batch);
        const auto outer_number = std::exchange(batch_number, ++last_number);
        action();
        current = outer, batch_number = outer_number;
        if (counting()) batches.fetch_add(1, std::memory_order_relaxed);
        settle(batch);
    };
    if (Split::on() && !current) return split.run(1, [&] { native_half = true, action(), native_half = false; }, ours);
    ours();
}

// The last unit of a batch goes the original way: conscripts lose their experience and units at war
// their battle after the army has been added up, and the sum the game keeps does not show that.
void on_transfer_one(void* manager, void* unit, char* formation) {
    Batch* const batch = current;
    if (!batch || !batch->transfers || --batch->transfers) return native_transfer_one(manager, unit, formation);
    const auto from = read<std::uint32_t>(unit, 0x58);
    std::erase_if(batch->waiting, [&](const char* army) { return army == formation || read<std::uint32_t>(army, 8) == from; });
    settle(*batch);
    current = nullptr;
    native_transfer_one(manager, unit, formation);
    current = batch;
}

void on_transfer(void* manager, const std::uint32_t* begin, const std::uint32_t* end, char* formation) {
    run(end - begin, [&] { native_transfer(manager, begin, end, formation); });
}
void on_spawn(void* command) {
    run(0, [&] { native_spawn(command); });
}
void on_resize(void* manager, void* building) {
    run(0, [&] { native_resize(manager, building); });
}
void on_inherit(void* manager, void* building, const void* from, const void* to) {
    run(read<std::int32_t>(building, 0x2c), [&] { native_inherit(manager, building, from, to); });
}
void on_recreate(const void* closure, const void* building, int levels) {
    run(0, [&] { native_recreate(closure, building, levels); });
}
// Nobody inherits the units: they are disbanded, which can tear down the building and more.
void on_remove(void* unit) {
    Batch* const batch = std::exchange(current, nullptr);
    const auto number = std::exchange(batch_number, 0);
    if (batch) settle(*batch);
    native_remove(unit);
    current = batch, batch_number = number;
}

} // namespace

std::uint64_t batch() { return batch_number; }

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto hook = [&](const char* name, auto& target, auto replacement, auto& native) {
        symbols.push_back({name, reinterpret_cast<void**>(&target)});
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN18CMilitaryFormation27UpdateCachedPowerProjectionEv", update_target, on_update, native_update);
    hook("__ZN18CCombatUnitManager19TransferCombatUnitsE8CPdxSpanIK7TPdxRefI11CCombatUnitEER18CMilitaryFormation", transfer_target, on_transfer, native_transfer);
    hook("__ZN18CCombatUnitManager18TransferCombatUnitER11CCombatUnitR18CMilitaryFormation", transfer_one_target, on_transfer_one, native_transfer_one);
    hook("__ZN21CSpawnUnitTypeCommand15InternalExecuteEv", spawn_target, on_spawn, native_spawn);
    hook("__ZN18CCombatUnitManager27CreateOrRemoveUnitsIfNeededER9CBuilding", resize_target, on_resize, native_resize);
    hook("__ZN18CCombatUnitManager22OnBuildingOwnerChangedER9CBuildingRK8CCountryS4_", inherit_target, on_inherit, native_inherit);
    hook("__ZZN16CBuildingManager19MoveBuildingToStateER9CBuildingR6CStateENK3$_6clERKS0_i", recreate_target, on_recreate, native_recreate);
    hook("__ZN14NMilitaryUtils10RemoveUnitER11CCombatUnit", remove_target, on_remove, native_remove);
}

void report() {
    log("army_power batches=%llu asked=%llu done=%llu checked=%llu mismatched=%llu", batches.load(), asked.load(), done.load(), checked.load(), mismatched.load());
    split.report("army_power");
}

} // namespace v3mac::army_power
