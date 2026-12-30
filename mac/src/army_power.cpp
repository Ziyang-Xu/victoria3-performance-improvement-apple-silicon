#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

// Whenever a unit joins or leaves an army, the game adds up the strength of the whole army again. A
// command that moves two hundred units does so for both armies after every single one. Here the
// armies involved are remembered, and added up once when the last unit has moved. Nothing between
// the units reads the strength: prestige, the AI and the interface do, after the command.
namespace v3mac::army_power {
namespace {

using Update = void (*)(char* formation);
using Transfer = void (*)(void* manager, const std::uint32_t* begin, const std::uint32_t* end, char* formation);
using Spawn = void (*)(void* command);
Update update_target, native_update;
Transfer transfer_target, native_transfer;
Spawn spawn_target, native_spawn;

constexpr std::size_t kPower = 0x18, kPowerBytes = 0x28;  // total, regulars, conscripts, combat power, by hulls
thread_local std::vector<char*>* waiting = nullptr;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> batches, asked, done, checked, mismatched;
Split split;

void on_update(char* formation) {
    if (!waiting) return native_update(formation);
    if (counting()) asked.fetch_add(1, std::memory_order_relaxed);
    if (std::find(waiting->begin(), waiting->end(), formation) == waiting->end()) waiting->push_back(formation);
    if (shadow) native_update(formation);
}

template<class Action>
void batch(Action action) {
    if (waiting || multiplayer()) return action();
    static thread_local std::vector<char*> formations;
    const auto run = [&] {
        waiting = &formations;
        action();
        waiting = nullptr;
        for (char* formation : formations) {
            char before[kPowerBytes];
            std::memcpy(before, formation + kPower, kPowerBytes);
            native_update(formation);
            if (!shadow) continue;
            checked.fetch_add(1, std::memory_order_relaxed);
            mismatched.fetch_add(std::memcmp(before, formation + kPower, kPowerBytes) != 0, std::memory_order_relaxed);
        }
        if (counting()) batches.fetch_add(1, std::memory_order_relaxed), done.fetch_add(formations.size(), std::memory_order_relaxed);
        formations.clear();
    };
    if (Split::on()) return split.run(1, action, run);
    run();
}

void on_transfer(void* manager, const std::uint32_t* begin, const std::uint32_t* end, char* formation) {
    batch([&] { native_transfer(manager, begin, end, formation); });
}
void on_spawn(void* command) {
    batch([&] { native_spawn(command); });
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN18CMilitaryFormation27UpdateCachedPowerProjectionEv", reinterpret_cast<void**>(&update_target)});
    symbols.push_back({"__ZN18CCombatUnitManager19TransferCombatUnitsE8CPdxSpanIK7TPdxRefI11CCombatUnitEER18CMilitaryFormation", reinterpret_cast<void**>(&transfer_target)});
    symbols.push_back({"__ZN21CSpawnUnitTypeCommand15InternalExecuteEv", reinterpret_cast<void**>(&spawn_target)});
    hooks.push_back({&update_target, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native_update)});
    hooks.push_back({&transfer_target, reinterpret_cast<void*>(on_transfer), reinterpret_cast<void**>(&native_transfer)});
    hooks.push_back({&spawn_target, reinterpret_cast<void*>(on_spawn), reinterpret_cast<void**>(&native_spawn)});
}

void report() {
    log("army_power batches=%llu asked=%llu done=%llu checked=%llu mismatched=%llu", batches.load(), asked.load(), done.load(), checked.load(), mismatched.load());
    split.report("army_power");
}

} // namespace v3mac::army_power
