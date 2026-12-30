#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// How strong each interest group is in a state: every pop is asked for every type of group, how
// many of its people support it and what share of its strength that is. Most pops support a few
// groups only, but the game works out who may vote before it notices that nobody does here.
namespace v3mac::pop_strength {
namespace {

struct Strength {  // SPoliticalStrengthData
    std::int64_t total, loyal, radical;
    bool operator==(const Strength&) const = default;
};
using Aggregate = void (*)(const void* pop, Strength& sum, const void* group_type);
void* target;
Aggregate native;
const std::uint8_t* (*state_of)(const void* ref);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, declined, nobody, checked, mismatched;
Split split;

bool ours(const void* pop, Strength& sum, const void* group_type) {
    if (pops::without_politics(read<const void*>(pop, 0x10)) || !pops::valid(pop)) return true;
    const auto id = pops::id(pop);
    const auto columns = pops::Columns::current();
    if (!columns.has(id)) return false;
    const auto supporters = columns.supporters(id)[read<std::int32_t>(group_type, 8)];
    if (supporters < 1) {
        if (counting()) nobody.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    const auto size = columns.size(id);
    const auto people = fixed::wrap_add(size.workers, size.dependents);
    if (people < 0) return false;

    // CPop::CalcNumPoliticalParticipants
    const auto ratio = read<std::int64_t>(state_of(static_cast<const std::uint8_t*>(pop) + 0x40), 0xc88);
    const auto voting = std::min(fixed::rounded(fixed::mul(fixed::wrap_mul(size.dependents, fixed::kOne), ratio)), size.dependents);
    const auto participants = size.workers + std::max<std::int64_t>(voting, 0);
    if (participants < 1) return true;
    // CPop::GetPoliticalStrength
    const auto all = columns.strength(id);
    const auto strength = participants == supporters
        ? all : fixed::rounded(fixed::mul(fixed::div(supporters, participants), fixed::wrap_mul(all, fixed::kOne)));
    if (strength < 1) return true;

    sum.total += strength;
    if (!people) return true;
    const auto loyalty = read<std::int64_t>(pop, 0x38);  // negative: radicals
    const auto part = [&](std::int64_t of) { return of > 0 ? fixed::rounded(fixed::wrap_mul(fixed::div(of, people), strength)) : 0; };
    sum.radical += part(-loyalty);
    sum.loyal += part(loyalty);
    return true;
}

void on_aggregate(const void* pop, Strength& sum, const void* group_type) {
    if (!counting()) [[likely]] {
        if (!ours(pop, sum, group_type)) native(pop, sum, group_type);
        return;
    }
    calls.fetch_add(1, std::memory_order_relaxed);
    const auto replacement = [&] {
        if (ours(pop, sum, group_type)) return;
        declined.fetch_add(1, std::memory_order_relaxed);
        native(pop, sum, group_type);
    };
    if (Split::on()) return split.run(1, [&] { native(pop, sum, group_type); }, replacement);
    if (!shadow || ++turn % shadow) return replacement();
    Strength expected = sum;
    native(pop, expected, group_type);
    replacement();
    checked.fetch_add(1, std::memory_order_relaxed);
    if (expected != sum && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("pop_strength MISMATCH pop=%u native=%lld/%lld/%lld ours=%lld/%lld/%lld", pops::id(pop), expected.total, expected.loyal, expected.radical, sum.total,
            sum.loyal, sum.radical);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK7TPdxRefI6CStateE6LookupEv", reinterpret_cast<void**>(&state_of)});
    symbols.push_back({"__ZNK4CPop30AggregatePoliticalStrengthDataER22SPoliticalStrengthDataRK18CInterestGroupType", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_aggregate), reinterpret_cast<void**>(&native)});
}

void report() {
    log("pop_strength calls=%llu nobody=%llu declined=%llu checked=%llu mismatched=%llu", calls.load(), nobody.load(), declined.load(), checked.load(),
        mismatched.load());
    split.report("pop_strength");
}

} // namespace v3mac::pop_strength
