#include "features.hpp"
#include "goal_turns.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <vector>

// Twice in every tick the simulation thread goes through all goals of all countries' AI and asks each
// how often it wants a turn. For some the answer depends on the laws of the country (is one being
// enacted, has one an amendment), and it is asked for although most of these goals would not have their
// turn now with either answer. Here only the others are given to the game.
namespace v3mac::goal_turns {
namespace {

using Collect = void (*)(const void* ai, void* goals, void* places, int tick);
Collect target, native;
int (*frequency)(const void* goal);

constexpr std::size_t kGoal = 0x18, kNumber = 0x4c, kGoals = 0xd8, kCount = 0xe4;
constexpr std::int32_t kTypes = 57;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> goals_seen, asked, checked, mismatched;
Split split;
Turns turns[kTypes + 1];

// The game's own table: for each type the place in CAIGoal::GetUpdateFrequency() where its answer is made.
Turns turns_at(std::uintptr_t place) {
    switch (place) {
    case 0x101215344: return {50, 50};
    case 0x10121534c: return {100, 100};
    case 0x101215354: return {200, 200};
    case 0x10121535c: return {30, 30};
    case 0x101215364: return {4, 4};
    case 0x10121536c: return {20, 20};
    case 0x10121539c: return {4, 200};   // a law is being enacted, or a civil war is coming
    case 0x1012153f0: return {5, 5};
    case 0x101215420: return {30, 200};  // a law has an amendment
    case 0x101215440: return {10, 10};
    default: return {1, 1};              // depends on the navy, which is quickly asked
    }
}

void* list_of(const void* array) { return read<void*>(array, 0); }
std::int32_t size_of(const void* array) { return read<std::int32_t>(array, 0xc); }

void ours(const void* ai, void* goals, void* places, int tick) {
    const auto* goal = read<const char*>(ai, kGoals);
    const auto number = read<std::int32_t>(ai, kNumber);
    const std::int32_t count = read<std::int32_t>(ai, kCount);
    std::uint64_t given = 0;
    for (std::int32_t i = 0; i < count; ++i, goal += kGoal) {
        const auto type = read<std::int32_t>(goal, 0xc);
        if (!possible(tick + i + number, type >= 1 && type <= kTypes ? turns[type] : Turns{10, 10})) continue;
        alignas(8) char one[kCount + 4];  // the same country with this goal alone
        const std::int32_t single = 1;
        std::memcpy(one + kNumber, &number, sizeof(number));
        std::memcpy(one + kGoals, &goal, sizeof(goal));
        std::memcpy(one + kCount, &single, sizeof(single));
        native(one, goals, places, tick + i);
        ++given;
    }
    if (!counting()) return;
    goals_seen.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
    asked.fetch_add(given, std::memory_order_relaxed);
}

void compare(const void* ai, const void* goals, std::int32_t before, int tick) {
    const auto* goal = read<const char*>(ai, kGoals);
    const auto* const* found = static_cast<const char* const*>(list_of(goals)) + before;
    const auto* const* const end = static_cast<const char* const*>(list_of(goals)) + size_of(goals);
    bool same = true;
    for (std::int32_t i = 0, count = read<std::int32_t>(ai, kCount); i < count; ++i, goal += kGoal) {
        if ((tick + i + read<std::int32_t>(ai, kNumber)) % frequency(goal)) continue;
        same = same && found < end && *found == goal;
        if (found < end) ++found;
    }
    checked.fetch_add(1, std::memory_order_relaxed);
    if ((!same || found != end) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("goal_turns MISMATCH country=%d tick=%d", read<std::int32_t>(ai, kNumber), tick);
}

void on_collect(const void* ai, void* goals, void* places, int tick) {
    if (multiplayer()) return native(ai, goals, places, tick);
    if (Split::on()) return split.run(static_cast<std::uint64_t>(read<std::int32_t>(ai, kNumber)), [&] { native(ai, goals, places, tick); }, [&] { ours(ai, goals, places, tick); });
    const auto before = size_of(goals);
    ours(ai, goals, places, tick);
    if (shadow && counting()) compare(ai, goals, before, tick);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto* const table = at<const std::uint8_t*>(0x105f7a964);
    for (std::int32_t type = 1; type <= kTypes; ++type) turns[type] = turns_at(0x101215344 + std::uintptr_t{table[type - 1]} * 4);
    symbols.push_back({"__ZNK7CAIGoal18GetUpdateFrequencyEv", reinterpret_cast<void**>(&frequency)});
    symbols.push_back({"__ZN10CCountryAI24GetGoalsToUpdateThisTickER9CPdxArrayIP7CAIGoaliERS0_IiiEi", reinterpret_cast<void**>(&target)});
    hooks.push_back({&target, reinterpret_cast<void*>(on_collect), reinterpret_cast<void**>(&native)});
}

void report() {
    log("goal_turns goals=%llu given to the game=%llu checked=%llu mismatched=%llu", goals_seen.load(), asked.load(), checked.load(), mismatched.load());
    split.report("goal_turns");
}

} // namespace v3mac::goal_turns
