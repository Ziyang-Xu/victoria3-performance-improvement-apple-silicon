#include "dependents.hpp"
#include "features.hpp"
#include "pop_crowd.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <vector>

// When a small group of people is dissolved, or soldiers fall, those who depended on them are handed to
// other people of the state, chosen by chance and by size. For that the game goes through everybody there
// (670 in a late game) and looks up each suitable one in the tables three times. Here the same is done
// in one plain loop; the random numbers and the handing over are left to the game.
//
// Nearly all of the time goes into waiting for memory. Mostly people of one culture are wanted, after
// a battle many times in a row in the same state. For them the pops of a state stand in one block, sorted
// by culture. Beside each pop stand its working people and strata. The game writes these in three places
// after a pop is made; there the pop is marked, and whoever comes to it next reads them again. What does
// not fit is done the first way, in two loops: the people from columns, then their weights from the tables.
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
std::atomic<std::uint64_t> calls, seen, suitable, in_block, blocks, read_anew, checked, mismatched;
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
// Whether a list is still like its column is seen without going through it: a pop that leaves makes it
// shorter, and pops only join in one function, where that is noted. (Leaving cannot be noted as well: the
// function for it is there, but the compiler has put a copy of it into those that use it.)
struct Known { std::uint32_t joined = 0, people = 0, counts[kTypes] = {}; } known[kStates];  // joined: one bit for each type
PopColumn** column_of(const void* state, std::int32_t type) {
    const auto index = read<std::uint32_t>(state, 8) & 0xffffff;
    return index < kStates && static_cast<std::uint32_t>(type) < kTypes ? &columns[index][type] : nullptr;
}

PopMarks marks;
using Join = void* (*)(void* manager, void* pop, const void* state, const void* type);
void* join_at;
Join native_join;
void* on_join(void* manager, void* pop, const void* state, const void* type) {
    marks.set(read<std::uint32_t>(pop, 8));
    const auto kind = read<std::int32_t>(type, 8);
    if (auto** const column = column_of(state, kind)) {
        known[read<std::uint32_t>(state, 8) & 0xffffff].joined |= 1u << kind;
        if (*column) (*column)->joins();
    }
    return native_join(manager, pop, state, type);
}

template<class Visit> void each_list(const void* state, const Lists& lists, Visit visit) {
    static thread_local PopColumn spare;  // for a state or a type with an unusual number
    for (std::int32_t type = 0; type < lists.count; ++type) {
        if (!lists.data[type].count) continue;
        auto** const column = column_of(state, type);
        if (column && !*column) *column = new PopColumn;
        if (!column) spare = {};
        auto& own = column ? **column : spare;
        own.match(lists.data[type]);
        visit(own);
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

PopCrowd* crowds[kStates];
using UpdateSize = void (*)(void* pop, const void* size, I change);
using SetTotal = void (*)(void* pop, I size);
using UpdateClass = void (*)(void* pop);
void *update_size_at, *set_total_at, *update_class_at;
UpdateSize native_update_size;
SetTotal native_set_total;
UpdateClass native_update_class;
void on_update_size(void* pop, const void* size, I change) { native_update_size(pop, size, change), marks.set(read<std::uint32_t>(pop, 8)); }
void on_set_total(void* pop, I size) { native_set_total(pop, size), marks.set(read<std::uint32_t>(pop, 8)); }
void on_update_class(void* pop) { native_update_class(pop), marks.set(read<std::uint32_t>(pop, 8)); }

// People and weights at once. The word of a pop: its working people, 7 bits for the strata, one that says
// that this is known. False if only the other way will do.
constexpr std::int32_t kNoStrata = 3;  // of a pop without a class
const PopList& list_of(const Lists& lists, std::uint32_t type) {
    static const PopList none{};
    return static_cast<std::int32_t>(type) < lists.count ? lists.data[type] : none;
}
bool find_and_weigh(const void* state, const Filters& f, Work& w) {
    const auto index = read<std::uint32_t>(state, 8) & 0xffffff;
    const auto& lists = lists_of(state);
    if (index >= kStates || lists.count > static_cast<std::int32_t>(kTypes)) return false;
    auto& own = columns[index];
    auto& here = known[index];
    bool other = false;
    for (std::uint32_t type = 0; type < kTypes; ++type) {
        const auto& list = list_of(lists, type);
        const auto count = static_cast<std::uint32_t>(list.count);
        if (count == here.counts[type] && !(here.joined >> type & 1)) {
            if (shadow && counting() && count && !own[type]->matches(list) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("dependents MISMATCH list of type %u changed unseen", type);
            continue;
        }
        if (!own[type]) own[type] = new PopColumn;
        own[type]->match(list);
        here.people += count - here.counts[type];
        here.counts[type] = count;
        other = true;
    }
    here.joined = 0;
    if (other && crowds[index]) crowds[index]->forget();
    const std::size_t most = here.people;
    if (w.people.size() < most) w.people.resize(most), w.numbers.resize(most);
    if (w.weights.size() < most) w.weights.resize(most), w.left.resize(most), w.given.resize(most);
    const auto* const table = *at<const char* const*>(0x106c66d90);
    const auto* const used = read<const std::uint64_t*>(table, 0);
    const auto limit = read<std::uint64_t>(table, 8);
    const auto* const sizes = read<const char* const*>(table, 0xd8);
    const auto* const classes = read<const char* const* const*>(table, 0x120);
    char** const people = w.people.data();
    I* const weights = w.weights.data();
    std::size_t found = 0;
    std::uint64_t reads = 0;
    I workers = 0;
    bool odd = false;  // data that is not as expected
    const auto take = [&](char* pop, std::uint32_t number, std::uint64_t& word) {  // true if the word was read anew
        const std::uint32_t place = number & 0xffffff;
        people[found] = pop;
        if (place >= limit || !(used[place / 64] >> place % 64 & 1)) {
            weights[found++] = 0;
            return false;
        }
        const bool anew = !word || marks.has(place);
        if (anew) [[unlikely]] {
            const auto page = place >> 10, entry = place & 0x3ff;
            marks.clear(place);
            auto strata = classes[page] ? read<std::int32_t>(classes[page][entry], 0xe8) : kNoStrata;
            auto here = sizes[page] ? read<I>(sizes[page] + entry * 16, 0) : -1;
            if (here < 0 || strata < 0 || strata > kNoStrata || (strata == kNoStrata && classes[page])) odd = true, here = 0, strata = 0;  // never seen
            word = static_cast<std::uint64_t>(here) << 8 | static_cast<std::uint64_t>(strata) << 1 | 1;
            if (odd) marks.set(place);
            ++reads;
        }
        const auto here = static_cast<I>(word >> 8);
        const auto strata = static_cast<std::int32_t>(word >> 1 & 0x7f);
        weights[found++] = strata < kNoStrata ? weight(f.shares[strata], here) : here * fixed::kOne;
        workers += here;
        return anew;
    };
    const auto suits = [&](const void* pop, const void* faith) {
        return (!f.faith || faith == f.faith) && (!f.condition || read<bool (*)(const void*, const void*)>(read<const void*>(f.condition, 0), 0x30)(f.condition, pop));
    };
    // Without a culture straight along the columns: this comes when small pops are dissolved, and then the lists change every time.
    const auto along_columns = [&](auto&& wanted) {
        bool anew = false;
        for (auto* const one : own) {
            if (!one) continue;
            auto& column = *one;
            for (std::size_t i = 0; i < column.size(); ++i)
                if (wanted(column.pops()[i], column.faiths()[i])) anew |= take(column.pops()[i], column.numbers()[i], column.words()[i]);
        }
        if (anew && crowds[index]) crowds[index]->forget();
    };
    std::uint64_t made = 0;
    if (f.culture != ~0u) {
        if (!crowds[index]) crowds[index] = new PopCrowd;
        auto& crowd = *crowds[index];
        if (!crowd.valid()) crowd.make(kTypes, [&](std::int32_t type) { return own[type]; }), made = 1;
        const auto group = crowd.find(f.culture);
        for (auto* member = crowd.members() + group.begin; member != crowd.members() + group.end; ++member)
            if (suits(member->pop, member->faith) && take(member->pop, member->number, member->word)) own[member->origin >> 24]->words()[member->origin & 0xffffff] = member->word;
    } else if (f.faith || f.condition) along_columns(suits);
    if (!found && (f.or_anybody || (f.culture == ~0u && !f.faith && !f.condition))) along_columns([](const void*, const void*) { return true; });
    if (odd) return false;
    if (found && workers < 1) return false;  // only dependents, or nobody at all
    w.count = found;
    if (counting()) {
        seen.fetch_add(most, std::memory_order_relaxed), suitable.fetch_add(found, std::memory_order_relaxed);
        in_block.fetch_add(1, std::memory_order_relaxed), blocks.fetch_add(made, std::memory_order_relaxed), read_anew.fetch_add(reads, std::memory_order_relaxed);
    }
    return true;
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
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    if (!find_and_weigh(state, f, w)) {
        find_people(state, f, w);
        if (weigh(f, w) < 1) return amount;
    }
    if (!w.count) return amount;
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
    want("__ZN4CPop10UpdateSizeERK8SPopSizeIxEx", update_size_at);
    want("__ZN4CPop12SetTotalSizeEx", set_total_at);
    want("__ZN4CPop17UpdateSocialClassEv", update_class_at);
    hooks.push_back({&join_at, reinterpret_cast<void*>(on_join), reinterpret_cast<void**>(&native_join)});
    hooks.push_back({&target, reinterpret_cast<void*>(on_distribute), reinterpret_cast<void**>(&native)});
    hooks.push_back({&update_size_at, reinterpret_cast<void*>(on_update_size), reinterpret_cast<void**>(&native_update_size)});
    hooks.push_back({&set_total_at, reinterpret_cast<void*>(on_set_total), reinterpret_cast<void**>(&native_set_total)});
    hooks.push_back({&update_class_at, reinterpret_cast<void*>(on_update_class), reinterpret_cast<void**>(&native_update_class)});
}

void report() {
    log("dependents calls=%llu people=%llu suitable=%llu in_block=%llu blocks=%llu read_anew=%llu checked=%llu mismatched=%llu", calls.load(), seen.load(), suitable.load(), in_block.load(), blocks.load(), read_anew.load(), checked.load(), mismatched.load());
    split.report("dependents");
}

} // namespace v3mac::dependents
