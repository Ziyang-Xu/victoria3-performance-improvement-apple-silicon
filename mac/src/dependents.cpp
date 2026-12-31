#include "dependents.hpp"
#include "features.hpp"
#include "pop_column.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <vector>

// When a small group of people is dissolved, or soldiers fall, those who depended on them are handed to
// other people of the state, chosen by chance and by size. For that the game goes through everybody there
// (670 in a late game) and looks up each suitable one in the tables three times. Here the same is done
// in two plain loops over columns; the random numbers and the handing over are left to the game.
namespace v3mac::dependents {
namespace {

using I = fixed::I;
struct Place { std::uint64_t position; const void *file, *function; };  // std::source_location
struct Lists { const PopList* data; std::int32_t capacity, count; };
using Distribute = I (*)(void* state, I amount, const void* filters);
Distribute target, native;
const Lists& (*pops_by_type)(const void* manager, const void* state);
void* (*game_state)();
const void* (*pop_manager)(const void* state);
std::int32_t (*random_integer)(void* generator, const Place& place);
I (*random_fixed)(void* generator, I from, I to, const Place& place);
std::int32_t (*choose)(std::int32_t count, const I* weights, std::int32_t random);
void (*add_dependents)(void* pop, I count);
const I* (*size_of)(const void* pop);  // working people, dependents

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, seen, suitable, checked, mismatched;
Split split;

struct Filters {
    std::uint32_t culture;
    const void* faith;
    const I* shares;           // by strata
    const void* condition;     // a std::function, or nullptr
    bool or_anybody, until_done;
};
Filters filters_at(const void* f) {
    return {read<std::uint32_t>(f, 0), read<const void*>(f, 8), read<const I*>(f, 0x10), read<const void*>(f, 0x60), read<std::uint8_t>(f, 0x68) == 1, read<std::uint8_t>(f, 0x69) != 0};
}

struct Work {
    std::vector<char*> people;
    std::vector<std::uint32_t> numbers;
    std::vector<I> weights, left, given;
    std::size_t count = 0;
};

void* generator() { return at<void*>(0x106c4d790); }
std::uint32_t& drawn() { return *reinterpret_cast<std::uint32_t*>(read<char*>(read<const void*>(generator(), 0x20), 0) + 8); }  // so far

const Lists& lists_of(const void* state) { return pops_by_type(pop_manager(game_state()), state); }

constexpr std::uint32_t kStates = 1 << 13, kTypes = 24;
PopColumn* columns[kStates][kTypes];
PopColumn** column_of(const void* state, std::int32_t type) {
    const auto index = read<std::uint32_t>(state, 8) & 0xffffff;
    return index < kStates && static_cast<std::uint32_t>(type) < kTypes ? &columns[index][type] : nullptr;
}

using Join = void* (*)(void* manager, void* pop, const void* state, const void* type);
void* join_at;
Join native_join;
void* on_join(void* manager, void* pop, const void* state, const void* type) {
    if (auto** const column = column_of(state, read<std::int32_t>(type, 8)); column && *column) (*column)->forget(pop);
    return native_join(manager, pop, state, type);
}

template<class Visit> void each_list(const void* state, const Lists& lists, Visit visit) {
    static thread_local PopColumn spare;  // for a state or a type with an unusual number
    for (std::int32_t type = 0; type < lists.count; ++type) {
        if (!lists.data[type].count) continue;
        auto** const column = column_of(state, type);
        if (column && !*column) *column = new PopColumn;
        if (!column) spare = {};
        auto& known = column ? **column : spare;
        known.match(lists.data[type]);
        visit(known);
    }
}

void everybody(const void* state, const Lists& lists, Work& w) {
    w.count = 0;
    each_list(state, lists, [&](const PopColumn& column) {
        std::copy_n(column.pops(), column.size(), w.people.data() + w.count);
        std::copy_n(column.numbers(), column.size(), w.numbers.data() + w.count);
        w.count += column.size();
    });
}

void find_people(const void* state, const Filters& f, Work& w) {
    const auto& lists = lists_of(state);
    std::size_t total = 0;
    for (std::int32_t n = 0; n < lists.count; ++n) total += static_cast<std::size_t>(lists.data[n].count);
    if (w.people.size() < total + 1) w.people.resize(total + 1), w.numbers.resize(total + 1);
    if (f.culture == ~0u && !f.faith && !f.condition) everybody(state, lists, w);
    else {
        char** const people = w.people.data();
        auto* const numbers = w.numbers.data();
        std::size_t found = 0;
        const bool only_culture = !f.faith && !f.condition;
        each_list(state, lists, [&](const PopColumn& column) {
            const auto *const pops = column.pops();
            const auto *const cultures = column.cultures(), *const all = column.numbers();
            const auto count = column.size();
            if (only_culture) {
                for (std::size_t i = 0; i < count; ++i) people[found] = pops[i], numbers[found] = all[i], found += cultures[i] == f.culture;
                return;
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (f.culture != ~0u && cultures[i] != f.culture) continue;
                if (f.faith && read<const void*>(pops[i], 0x18) != f.faith) continue;
                if (f.condition && !read<bool (*)(const void*, const void*)>(read<const void*>(f.condition, 0), 0x30)(f.condition, pops[i])) continue;
                people[found] = pops[i], numbers[found++] = all[i];
            }
        });
        w.count = found;
        if (!found && f.or_anybody) everybody(state, lists, w);
    }
    if (counting()) seen.fetch_add(total, std::memory_order_relaxed), suitable.fetch_add(w.count, std::memory_order_relaxed);
}

// The weights; returns how many people there are.
I weigh(const Filters& f, Work& w) {
    const auto* const table = *at<const char* const*>(0x106c66d90);
    const auto* const used = read<const std::uint64_t*>(table, 0);
    const auto limit = read<std::uint64_t>(table, 8);
    const auto* const sizes = read<const char* const*>(table, 0xd8);
    const auto* const classes = read<const char* const* const*>(table, 0x120);
    if (w.weights.size() < w.count) w.weights.resize(w.count), w.left.resize(w.count), w.given.resize(w.count);
    I total = 0;
    for (std::size_t i = 0; i < w.count; ++i) {
        const auto id = w.numbers[i];
        const std::uint32_t index = id & 0xffffff, page = id >> 10 & 0x3fff, entry = id & 0x3ff;
        w.weights[i] = 0;
        if (index >= limit || !(used[index / 64] >> index % 64 & 1) || !sizes[page]) continue;
        const char* const size = sizes[page] + entry * 16;
        const I workforce = read<I>(size, 0);
        w.weights[i] = classes[page] ? weight(f.shares[read<std::int32_t>(classes[page][entry], 0xe8)], workforce) : workforce * fixed::kOne;
        total += workforce + read<I>(size, 8);
    }
    return total;
}

I ours(void* state, I amount, const void* filters, bool apply, Work& w) {
    const auto f = filters_at(filters);
    find_people(state, f, w);
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    if (!w.count) return amount;
    if (weigh(f, w) < 1) return amount;
    const Place first{*at<const std::uint64_t*>(0x105eb2ef0), at<const void*>(0x105c15e38), at<const void*>(0x105c17420)};
    const Place second{*at<const std::uint64_t*>(0x105eb2ef8), first.file, first.function};
    const auto count = static_cast<std::int32_t>(w.count);
    for (;;) {
        std::copy_n(w.weights.data(), w.count, w.left.data());
        std::fill_n(w.given.data(), w.count, 0);
        auto rest = amount;
        for (auto tries = count; rest >= 1 && tries >= 1; --tries) {
            const auto i = choose(count, w.left.data(), random_integer(generator(), first));
            const auto factor = random_fixed(generator(), *at<const I*>(0x106ddd6a8), *at<const I*>(0x106ddd6c0), second);
            const auto part = portion(size_of(w.people[static_cast<std::size_t>(i)])[0], factor, *at<const I*>(0x106ddd6d8), rest);
            w.given[static_cast<std::size_t>(i)] += part;
            w.left[static_cast<std::size_t>(i)] = 0;
            rest -= part;
        }
        for (std::size_t i = 0; apply && i < w.count; ++i)
            if (w.given[i] >= 1) add_dependents(w.people[i], w.given[i]);
        const auto over = rest == amount ? 0 : rest;
        if (over < 1) return over;
        amount = rest;
        if (!f.until_done || !apply) return rest;  // a trial ends here: the next round needs what this one changed
    }
}

I dependents_of(const char* pop) { return size_of(pop)[1]; }

// A trial of ours, then the game's own; both must draw the same numbers and give the same people the same.
I compare(void* state, I amount, const void* filters) {
    static thread_local Work w;
    static thread_local std::vector<I> before;
    const auto start = drawn();
    const auto result = ours(state, amount, filters, false, w);
    const auto end = drawn();
    drawn() = start;
    before.resize(w.count);
    for (std::size_t i = 0; i < w.count; ++i) before[i] = dependents_of(w.people[i]);
    const auto theirs = native(state, amount, filters);
    checked.fetch_add(1, std::memory_order_relaxed);
    if (end != start && filters_at(filters).until_done && result >= 1) return theirs;  // more than one round
    bool same = theirs == result && drawn() == end;
    for (std::size_t i = 0; same && end != start && i < w.count; ++i) same = dependents_of(w.people[i]) - before[i] == w.given[i];
    if (!same && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("dependents MISMATCH result native=%lld ours=%lld drawn native=%u ours=%u", theirs, result, drawn() - start, end - start);
    return theirs;
}

I on_distribute(void* state, I amount, const void* filters) {
    static thread_local Work work;
    if (multiplayer()) return native(state, amount, filters);
    if (shadow && counting()) return compare(state, amount, filters);
    if (!Split::on()) return ours(state, amount, filters, true, work);
    I result = 0;
    split.run(1, [&] { result = native(state, amount, filters); }, [&] { result = ours(state, amount, filters, true, work); });
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK11CPopManager18GetStatePopsByTypeERK6CState", pops_by_type);
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZNK10CGameState13GetPopManagerEv", pop_manager);
    want("__ZN7NRandom13CGlobalRandom10GetIntegerERKN6PdxStd15source_locationE", random_integer);
    want("__ZN7NRandom13CGlobalRandom13GetFixedPointE11CFixedPointS1_RKN6PdxStd15source_locationE", random_fixed);
    want("__Z30GetWeightedRandomAlwaysSuccessiPK11CFixedPointi", choose);
    want("__ZN4CPop13AddDependentsEx", add_dependents);
    want("__ZNK4CPop14LookupSizeDataEv", size_of);
    want("__ZN6CState20DistributeDependentsEx28SDistributeDependentsFilters", target);
    want("__ZN11CPopManager11AddToLookupER4CPopRK6CStateRK8CPopType", join_at);
    hooks.push_back({&join_at, reinterpret_cast<void*>(on_join), reinterpret_cast<void**>(&native_join)});
    hooks.push_back({&target, reinterpret_cast<void*>(on_distribute), reinterpret_cast<void**>(&native)});
}

void report() {
    log("dependents calls=%llu people=%llu suitable=%llu checked=%llu mismatched=%llu", calls.load(), seen.load(), suitable.load(), checked.load(), mismatched.load());
    split.report("dependents");
}

} // namespace v3mac::dependents
