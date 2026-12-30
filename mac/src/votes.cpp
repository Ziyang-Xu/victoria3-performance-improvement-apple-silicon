#include "features.hpp"
#include "modifier_table.hpp"
#include "objects.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// How many votes a party gets: every pop of its interest groups is asked how much its votes weigh.
// The answer is short arithmetic, but the game builds an explanation around it with seven strings that
// nobody reads, and reads the laws of the country again for every pop. All parties are counted at the
// same time, so the largest party of one country decides how long that takes.
namespace v3mac::votes {
namespace {

using Power = std::int64_t (*)(const void* pop, std::int64_t people, void* explanation);
using Count = void (*)(const void* manager, const void* party, std::int64_t& power, std::int64_t& people);
void* power_at;
void* count_at;
Power native_power;
Count native_count;
using Lookup = const std::uint8_t* (*)(const std::uint32_t* ref);
Lookup state_of, country_of, group_of, pop_of;
const void* const* (*pop_types)(void* resource);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
thread_local bool only_native = false;
std::atomic<std::uint64_t> pops_asked, declined, checked, mismatched, parties, pops_counted, parties_checked;
Split split, split_count;

std::int64_t whole(std::int64_t x) { return x / fixed::kOne * fixed::kOne; }
std::uint16_t type_at(std::uintptr_t address) { return *at<const std::uint16_t*>(address); }

struct Status {
    bool votes;
    std::int64_t multiplier;
};

struct Country {  // what its laws say
    ModifierTable modifiers;
    std::int64_t base, for_literacy, multiplier;
    std::int32_t least_wealth;

    explicit Country(const std::uint8_t* country)
        : modifiers(ModifierTable::of_object(read<const void*>(country, 0x8f8))), base(whole(get(0x106c73da4))), for_literacy(whole(get(0x106c689d8))),
          multiplier(if_known(type_at(0x106c689da))), least_wealth(static_cast<std::int32_t>(get(0x106c73da8) / fixed::kOne)) {}

    std::int64_t get(std::uintptr_t type) const { return modifiers[ModifierKey(type_at(type))]; }
    std::int64_t if_known(std::uint16_t type) const { return type == 0xffff ? 0 : modifiers[ModifierKey(type)]; }
    Status status(const void* of_pop) const {
        const auto* types = read<const void*>(of_pop, 0x60);
        return {modifiers[ModifierKey(read<std::uint16_t>(types, 0x10))] >= 1, fixed::wrap_add(multiplier, if_known(read<std::uint16_t>(types, 0xe)))};
    }
    std::int64_t work(const void* types, const void* pop_type) const {  // CPopType::GetModifierType
        return whole(modifiers[ModifierKey(read<const std::uint16_t*>(types, 0xfd8)[read<std::int32_t>(pop_type, 8) * 19 + 4])]);
    }
};

// CPop::CalcLiteracyRate and what CValueCalculator makes of the entries.
std::int64_t weight(const Country& country, const Status& status, std::int64_t work, std::int64_t literate, std::int64_t workers, std::int64_t in_state,
                    std::int64_t people) {
    const auto literacy = workers < 1 ? 0 : fixed::div(literate, workers);
    const auto sum = fixed::wrap_add(fixed::wrap_add(country.base, work), whole(fixed::mul(literacy, country.for_literacy)));
    const auto factor = status.multiplier < -fixed::kOne ? 0 : fixed::wrap_add(status.multiplier, fixed::kOne);
    auto each = fixed::mul(sum, factor);
    if (!each && sum && factor) each = sum >= 1 ? 1 : -1;
    auto times = fixed::mul(fixed::kOne, fixed::wrap_mul(people, fixed::kOne));
    if (in_state < fixed::kOne) times = fixed::mul(times, in_state);
    return fixed::mul(times, each) / fixed::kOne;
}

// False if only the game can do it.
bool power(const void* pop, std::int64_t people, std::int64_t& result) {
    result = 0;
    if (!pops::valid(pop)) return true;
    const auto* state = state_of(reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(pop) + 0x40));
    const auto in_state = read<std::int64_t>(state, 0x1160);
    if (!in_state) return true;
    const auto id = pops::id(pop);
    const auto columns = pops::Columns::current();
    const void* types = *pop_types(at<void*>(0x106c54008));
    if (!types || !columns.has(id)) return false;
    const Country country(country_of(reinterpret_cast<const std::uint32_t*>(state + 0xe68)));
    if (country.least_wealth >= 1 && read<std::int32_t>(pop, 0x50) < country.least_wealth) return true;
    const auto status = country.status(columns.status(id));
    if (!status.votes) return true;
    result = weight(country, status, country.work(types, read<const void*>(pop, 0x10)), read<std::int64_t>(pop, 0x30), columns.size(id).workers, in_state, people);
    return true;
}

// The few different values of something that many pops share.
template<class Value, int kSize>
class Few {
    struct Entry { const void* key; Value value; } entries_[kSize];
    int count_ = 0;

public:
    template<class Make>
    const Value& get(const void* key, Make&& make) {
        for (int i = 0; i < count_; ++i)
            if (entries_[i].key == key) return entries_[i].value;
        auto& entry = entries_[count_ < kSize ? count_++ : kSize - 1];
        entry = {key, make()};
        return entry.value;
    }
};

struct State { std::uint32_t reference, country; std::int64_t votes; };

// Pops and their numbers lie all over memory. A batch of them is fetched before anything is
// calculated, so that the waits for memory overlap.
constexpr int kBatch = 32;

bool count(const void* party, std::int64_t& power, std::int64_t& people, std::uint64_t& seen) {
    const void* types = *pop_types(at<void*>(0x106c54008));
    if (!types) return false;
    const auto columns = pops::Columns::current();
    const Objects all(Objects::kPops);
    const auto* groups = read<const std::uint32_t*>(party, 0x30);
    for (int g = 0, end = read<std::int32_t>(party, 0x3c); g < end; ++g) {
        const auto* group = group_of(groups + g);
        const int members = read<std::int32_t>(group, 0x1bc);
        if (!members) continue;
        const auto* ids = read<const std::uint32_t*>(group, 0x1b0);
        const auto home = read<std::uint32_t>(group, 0xac);
        const Country country(country_of(&home));
        const auto kind = read<std::int32_t>(read<const void*>(group, 0xd8), 8);
        Few<Status, 16> statuses;
        Few<std::int64_t, 32> works;
        State states[64];
        for (auto& state : states) state = {0xffffffff, 0xffffffff, 0};
        seen += static_cast<std::uint64_t>(members);
        for (int first = 0; first < members; first += kBatch) {
            const std::uint32_t* batch = ids + first;
            const int n = std::min(kBatch, members - first);
            const std::uint8_t* pop[kBatch];
            for (int i = 0; i < n; ++i) all.fetch(batch[i]);
            for (int i = 0; i < n; ++i) {
                pop[i] = all.get(batch[i]);
                if (!pop[i]) pop[i] = pop_of(batch + i);
                __builtin_prefetch(pop[i]);
                __builtin_prefetch(pop[i] + 0x50);
                if (!columns.has(batch[i])) continue;
                __builtin_prefetch(columns.cell(0x78, 0x68, batch[i]));
                __builtin_prefetch(columns.cell(0xd8, 16, batch[i]));
                __builtin_prefetch(columns.cell(0x108, 16, batch[i]));
            }
            for (int i = 0; i < n; ++i)
                if (columns.has(batch[i])) __builtin_prefetch(columns.supporters(batch[i]) + kind);
            for (int i = 0; i < n; ++i) {
                if (!pops::valid(pop[i])) continue;
                const auto reference = read<std::uint32_t>(pop[i], 0x40);
                auto& state = states[reference & 63];
                if (state.reference != reference || reference == 0xffffffff) {
                    const auto* at_state = state_of(&reference);
                    state = {reference, read<std::uint32_t>(at_state, 0xe68), read<std::int64_t>(at_state, 0x1160)};
                }
                if (state.country != home || !state.votes) continue;
                const auto id = pops::id(pop[i]);
                if (!columns.has(id)) return false;
                const void* pop_type = read<const void*>(pop[i], 0x10);
                const auto supporters = columns.supporters(id)[kind];
                if (!supporters || (supporters > 0 && pops::without_politics(pop_type))) continue;
                if (country.least_wealth >= 1 && read<std::int32_t>(pop[i], 0x50) < country.least_wealth) continue;
                const void* of_pop = columns.status(id);
                const auto& status = statuses.get(of_pop, [&] { return country.status(of_pop); });
                if (!status.votes) continue;
                const auto work = works.get(pop_type, [&] { return country.work(types, pop_type); });
                const auto votes = weight(country, status, work, read<std::int64_t>(pop[i], 0x30), columns.size(id).workers, state.votes, supporters);
                if (votes < 1) continue;
                power = fixed::wrap_add(power, votes);
                people = fixed::wrap_add(people, supporters);
            }
        }
    }
    return true;
}

std::int64_t on_power(const void* pop, std::int64_t people, void* explanation) {
    if (explanation || only_native) return native_power(pop, people, explanation);
    std::int64_t result;
    if (!counting()) [[likely]] return power(pop, people, result) ? result : native_power(pop, people, nullptr);
    pops_asked.fetch_add(1, std::memory_order_relaxed);
    const auto replacement = [&] {
        if (power(pop, people, result)) return;
        declined.fetch_add(1, std::memory_order_relaxed);
        result = native_power(pop, people, nullptr);
    };
    if (Split::on()) {
        split.run(1, [&] { result = native_power(pop, people, nullptr); }, replacement);
        return result;
    }
    replacement();
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_power(pop, people, nullptr); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("votes MISMATCH pop=%u people=%lld native=%lld ours=%lld", pops::id(pop), people, expected, result);
    }
    return result;
}

void on_count(const void* manager, const void* party, std::int64_t& power, std::int64_t& people) {
    std::uint64_t seen = 0;
    const auto native = [&] {
        only_native = true;
        native_count(manager, party, power, people);
        only_native = false;
    };
    const auto replacement = [&] {
        power = people = 0;
        if (!count(party, power, people, seen)) native_count(manager, party, power, people);
    };
    if (!counting()) [[likely]] return replacement();
    parties.fetch_add(1, std::memory_order_relaxed);
    if (Split::on()) return split_count.both(1, native, replacement);
    replacement();
    pops_counted.fetch_add(seen, std::memory_order_relaxed);
    if (!shadow) return;
    const auto ours_power = power, ours_people = people;
    native();
    parties_checked.fetch_add(1, std::memory_order_relaxed);
    if ((power != ours_power || people != ours_people) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("votes MISMATCH party native=%lld/%lld ours=%lld/%lld", power, people, ours_power, ours_people);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI6CStateE6LookupEv", state_of);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", country_of);
    want("__ZNK7TPdxRefI14CInterestGroupE6LookupEv", group_of);
    want("__ZNK7TPdxRefI4CPopE6LookupEv", pop_of);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI16CPopTypeDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_", pop_types);
    symbols.push_back({"__ZNK4CPop15CalcVotingPowerExP7CString", &power_at});
    symbols.push_back({"__ZNK16CElectionManager21CalculateVoteCountForERK6CPartyRxS3_", &count_at});
    hooks.push_back({&power_at, reinterpret_cast<void*>(on_power), reinterpret_cast<void**>(&native_power)});
    hooks.push_back({&count_at, reinterpret_cast<void*>(on_count), reinterpret_cast<void**>(&native_count)});
}

void report() {
    log("votes pops=%llu declined=%llu checked=%llu parties=%llu members=%llu parties_checked=%llu mismatched=%llu", pops_asked.load(), declined.load(), checked.load(),
        parties.load(), pops_counted.load(), parties_checked.load(), mismatched.load());
    split.report("votes");
    split_count.report("votes parties");
}

} // namespace v3mac::votes
