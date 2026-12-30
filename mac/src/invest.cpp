#include "features.hpp"
#include "frozen_memo.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <cstdlib>

// After every single private investment the AI scores all its candidate buildings again, in every
// state. Scoring only reads the game state, and these four queries do not depend on the building
// being scored, so one answer per scoring pass is enough.
//
// While the countries place their orders, more answers outlast the pass. What a building could
// produce, employ and be worth follows from modifiers, technology, prices and existing buildings,
// which stay until a building is added or sold. What is queued in a state stays until something else
// is queued in its region.
namespace v3mac::invest {
namespace {

using Score = void (*)(void*, int);
using Arable = int (*)(const void*, int);
using QueueTypes = int (*)(const void*, const void*);
using Journal = std::uint32_t (*)(const void*, const void*, const void*);
using Rights = bool (*)(const void*, std::uint32_t);
using Throughput = std::uint64_t (*)(const void* type, const void* state, const void* const* modifier, void* text);
using Employees = std::uint64_t (*)(const void* type, const void* state, int levels);
using Worth = std::uint64_t (*)(const void* type, const void* state);
using Monopoly = std::uint32_t (*)(const void* country, const void* type);
Score native_score;
Arable native_arable;
QueueTypes native_queue_types;
Journal native_journal;
Rights native_rights;
Throughput native_throughput;
Employees native_employees;
Worth native_worth, native_chance;
Monopoly native_monopoly;

Freeze freeze;
std::uint64_t shadow;
bool count;
std::atomic<std::uint64_t> passes, checked, mismatched;

template<unsigned Bits>
struct Query {
    const char* name;
    FrozenMemo<Bits> memo;
    std::atomic<std::uint64_t> hits{0}, misses{0};

    template<class Native>
    std::uint64_t operator()(std::uint64_t a, std::uint64_t b, Native native) { return in(freeze.period(), a, b, native); }

    template<class Native>
    std::uint64_t in(std::uint64_t number, std::uint64_t a, std::uint64_t b, Native native) {
        const auto period = static_cast<std::uint32_t>(number);
        if (!period) return native();
        bool hit;
        const std::uint64_t value = memo.get(period, a, b, hit, native);
        if (!count) return value;
        const auto n = (hit ? hits : misses).fetch_add(1, std::memory_order_relaxed);
        if (hit && shadow && n % shadow == 0) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (const std::uint64_t expected = native(); expected != value && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("invest MISMATCH %s native=%llu ours=%llu", name, expected, value);
        }
        return value;
    }
};
Query<14> arable{"arable", {}}, queue_types{"queue_types", {}};
Query<12> journal{"journal", {}}, rights{"rights", {}};
Query<15> arable_near{"arable+", {}}, queue_types_near{"queue_types+", {}}, throughput{"throughput", {}}, employees{"employees", {}},
    worth{"worth", {}}, chance{"chance", {}}, monopoly{"monopoly", {}};

std::uint64_t key(const void* p) { return reinterpret_cast<std::uint64_t>(p); }
std::uint64_t with(const void* p, std::uint64_t small) { return key(p) ^ small << 48; }  // addresses use 47 bits
std::uint64_t orders() { return freeze.period() ? order_memo::round() : 0; }
std::uint64_t values() { return freeze.period() ? order_memo::values() : 0; }

void on_score(void* ai, int mode) {
    if (multiplayer()) return native_score(ai, mode);
    passes.fetch_add(1, std::memory_order_relaxed);
    freeze.enter();
    native_score(ai, mode);
    freeze.leave();
}
int on_arable(const void* state, int kind) {
    if (const auto term = orders()) {
        const auto change = order_memo::change_near(state);
        return static_cast<int>(arable_near.in(term, static_cast<std::uint32_t>(kind) | change >> 16 << 32, with(state, change), [&] {
            return static_cast<std::uint32_t>(native_arable(state, kind)); }));
    }
    return static_cast<int>(arable(key(state), static_cast<std::uint32_t>(kind), [&] {
        return static_cast<std::uint32_t>(native_arable(state, kind)); }));
}
int on_queue_types(const void* queue, const void* state) {
    if (const auto term = orders()) {
        const auto change = order_memo::change_near(state);
        return static_cast<int>(queue_types_near.in(term, with(queue, change >> 16), with(state, change), [&] {
            return static_cast<std::uint32_t>(native_queue_types(queue, state)); }));
    }
    return static_cast<int>(queue_types(key(queue), key(state), [&] {
        return static_cast<std::uint32_t>(native_queue_types(queue, state)); }));
}
std::uint32_t on_journal(const void* manager, const void* country, const void* type) {
    // There is one manager, so the pair identifies the answer.
    return static_cast<std::uint32_t>(journal(key(country), key(type), [&] { return native_journal(manager, country, type); }));
}
bool on_rights(const void* country, std::uint32_t other) {
    return rights(key(country), other, [&] { return std::uint32_t{native_rights(country, other)}; }) != 0;
}

constexpr std::size_t kModifier = 0x17e8;  // of a state

std::uint64_t on_throughput(const void* type, const void* state, const void* const* modifier, void* text) {
    const auto native = [&] { return native_throughput(type, state, modifier, text); };
    return text || *modifier != read<const void*>(state, kModifier) ? native() : throughput.in(values(), key(type), key(state), native);
}
std::uint64_t on_employees(const void* type, const void* state, int levels) {
    const auto native = [&] { return native_employees(type, state, levels); };
    return static_cast<unsigned>(levels) > 0xffff ? native() : employees.in(values(), with(type, static_cast<unsigned>(levels)), key(state), native);
}
std::uint64_t on_worth(const void* type, const void* state) {
    return worth.in(values(), key(type), key(state), [&] { return native_worth(type, state); });
}
std::uint64_t on_chance(const void* type, const void* state) {
    return chance.in(values(), key(type), key(state), [&] { return native_chance(type, state); });
}
std::uint32_t on_monopoly(const void* country, const void* type) {
    return static_cast<std::uint32_t>(monopoly.in(values(), key(country), key(type), [&] { return std::uint64_t{native_monopoly(country, type)}; }));
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    static void* targets[10];
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    count = counting();
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN10CCountryAI39SetPotentialPrivateInvestmentPrioritiesE23ESpendingPriorityUpdate", on_score, native_score);
    hook("__ZNK6CState21CalcNumUsedArableLandE19EFreeArableLandCalc", on_arable, native_arable);
    hook("__ZNK18CConstructionQueue21CountNumBuildingTypesERK6CState", on_queue_types, native_queue_types);
    hook("__ZNK20CJournalEntryManager15GetJournalEntryERK8CCountryPK17CJournalEntryType", on_journal, native_journal);
    hook("__ZNK8CCountry19HasInvestmentRightsE7TPdxRefIS_E", on_rights, native_rights);
    hook("__ZN9CBuilding19CalcThroughputRatioERK13CBuildingTypeRK6CStateRK7CPdxPtrIKN15NJominiModifier15CObjectModifierEEP7CString", on_throughput, native_throughput);
    hook("__ZNK13CBuildingType30CalculateTotalMaxEmployeeCountERK6CStatei", on_employees, native_employees);
    hook("__ZNK13CBuildingType11CalcAIValueERK6CState", on_worth, native_worth);
    hook("__ZNK13CBuildingType24CalcSelfInvestmentChanceERK6CState", on_chance, native_chance);
    hook("__ZN9NMonopoly30FindForeignCompanyWithMonopolyERK8CCountryRK13CBuildingType", on_monopoly, native_monopoly);
}

void report() {
    const auto line = [](const auto& q) { log("invest %-12s hits=%llu misses=%llu", q.name, q.hits.load(), q.misses.load()); };
    log("invest passes=%llu checked=%llu mismatched=%llu", passes.load(), checked.load(), mismatched.load());
    line(arable), line(queue_types), line(journal), line(rights);
    line(arable_near), line(queue_types_near), line(throughput), line(employees), line(worth), line(chance), line(monopoly);
}

} // namespace v3mac::invest
