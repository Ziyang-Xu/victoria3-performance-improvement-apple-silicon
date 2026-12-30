#include "features.hpp"
#include "goods_pool.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// How strong each interest group is in a state: every pop is asked for every type of group, how
// many of its people support it and what share of its strength that is. Most pops support a few
// groups only, but the game works out who may vote before it notices that nobody does here.
// Most of the remaining time went into waiting for memory, one pop after the other. So the weekly
// update of all states fetches the numbers of a batch of pops before it calculates.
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

struct Voters {  // what does not depend on the interest group
    std::int64_t people, participants, strength, loyalty;
};
// False if only the game can do it.
bool voters(const void* pop, const pops::Columns& columns, std::int64_t ratio, Voters& result) {
    const auto id = pops::id(pop);
    const auto size = columns.size(id);
    result.people = fixed::wrap_add(size.workers, size.dependents);
    if (result.people < 0) return false;
    // CPop::CalcNumPoliticalParticipants
    const auto voting = std::min(fixed::rounded(fixed::mul(fixed::wrap_mul(size.dependents, fixed::kOne), ratio)), size.dependents);
    result.participants = size.workers + std::max<std::int64_t>(voting, 0);
    result.strength = columns.strength(id);
    result.loyalty = read<std::int64_t>(pop, 0x38);  // negative: radicals
    return true;
}
void add(Strength& sum, const Voters& pop, std::int64_t supporters) {
    if (pop.participants < 1) return;
    // CPop::GetPoliticalStrength
    const auto strength = pop.participants == supporters
        ? pop.strength : fixed::rounded(fixed::mul(fixed::div(supporters, pop.participants), fixed::wrap_mul(pop.strength, fixed::kOne)));
    if (strength < 1) return;
    sum.total += strength;
    if (!pop.people) return;
    const auto part = [&](std::int64_t of) { return of > 0 ? fixed::rounded(fixed::wrap_mul(fixed::div(of, pop.people), strength)) : 0; };
    sum.radical += part(-pop.loyalty);
    sum.loyal += part(pop.loyalty);
}

constexpr std::size_t kState = 0x40, kRatio = 0xc88;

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
    Voters all;
    if (!voters(pop, columns, read<std::int64_t>(state_of(static_cast<const std::uint8_t*>(pop) + kState), kRatio), all)) return false;
    add(sum, all, supporters);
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

template<class T>
struct Array {  // CPdxArray<T, int>
    T* data;
    std::int32_t capacity, count;
    goods_pool::Allocator* allocator;
};
struct Range { std::int32_t begin, end; };
struct Job {  // what the task of a thread has captured
    void* vtable;
    const void* task;
    const Array<const void*>* states;
    const Array<const void*>* types;
    std::int32_t type_count;
};
using RunJob = void (*)(const Job* job, void* context, const Range& range, const bool& last);
void* run_at;
RunJob native_run;
const Array<Array<const void*>>& (*pops_by_type)(const void* state);
std::atomic<std::uint64_t> states_seen, states_checked;
Split split_states;

constexpr int kBatch = 32;
constexpr int kTypes = 32;

void sum_state(const void* state, const Array<const void*>& types, Strength* sums) {
    const auto columns = pops::Columns::current();
    const auto& kinds = pops_by_type(state);
    int place[kTypes];
    for (int t = 0; t < types.count; ++t) place[t] = read<std::int32_t>(types.data[t], 8);
    const auto own = read<std::uint32_t>(state, 8);
    const auto ratio = read<std::int64_t>(state, kRatio);
    for (int kind = 0; kind < kinds.count; ++kind) {
        const auto& all = kinds.data[kind];
        for (int first = 0; first < all.count; first += kBatch) {
            const void* const* pop = all.data + first;
            const int n = std::min(kBatch, all.count - first);
            bool known[kBatch];
            for (int i = 0; i < n; ++i) __builtin_prefetch(pop[i]);
            for (int i = 0; i < n; ++i) {
                const auto id = pops::id(pop[i]);
                if (!(known[i] = pops::valid(pop[i]) && columns.has(id))) continue;
                __builtin_prefetch(columns.cell(0x78, 0x68, id));
                __builtin_prefetch(columns.cell(0xd8, 16, id));
                __builtin_prefetch(columns.cell(0xf0, 8, id));
            }
            for (int i = 0; i < n; ++i) {
                if (!known[i]) continue;
                const auto* supporters = columns.supporters(pops::id(pop[i]));
                __builtin_prefetch(supporters);
                __builtin_prefetch(supporters + 8);
            }
            for (int i = 0; i < n; ++i) {
                if (pops::without_politics(read<const void*>(pop[i], 0x10))) continue;
                Voters voter;
                if (!known[i] || read<std::uint32_t>(pop[i], kState) != own || !voters(pop[i], columns, ratio, voter)) {
                    for (int t = 0; t < types.count; ++t) native(pop[i], sums[t], types.data[t]);
                    continue;
                }
                const auto* supporters = columns.supporters(pops::id(pop[i]));
                for (int t = 0; t < types.count; ++t)
                    if (const auto s = supporters[place[t]]; s >= 1) add(sums[t], voter, s);
            }
        }
    }
}

void sum_natively(const void* state, const Array<const void*>& types, Strength* sums) {
    const auto& kinds = pops_by_type(state);
    for (int kind = 0; kind < kinds.count; ++kind)
        for (int i = 0; i < kinds.data[kind].count; ++i)
            if (const void* pop = kinds.data[kind].data[i]; !pops::without_politics(read<const void*>(pop, 0x10)))
                for (int t = 0; t < types.count; ++t) native(pop, sums[t], types.data[t]);
}

void check_state(const void* state, const Array<const void*>& types, const Strength* sums) {
    Strength expected[kTypes] = {};
    sum_natively(state, types, expected);
    states_checked.fetch_add(1, std::memory_order_relaxed);
    for (int t = 0; t < types.count; ++t)
        if (!(expected[t] == sums[t]) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("pop_strength MISMATCH state=%u type=%d native=%lld ours=%lld", read<std::uint32_t>(state, 8), t, expected[t].total, sums[t].total);
}

// CTickTask_UpdateInterestGroupPoliticalStrength: the sums of some states. The last range also
// starts the next step, which is left to the game.
void on_run(const Job* job, void* context, const Range& range, const bool& last) {
    if (job->type_count < 1 || job->type_count > kTypes || job->type_count != job->types->count) return native_run(job, context, range, last);
    const auto bytes = static_cast<std::size_t>(job->type_count) * sizeof(Strength);
    for (int i = range.begin; i < range.end; ++i) {
        const void* state = job->states->data[i];
        auto& sums = read<Array<Strength>*>(job->task, 0x10)[read<std::uint32_t>(state, 8) & 0xffffff];
        if (sums.capacity < job->type_count) {
            auto* data = static_cast<Strength*>(sums.allocator->allocate(bytes, 8));
            sums.allocator->release(sums.data);
            sums.data = data;
            sums.capacity = job->type_count;
        }
        sums.count = job->type_count;
        std::fill_n(sums.data, job->type_count, Strength{});
        if (counting() && Split::on()) {
            split_states.run(1, [&] { sum_natively(state, *job->types, sums.data); }, [&] { sum_state(state, *job->types, sums.data); });
            continue;
        }
        sum_state(state, *job->types, sums.data);
        if (!counting()) continue;
        const auto n = states_seen.fetch_add(1, std::memory_order_relaxed);
        if (shadow && n % shadow == 0) check_state(state, *job->types, sums.data);
    }
    const Range none{range.end, range.end};
    if (last) native_run(job, context, none, last);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK7TPdxRefI6CStateE6LookupEv", reinterpret_cast<void**>(&state_of)});
    symbols.push_back({"__ZNK4CPop30AggregatePoliticalStrengthDataER22SPoliticalStrengthDataRK18CInterestGroupType", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_aggregate), reinterpret_cast<void**>(&native)});
    symbols.push_back({"__ZNK6CState13GetPopsByTypeEv", reinterpret_cast<void**>(&pops_by_type)});
    symbols.push_back({"__ZNSt3__110__function6__funcIZN12_GLOBAL__N_146CTickTask_UpdateInterestGroupPoliticalStrength7PrepareER31CJominiTickTaskExecutionContextEUlS5_RK9CPdxRangeI20CPdxCountingIteratorS7_NS_26random_access_iterator_tagEEbE_NS_9allocatorISC_EEFvS5_SB_bEEclES5_SB_Ob", &run_at});
    hooks.push_back({&run_at, reinterpret_cast<void*>(on_run), reinterpret_cast<void**>(&native_run)});
}

void report() {
    log("pop_strength calls=%llu nobody=%llu declined=%llu checked=%llu states=%llu states_checked=%llu mismatched=%llu", calls.load(), nobody.load(),
        declined.load(), checked.load(), states_seen.load(), states_checked.load(), mismatched.load());
    split.report("pop_strength");
    split_states.report("pop_strength states");
}

} // namespace v3mac::pop_strength
