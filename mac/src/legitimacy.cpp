#include "features.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Every day the game adds up all modifiers of every country, one country after the other, to see
// how legitimate its government is. The countries do not wait for each other's results, and the AI
// asks the same question from many threads, so all answers are calculated first, on all threads.
namespace v3mac::legitimacy {
namespace {

using Update = void (*)(void* manager);
using Calculate = std::int32_t (*)(const void* country, void* text);
using Trigger = std::uint64_t (*)(const void* database, int action, void* scope);
using Fire = std::uint64_t (*)(void* pop, int effect);
using Toggle = std::uint64_t (*)(void* country, const void* type, const void* identity);
using ToggleOff = std::uint64_t (*)(void* company, int charter);
Update native_update;
Calculate native_calculate;
Trigger native_trigger;
Fire native_fire;
Toggle native_toggle;
ToggleOff native_toggle_off;
bool (*new_day)(const void* date);
std::uint32_t (*counter)(const void* counters, std::uint32_t index);

constexpr std::size_t kFewest = 8;  // countries worth sharing

struct Answer { const void* country; std::int32_t legitimacy; };
struct Pass {
    std::vector<Answer> answers;
    std::size_t next = 0;
};
thread_local Pass* pass;  // of the thread that updates the countries

std::uint64_t shadow = 0;
std::uint64_t turn = 0;
std::atomic<std::uint64_t> passes, known, calculated, dropped, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& count, std::uint64_t n = 1) { if (counting()) count.fetch_add(n, std::memory_order_relaxed); }

// The question CCountry::UpdateCachedLegitimacy asks.
bool outdated(const void* country) {
    const auto* c = static_cast<const std::uint8_t*>(country);
    return new_day(c + 0x4c) || counter(c + 0x6c0, read<std::uint32_t>(c, 0x4a0)) != read<std::uint32_t>(c, 0x4a4);
}

void ours(void* manager) {
    Pass own;
    const auto* countries = read<const void* const*>(manager, 0x78);
    for (std::int32_t i = 0, n = read<std::int32_t>(manager, 0x84); i < n; ++i)
        if (outdated(countries[i])) own.answers.push_back({countries[i], 0});
    if (own.answers.size() < kFewest) return native_update(manager);
    add(passes);
    parallel::loop(static_cast<int>(own.answers.size()), parallel::Grain::third,
                   [&](int i) { own.answers[i].legitimacy = native_calculate(own.answers[i].country, nullptr); });
    pass = &own;
    native_update(manager);
    pass = nullptr;
}

void on_update(void* manager) {
    if (pass || multiplayer()) return native_update(manager);
    if (Split::on() && counting()) return split.run(1, [&] { native_update(manager); }, [&] { ours(manager); });
    ours(manager);
}

std::int32_t on_calculate(const void* country, void* text) {
    if (!pass || text) return native_calculate(country, text);
    for (auto i = pass->next; i < pass->answers.size(); ++i) {
        const auto& answer = pass->answers[i];
        if (answer.country != country) continue;
        pass->next = i + 1;
        add(known);
        if (shadow && counting() && !(++turn % shadow)) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (const auto expected = native_calculate(country, nullptr); expected != answer.legitimacy && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("legitimacy MISMATCH country=%u native=%d ours=%d", read<std::uint32_t>(country, 0x18), expected, answer.legitimacy);
        }
        return answer.legitimacy;
    }
    add(calculated);
    return native_calculate(country, nullptr);
}

// What an update may do besides counting: a script, pops losing their work, monopolies ending.
void drop() {
    if (!pass || pass->next >= pass->answers.size()) return;
    pass->answers.clear();
    add(dropped);
}
std::uint64_t on_trigger(const void* database, int action, void* scope) { drop(); return native_trigger(database, action, scope); }
std::uint64_t on_fire(void* pop, int effect) { drop(); return native_fire(pop, effect); }
std::uint64_t on_toggle(void* country, const void* type, const void* identity) { drop(); return native_toggle(country, type, identity); }
std::uint64_t on_toggle_off(void* company, int charter) { drop(); return native_toggle_off(company, charter); }

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* targets[6];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    parallel::collect(symbols);
    symbols.push_back({"__ZN14NUtilsGameDate8IsNewDayERK21CJominiHistoricalDate", reinterpret_cast<void**>(&new_day)});
    symbols.push_back({"__ZN17NGamestateCounter10GetCounterERK9CPdxArrayI10CPdxAtomicIjEiEj", reinterpret_cast<void**>(&counter)});
    hook("__ZN15CCountryManager22UpdateCounterBasedDataEv", on_update, native_update);
    hook("__ZNK8CCountry14CalcLegitimacyEP7CString", on_calculate, native_calculate);
    hook("__ZNK17COnActionDataBase34TriggerPredefinedOnActionInstantlyE19EPredefinedOnActionR15CJominiTopScope", on_trigger, native_trigger);
    hook("__ZN4CPop7FirePopE28EFirePopRadicalizationEffect", on_fire, native_fire);
    hook("__ZN8CCountry14ToggleMonopolyERK13CBuildingTypeRK26CBuildingOwnershipIdentity", on_toggle, native_toggle);
    hook("__ZN8CCompany24ToggleOffChartersForTypeE19ECompanyCharterType", on_toggle_off, native_toggle_off);
}

void report() {
    log("legitimacy passes=%llu known=%llu calculated=%llu dropped=%llu checked=%llu mismatched=%llu", passes.load(), known.load(),
        calculated.load(), dropped.load(), checked.load(), mismatched.load());
    split.report("legitimacy");
}

} // namespace v3mac::legitimacy
