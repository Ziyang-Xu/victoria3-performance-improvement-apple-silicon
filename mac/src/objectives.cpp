#include "db_access.hpp"
#include "features.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// In every tick the AI of each country looks at each strategic region it has plans for but no objective
// in, and asks the scripts which objectives are possible there: country after country, on the simulation
// thread, and mostly in vain. Here the answers for the next countries are calculated on all threads. As
// soon as anything happens (a goal or strategy changes, an objective begins or ends), the answers left
// are forgotten and calculated anew.
namespace v3mac::objectives {
namespace {

using Execute = void (*)(void* task, void* context);
using Update = void (*)(void* ai, void* random);
using Changed = void (*)(void* ai);
using Possible = bool (*)(const void* type, const void* country, const void* region, const void* stance);
using Begin = std::uint64_t (*)(void* manager, std::uint32_t country, const void* region, const void* type, const void* stance);
using End = std::uint64_t (*)(void* manager, void* objective);
Execute native_execute;
Update native_update;
Changed native_strategy, native_goals;
Possible native_possible;
Begin native_begin;
End native_end;
const void* (*stance_of)(const void* ai, const void* region);
std::uint32_t (*objective_in)(const void* country, const void* region);
const void* (*access)(const std::uint32_t* id);
const void* (*country_of)(const void* id);
const void* (*ai_manager)(const void* state);

constexpr std::int32_t kAhead = 64;  // countries

struct List { const void* const* data; std::int32_t count; };
struct Known { const void* none; List regions, types; };  // from the databases
struct Answer { const void *type, *region; bool possible; };
struct Pass {
    Known all;
    void* const* countries;
    std::int32_t count, now = -1, from = 0, to = 0;  // answers are known for the countries from…to
    std::size_t next = 0;
    std::vector<std::vector<Answer>>& answers;
};
thread_local Pass* pass;  // of the thread that goes through the countries

std::uint64_t shadow = 0, turn = 0;
std::atomic<std::uint64_t> passes, rounds, used, calculated, dropped, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& count, std::uint64_t n = 1) { if (counting()) count.fetch_add(n, std::memory_order_relaxed); }

List list_at(const void* object, std::size_t offset) { return {read<const void* const*>(object, offset), std::max(read<std::int32_t>(object, offset + 0xc), 0)}; }
bool ask(const void* object, std::size_t method) { return read<int (*)(const void*)>(read<const void*>(object, 0), method)(object) != 0; }

bool look_up(Known& all) {
    static constinit db_access::Database stances_database(0x106c54818);  // CAIStrategicRegionStanceTypeDatabase
    const auto* const stances = stances_database.get();
    static constinit db_access::Database regions_database(0x106c4e4e8);  // CStrategicRegionsDatabase
    const auto* const regions = regions_database.get();
    static constinit db_access::Database types_database(0x106c562f8);  // CAIRegionalObjectiveTypeDatabase
    const auto* const types = types_database.get();
    if (!stances || !regions || !types) return false;
    all = {read<const void*>(stances, 0xf68), list_at(regions, 0xf68), list_at(types, 0xb0)};
    return true;
}

// The questions CCountryAI::UpdateRegionalObjectives is going to ask, in its order.
void answer(const Known& all, const void* ai, std::vector<Answer>& answers) {
    answers.clear();
    const auto* const country = country_of(static_cast<const char*>(ai) + 0x4c);
    for (std::int32_t r = 0; r < all.regions.count; ++r) {
        const auto* const region = all.regions.data[r];
        const auto* const stance = stance_of(ai, region);
        const auto id = objective_in(country, region);
        const auto* const objective = access(&id);
        if (ask(objective, 0x10) && read<const void*>(objective, 0x20) == stance) continue;
        if (!ask(stance, 0x38) || stance == all.none) continue;
        for (std::int32_t t = 0; t < all.types.count; ++t) {
            const auto* const type = all.types.data[t];
            const auto fits = list_at(type, 0x30);
            if (std::find(fits.data, fits.data + fits.count, stance) == fits.data + fits.count) continue;
            answers.push_back({type, region, native_possible(type, country, region, stance)});
        }
    }
}

void ours(const Known& all, void* task, void* context) {
    static std::vector<std::vector<Answer>> answers;
    const auto* const manager = ai_manager(read<const void*>(context, 8));
    Pass own{all, read<void* const*>(manager, 0x60), read<std::int32_t>(manager, 0x6c), -1, 0, 0, 0, answers};
    if (static_cast<std::size_t>(own.count) > answers.size()) answers.resize(static_cast<std::size_t>(own.count));
    add(passes);
    pass = &own;
    native_execute(task, context);
    pass = nullptr;
}

void on_execute(void* task, void* context) {
    Known all;
    if (pass || multiplayer() || !look_up(all)) return native_execute(task, context);
    if (Split::on()) return split.run(1, [&] { native_execute(task, context); }, [&] { ours(all, task, context); });
    ours(all, task, context);
}

// Something has changed: what was calculated may not hold any longer.
void drop() {
    if (!pass || pass->from == pass->to) return;
    pass->from = pass->to = 0;
    add(dropped);
}

void on_update(void* ai, void* random) {
    auto* const p = pass;
    if (!p) return native_update(ai, random);
    ++p->now;
    p->next = 0;
    if (p->now < p->count && p->countries[p->now] == ai && (p->now < p->from || p->now >= p->to)) {
        const auto from = p->now, to = std::min(p->count, from + kAhead);
        pass = nullptr;  // while it waits, this thread may do other work
        parallel::loop(to - from, parallel::Grain::single, [&](int i) { answer(p->all, p->countries[from + i], p->answers[static_cast<std::size_t>(from + i)]); });
        pass = p;
        p->from = from;
        p->to = to;
        add(rounds);
    }
    native_update(ai, random);
}

bool on_possible(const void* type, const void* country, const void* region, const void* stance) {
    if (!pass) return native_possible(type, country, region, stance);
    if (pass->now >= pass->from && pass->now < pass->to) {
        const auto& answers = pass->answers[static_cast<std::size_t>(pass->now)];
        if (pass->next < answers.size() && answers[pass->next].type == type && answers[pass->next].region == region) {
            const auto result = answers[pass->next++].possible;
            add(used);
            if (shadow && counting() && !(++turn % shadow)) {
                add(checked);
                if (const auto expected = native_possible(type, country, region, stance); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                    log("objectives MISMATCH country=%u native=%d ours=%d", read<std::uint32_t>(country, 0x18), expected, result);
            }
            return result;
        }
    }
    add(calculated);
    return native_possible(type, country, region, stance);
}

// Whether the game has marked a goal of this country as begun or ended.
bool goals_changed(const void* ai) {
    constexpr std::size_t kSlot = 0x100;  // +4 distance, 0: empty
    const auto* slot = read<const std::uint8_t*>(ai, 0x98);
    const auto* const end = slot + (static_cast<std::size_t>(read<std::int32_t>(ai, 0xa4)) + read<std::uint8_t>(ai, 0xa8) + 1) * kSlot;
    for (; slot != end; slot += kSlot)
        if (slot[4] && (slot[0xe4] == 1 || slot[0xe5] == 1)) return true;
    return false;
}

void on_strategy(void* ai) {
    if (pass && read<std::uint8_t>(ai, 0x94) == 1) drop();
    native_strategy(ai);
}
void on_goals(void* ai) {
    if (pass) {
        if (!goals_changed(ai)) return;  // the game would find nothing to do
        drop();
    }
    native_goals(ai);
}
std::uint64_t on_begin(void* manager, std::uint32_t country, const void* region, const void* type, const void* stance) { drop(); return native_begin(manager, country, region, type, stance); }
std::uint64_t on_end(void* manager, void* objective) { drop(); return native_end(manager, objective); }

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* targets[7];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    parallel::collect(symbols);
    db_access::want_goods(symbols);
    want("__ZNK10CCountryAI28GetStrategicRegionStanceTypeERK16CStrategicRegion", stance_of);
    want("__ZNK8CCountry22GetRegionalObjectiveInERK16CStrategicRegion", objective_in);
    want("__ZNK7TPdxRefI20CAIRegionalObjectiveE6AccessEv", access);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", country_of);
    want("__ZNK10CGameState12GetAIManagerEv", ai_manager);
    hook("__ZN12_GLOBAL__N_128CTickTask_SyncedAIPostUpdate7ExecuteER31CJominiTickTaskExecutionContext", on_execute, native_execute);
    hook("__ZN10CCountryAI24UpdateRegionalObjectivesER12CCrudeRandom", on_update, native_update);
    hook("__ZN10CCountryAI21UpdateStrategyChangedEv", on_strategy, native_strategy);
    hook("__ZN10CCountryAI18UpdateGoalsChangedEv", on_goals, native_goals);
    hook("__ZNK24CAIRegionalObjectiveType10IsPossibleERK8CCountryRK16CStrategicRegionRK28CAIStrategicRegionStanceType", on_possible, native_possible);
    hook("__ZN27CAIRegionalObjectiveManager25CreateAIRegionalObjectiveE7TPdxRefI8CCountryERK16CStrategicRegionRK24CAIRegionalObjectiveTypeRK28CAIStrategicRegionStanceType", on_begin, native_begin);
    hook("__ZN27CAIRegionalObjectiveManager26AbandonAIRegionalObjectiveER20CAIRegionalObjective", on_end, native_end);
}

void report() {
    log("objectives passes=%llu rounds=%llu used=%llu calculated=%llu dropped=%llu checked=%llu mismatched=%llu", passes.load(), rounds.load(), used.load(), calculated.load(), dropped.load(), checked.load(), mismatched.load());
    split.report("objectives");
}

} // namespace v3mac::objectives
