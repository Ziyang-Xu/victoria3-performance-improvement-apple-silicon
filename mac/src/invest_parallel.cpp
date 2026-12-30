#include "features.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>

// After every private investment the game scores the same few kinds of building again, each in every
// state in turn, on one thread. Two questions take nearly all the time, may the building be queued
// here and how important is it, and neither depends on the states before. So the loop is rehearsed
// first, every state on its own and on all threads, to collect these answers. Then the original loop
// runs in the original order with the original random numbers and only looks them up.
//
// Whether a building may be queued hardly ever changes from one order to the next: only orders in the
// same state region matter. These answers are kept until all countries have placed their orders.
namespace v3mac::invest_parallel {
namespace {

using Prioritise = void (*)(void* ai, int update);
using Update = void (*)(void* building, const void* date, const void* spending, void* random);
using Choose = void (*)(void* closure, const void* country);
using Check = std::uint64_t (*)(const void* command, void* errors);
using Importance = void (*)(void* priority, int kind, const void* type, const void* country, const void* state, const void* spending, const void* methods, void* text);
Prioritise native_prioritise;
Update native_update;
Choose native_choose;
Check native_check;
Importance native_importance;
const void* (*lookup_country)(const void* ref);

constexpr int kOrdered = 2;             // the update that follows an order
constexpr std::size_t kBuilding = 0x90; // SPotentialBuildingConstruction
constexpr std::size_t kFewest = 12;     // states worth sharing
enum { kSelf, kOwner, kRandom, kSpending, kMethods, kFound, kFactor, kCaptures };  // of the closure

// Everything a CQueueConstructionCommand says. The gaps between its fields hold garbage.
struct Order {
    std::uint32_t country, state;
    const void* type;
    std::uint64_t owner;        // a building or country, or the type of a building yet to be built
    std::uint32_t owner_state;  // and the state for it
    std::int32_t owner_kind, count, strategy;
    std::uint32_t formation;
    const void* unit_type;
    std::uint8_t flag;
    bool operator==(const Order&) const = default;

    explicit Order(const void* command)
        : country(read<std::uint32_t>(command, 0x20)), state(read<std::uint32_t>(command, 0x24)), type(read<const void*>(command, 0x28)),
          owner_kind(read<std::int32_t>(command, 0x40)), count(read<std::int32_t>(command, 0x48)), strategy(read<std::int32_t>(command, 0x4c)),
          formation(read<std::uint32_t>(command, 0x50)), unit_type(read<const void*>(command, 0x58)), flag(read<std::uint8_t>(command, 0x60)) {
        const bool to_build = owner_kind == 3;
        owner = to_build ? read<std::uint64_t>(command, 0x30) : read<std::uint32_t>(command, 0x30);
        owner_state = to_build ? read<std::uint32_t>(command, 0x38) : 0;
    }
    Order() = default;
};

struct Answer {
    std::uint32_t country, state;
    Order asked;
    bool checked = false, scored = false;
    int kind;
    std::uint64_t valid;
    const void* type;
    std::uint8_t before[0x42], after[0x42];  // of SPotentialBuildingPriority from +8
};
struct Rehearsal {
    std::vector<Answer> answers;
    std::size_t next = 0;
    bool ready = false;
};
thread_local Rehearsal* replaying;  // of the building this thread is scoring
thread_local Answer* recording;
std::atomic<bool> active;           // only after an order: a full update has enough buildings to share out

// Answers kept between orders. Threads share the table; a slot in use by another one is a miss.
struct Kept {
    std::atomic<bool> busy{false};
    std::uint64_t round = 0, change = 0, valid = 0;
    Order asked;
};
constexpr std::size_t kKept = 1 << 15;
Kept kept[kKept];
const void* (*lookup_state)(const void* ref);

Kept& place(const Order& o) {
    const auto hash = (reinterpret_cast<std::uintptr_t>(o.type) ^ std::uint64_t{o.state} << 40 ^ o.owner) * 0x9e3779b97f4a7c15u ^ (std::uint64_t{o.country} << 32 | o.owner_state) * 0xc2b2ae3d27d4eb4fu;
    return kept[(hash ^ hash >> 31) * 0x9e3779b97f4a7c15u >> 49];
}

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> passes, buildings, states, valid_hits, valid_misses, valid_kept, score_hits, score_misses, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& counter, std::uint64_t n = 1) { if (counting()) counter.fetch_add(n, std::memory_order_relaxed); }
bool check() { return shadow && !(++turn % shadow); }

template<class T>
struct Restore {  // tasks may nest on one thread while it waits for others
    T& target;
    T before;
    Restore(T& t, T value) : target(t), before(t) { t = value; }
    ~Restore() { target = before; }
};

void add_states(Rehearsal& rehearsal, const void* country) {
    const auto* list = read<const std::uint32_t*>(country, 0xd10);
    for (std::int32_t i = 0, n = read<std::int32_t>(country, 0xd1c); i < n; ++i) {
        auto& answer = rehearsal.answers.emplace_back();
        answer.country = read<std::uint32_t>(country, 0x18);
        answer.state = list[i];
    }
}

void rehearse(Answer& answer, void* const* closure) {
    alignas(16) std::uint8_t building[kBuilding];
    std::memcpy(building, closure[kSelf], sizeof(building));
    std::uint64_t random;
    std::memcpy(&random, closure[kRandom], sizeof(random));
    bool found = *static_cast<const bool*>(closure[kFound]);
    void* copy[kCaptures];
    std::memcpy(copy, closure, sizeof(copy));
    copy[kSelf] = building;
    copy[kRandom] = &random;
    copy[kFound] = &found;
    // The loop reads no more of the country than its number and its states.
    alignas(16) std::uint8_t country[0xd20];
    const std::uint32_t* list = &answer.state;
    const std::int32_t one = 1;
    std::memcpy(country + 0x18, &answer.country, 4);
    std::memcpy(country + 0xd10, &list, 8);
    std::memcpy(country + 0xd1c, &one, 4);
    Restore record{recording, &answer};
    Restore replay{replaying, static_cast<Rehearsal*>(nullptr)};
    native_choose(copy, country);
}

void prepare(Rehearsal& rehearsal, void* const* closure) {
    rehearsal.ready = true;
    const void* owner = closure[kOwner];
    add_states(rehearsal, owner);
    const auto* others = read<const std::uint32_t*>(owner, 0x2e8);  // countries it may invest in
    for (std::int32_t i = 0, n = read<std::int32_t>(owner, 0x2f4); i < n; ++i) add_states(rehearsal, lookup_country(others + i));
    const auto count = rehearsal.answers.size();
    if (count < kFewest) return rehearsal.answers.clear();
    add(states, count);
    Restore replay{replaying, static_cast<Rehearsal*>(nullptr)};
    parallel::loop(static_cast<int>(count), parallel::Grain::third, [&](int i) { rehearse(rehearsal.answers[i], closure); });
}

Answer* find(std::uint32_t state) {
    if (!replaying) return nullptr;
    auto& answers = replaying->answers;
    for (auto i = replaying->next; i < answers.size(); ++i)
        if (answers[i].state == state) return &answers[replaying->next = i];
    return nullptr;
}

void on_prioritise(void* ai, int update) {
    if (update != kOrdered || multiplayer()) return native_prioritise(ai, update);
    const auto ours = [&] {
        active.store(true, std::memory_order_relaxed);
        native_prioritise(ai, update);
        active.store(false, std::memory_order_relaxed);
    };
    add(passes);
    if (!Split::on()) return ours();
    split.run(1, [&] { native_prioritise(ai, update); }, ours);
}

void on_update(void* building, const void* date, const void* spending, void* random) {
    if (!active.load(std::memory_order_relaxed)) return native_update(building, date, spending, random);
    Rehearsal rehearsal;
    Restore replay{replaying, &rehearsal};
    Restore record{recording, static_cast<Answer*>(nullptr)};
    add(buildings);
    native_update(building, date, spending, random);
}

void on_choose(void* closure, const void* country) {
    if (replaying && !replaying->ready) prepare(*replaying, static_cast<void* const*>(closure));
    native_choose(closure, country);
}

std::uint64_t still_valid(const Order& asked, const void* command) {
    const auto round = order_memo::round();
    if (!round) return native_check(command, nullptr);
    const auto change = order_memo::change_near(lookup_state(&asked.state));
    auto& slot = place(asked);
    const bool ours = !slot.busy.exchange(true, std::memory_order_acquire);
    if (ours && slot.round == round && slot.change == change && slot.asked == asked) {
        const auto valid = slot.valid;
        slot.busy.store(false, std::memory_order_release);
        add(valid_kept);
        if (check()) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (const auto expected = native_check(command, nullptr); expected != valid && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("invest_parallel MISMATCH kept state %u native=%llx ours=%llx", asked.state, expected, valid);
        }
        return valid;
    }
    if (ours) slot.busy.store(false, std::memory_order_release);
    const auto valid = native_check(command, nullptr);
    if (!slot.busy.exchange(true, std::memory_order_acquire)) {
        slot.round = round;
        slot.change = change;
        slot.valid = valid;
        slot.asked = asked;
        slot.busy.store(false, std::memory_order_release);
    }
    return valid;
}

std::uint64_t on_check(const void* command, void* errors) {
    if (errors || (!recording && !replaying)) return native_check(command, errors);
    const Order asked(command);
    if (recording) {
        if (recording->checked || asked.state != recording->state) return native_check(command, errors);
        recording->asked = asked;
        recording->valid = still_valid(asked, command);
        recording->checked = true;
        return recording->valid;
    }
    const auto* answer = find(asked.state);
    if (!answer || !answer->checked || answer->asked != asked) {
        add(valid_misses);
        return native_check(command, errors);
    }
    add(valid_hits);
    if (check()) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_check(command, errors); expected != answer->valid && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("invest_parallel MISMATCH valid state %u native=%llx ours=%llx", answer->state, expected, answer->valid);
    }
    return answer->valid;
}

void on_importance(void* priority, int kind, const void* type, const void* country, const void* state, const void* spending, const void* methods, void* text) {
    const auto native = [&] { native_importance(priority, kind, type, country, state, spending, methods, text); };
    if (text || (!recording && !replaying)) return native();
    auto* fields = static_cast<std::uint8_t*>(priority) + 8;
    if (recording) {
        if (recording->scored || read<std::uint32_t>(state, 8) != recording->state) return native();
        std::memcpy(recording->before, fields, sizeof(recording->before));
        native();
        std::memcpy(recording->after, fields, sizeof(recording->after));
        recording->kind = kind;
        recording->type = type;
        recording->scored = true;
        return;
    }
    const auto* answer = find(read<std::uint32_t>(state, 8));
    if (!answer || !answer->scored || answer->kind != kind || answer->type != type || std::memcmp(answer->before, fields, sizeof(answer->before))) {
        add(score_misses);
        return native();
    }
    add(score_hits);
    if (check()) {
        native();
        checked.fetch_add(1, std::memory_order_relaxed);
        if (std::memcmp(answer->after, fields, sizeof(answer->after)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("invest_parallel MISMATCH score state %u kind %d", answer->state, kind);
    }
    std::memcpy(fields, answer->after, sizeof(answer->after));
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* targets[5];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    parallel::collect(symbols);
    symbols.push_back({"__ZNK7TPdxRefI8CCountryE6LookupEv", reinterpret_cast<void**>(&lookup_country)});
    symbols.push_back({"__ZNK7TPdxRefI6CStateE6LookupEv", reinterpret_cast<void**>(&lookup_state)});
    hook("__ZN10CCountryAI39SetPotentialPrivateInvestmentPrioritiesE23ESpendingPriorityUpdate", on_prioritise, native_prioritise);
    hook("__ZN30SPotentialBuildingConstruction22UpdatePriorityAndStateERK21CJominiHistoricalDateRK20SAISpendingVariablesR12CCrudeRandom", on_update, native_update);
    hook("__ZZN30SPotentialBuildingConstruction22UpdatePriorityAndStateERK21CJominiHistoricalDateRK20SAISpendingVariablesR12CCrudeRandomENK3$_0clERK8CCountry", on_choose, native_choose);
    hook("__ZNK25CQueueConstructionCommand10CheckValidEP11CErrorTable", on_check, native_check);
    hook("__ZN12NAIGoalUtils42CalcProductionBuildingImportanceForCountryER26SPotentialBuildingPriority31EBuildingSpendingImportanceCalcRK13CBuildingTypeRK8CCountryRK6CStateRK20SAISpendingVariablesRK21SProductionMethodInfoP7CString", on_importance, native_importance);
}

void report() {
    log("invest_parallel passes=%llu buildings=%llu states=%llu valid kept=%llu hits=%llu misses=%llu score hits=%llu misses=%llu checked=%llu mismatched=%llu",
        passes.load(), buildings.load(), states.load(), valid_kept.load(), valid_hits.load(), valid_misses.load(), score_hits.load(), score_misses.load(), checked.load(), mismatched.load());
    split.report("invest_parallel");
}

} // namespace v3mac::invest_parallel
