#include "journal_scan.hpp"
#include "features.hpp"
#include "objects.hpp"
#include "parallel.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <vector>

// Every country has a journal entry of nearly every type, almost all of them asleep: with large mods
// 76,000. Three times a day the game walks through all of them, one after the other and scattered over
// memory, to find the few that have their turn, that can time out, or that have script variables to
// count down. Whose turn it is follows from the type and the country, so those are kept in one small
// table; for the variables, several threads look. The game's loop only gets what was found, and still
// decides about each itself.
extern "C" {
void* v3mac_journal_exits[5];  // update: loop, nothing; time out: loop, nothing; variables: behind the loop
struct V3macList { const char* const* first; std::int64_t count; };
V3macList v3mac_journal_due(const char* journal, std::int32_t day, std::int32_t filter);
V3macList v3mac_journal_timeouts(const char* journal);
void v3mac_journal_variables(const char* world);

// In UpdateJournalEntries, where the list is set up (100cc03b8): x19 is the manager, w20 the filter,
// w22 the day. The loop goes from x23 for x24 bytes and expects two offsets in w25 and w26.
__attribute__((naked)) void v3mac_journal_due_point() {
    __asm__("mov x0, x19\n"
            "mov w1, w22\n"
            "mov w2, w20\n"
            "bl _v3mac_journal_due\n"
            "mov x23, x0\n"
            "lsl x24, x1, #3\n"
            "mov w25, #0x924\n"
            "mov w26, #0x920\n"
            "cmp x1, #0\n"
            "cset w9, eq\n"
            "adrp x17, _v3mac_journal_exits@PAGE\n"
            "add x17, x17, _v3mac_journal_exits@PAGEOFF\n"
            "ldr x17, [x17, w9, uxtw #3]\n"
            "br x17\n");
}
// In RemoveTimedOutJournalEntries (100cc1784): x19 is the manager; from x21 for x22 bytes.
__attribute__((naked)) void v3mac_journal_timeouts_point() {
    __asm__("mov x0, x19\n"
            "bl _v3mac_journal_timeouts\n"
            "mov x21, x0\n"
            "lsl x22, x1, #3\n"
            "mov w23, #0x18\n"
            "fmov s8, #1.5\n"
            "cmp x1, #0\n"
            "cset w9, eq\n"
            "adrp x17, _v3mac_journal_exits@PAGE\n"
            "add x17, x17, _v3mac_journal_exits@PAGEOFF\n"
            "add x17, x17, #16\n"
            "ldr x17, [x17, w9, uxtw #3]\n"
            "br x17\n");
}
// In CTickTask_UpdateSavedVariables (1011932b8): x8 is the world. What follows loads everything anew.
__attribute__((naked)) void v3mac_journal_variables_point() {
    __asm__("mov x0, x8\n"
            "bl _v3mac_journal_variables\n"
            "adrp x17, _v3mac_journal_exits@PAGE\n"
            "add x17, x17, _v3mac_journal_exits@PAGEOFF\n"
            "ldr x17, [x17, #32]\n"
            "br x17\n");
}
}

namespace v3mac::journal_scan {
namespace {

using Tick = void (*)(const void* variables);
using EntriesOf = const void* (*)(const void* journal, const void* country);
void *due_point, *timeouts_point, *variables_point;
void *unused[3];
using Create = void* (*)(char* entry, const void* type, std::uint32_t country, const void* scope, const void* subgoal, int state);
using Activate = void (*)(char* entry);
void *create_target, *activate_target;
Create native_create;
Activate native_activate;
Tick tick;
EntriesOf entries_of;

constexpr std::size_t kAll = 0x60, kJournal = 0xef0, kCountries = 0x60, kCountryId = 0x18, kCountryVariables = 0x6a0;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> scans, looked, kept, renewed, checked, mismatched;
Split split, search;

std::mutex mutex;
std::vector<const char*> fresh;  // created or woken since the table was last brought up to date
Book book;

void note(const char* entry) {
    std::lock_guard guard(mutex);
    fresh.push_back(entry);
}
void* on_create(char* entry, const void* type, std::uint32_t country, const void* scope, const void* subgoal, int state) {
    void* result = native_create(entry, type, country, scope, subgoal, state);
    note(entry);
    return result;
}
void on_activate(char* entry) {
    native_activate(entry);
    note(entry);
}

V3macList list_at(const void* holder, std::size_t offset) { return {read<const char* const*>(holder, offset), read<std::int32_t>(holder, offset + 0xc)}; }

void check(bool same, const char* what) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (!same && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("journal_scan MISMATCH %s", what);
}

template<class Fits>
void sift(Sieve& sieve, V3macList list, Fits&& fits) {
    const auto count = static_cast<std::int32_t>(list.count);
    const auto serial = [&] {
        sieve.run(list.first, count, fits, [](std::int32_t parts, auto&& work) { for (std::int32_t i = 0; i < parts; ++i) work(i); });
    };
    const auto ours = [&] {
        if (count < 4096) return serial();
        sieve.run(list.first, count, fits, [](std::int32_t parts, auto&& work) { parallel::loop(parts, parallel::Grain::third, work); });
    };
    if (Split::on()) search.run(static_cast<std::uint64_t>(count), serial, ours);
    else ours();
    if (!counting()) return;
    scans.fetch_add(1, std::memory_order_relaxed);
    looked.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
    kept.fetch_add(static_cast<std::uint64_t>(sieve.size()), std::memory_order_relaxed);
}

// ask(book, out) and fits(entry) find the same, one with the table, one as the game does.
template<class Ask, class Fits>
V3macList find(std::vector<const char*>& out, V3macList list, Ask&& ask, Fits&& fits, const char* what) {
    const auto plain = [&](std::vector<const char*>& to) {
        to.clear();
        for (std::int64_t i = 0; i < list.count; ++i)
            if (fits(list.first[i])) to.push_back(list.first[i]);
    };
    const auto ours = [&] {
        std::lock_guard guard(mutex);
        renewed.fetch_add(book.follow(list.first, static_cast<std::size_t>(list.count), fresh), std::memory_order_relaxed);
        fresh.clear();
        ask(out);
    };
    if (Split::on()) split.run(static_cast<std::uint64_t>(list.count), [&] { plain(out); }, ours);
    else ours();
    if (counting()) {
        const auto turn = scans.fetch_add(1, std::memory_order_relaxed);
        looked.fetch_add(static_cast<std::uint64_t>(list.count), std::memory_order_relaxed);
        kept.fetch_add(out.size(), std::memory_order_relaxed);
        if (shadow && turn % shadow == 0) {
            std::vector<const char*> expected;
            plain(expected);
            check(expected == out, what);
        }
    }
    return {out.data(), static_cast<std::int64_t>(out.size())};
}

template<class Visit>
void each_entry(const char* journal, const char* country, Visit&& visit) {
    const auto* own = entries_of(journal, country);
    const auto* ids = read<const std::uint32_t*>(own, 0);
    for (std::int32_t i = 0, count = read<std::int32_t>(own, 0xc); i < count; ++i) visit(ids[i]);
}

struct Filled {
    std::uint32_t country, id;
    const char* entry;
    bool operator<(const Filled& other) const { return country != other.country ? country < other.country : id < other.id; }
};

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    parallel::collect(symbols);
    symbols.push_back({"__ZN21CJominiSavedVariables12OnTickUpdateEv", reinterpret_cast<void**>(&tick)});
    symbols.push_back({"__ZNK20CJournalEntryManager17GetJournalEntriesERK8CCountry", reinterpret_cast<void**>(&entries_of)});
    symbols.push_back({"__ZN13CJournalEntryC2ERK17CJournalEntryType7TPdxRefI8CCountryERK21CScopeObjectReferenceRK17CObjectiveSubgoal28EJournalEntryActivationState", &create_target});
    symbols.push_back({"__ZN13CJournalEntry8ActivateEv", &activate_target});
    hooks.push_back({&create_target, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
    hooks.push_back({&activate_target, reinterpret_cast<void*>(on_activate), reinterpret_cast<void**>(&native_activate)});
    due_point = at<void*>(0x100cc03b8), timeouts_point = at<void*>(0x100cc1784), variables_point = at<void*>(0x1011932b8);
    v3mac_journal_exits[0] = at<void*>(0x100cc03c8), v3mac_journal_exits[1] = at<void*>(0x100cc04e4);
    v3mac_journal_exits[2] = at<void*>(0x100cc1794), v3mac_journal_exits[3] = at<void*>(0x100cc18b4);
    v3mac_journal_exits[4] = at<void*>(0x101193360);
    hooks.push_back({&due_point, reinterpret_cast<void*>(v3mac_journal_due_point), &unused[0]});
    hooks.push_back({&timeouts_point, reinterpret_cast<void*>(v3mac_journal_timeouts_point), &unused[1]});
    hooks.push_back({&variables_point, reinterpret_cast<void*>(v3mac_journal_variables_point), &unused[2]});
}

void report() {
    log("journal_scan scans=%llu entries=%llu kept=%llu renewed=%llu checked=%llu mismatched=%llu", scans.load(), looked.load(), kept.load(), renewed.load(), checked.load(), mismatched.load());
    split.report("journal_scan");
    search.report("journal_variables");
}

} // namespace v3mac::journal_scan

using namespace v3mac;
using namespace v3mac::journal_scan;

V3macList v3mac_journal_due(const char* journal, std::int32_t day, std::int32_t filter) {
    const auto all = list_at(journal, kAll);
    if (filter) return all;  // the loop takes each without a look at it
    static thread_local std::vector<const char*> out;
    return find(out, all, [day](auto& to) { book.due(day, to); }, [day](const char* entry) { return due(entry, day); }, "in the entries that are due");
}

V3macList v3mac_journal_timeouts(const char* journal) {
    static thread_local std::vector<const char*> out;
    return find(out, list_at(journal, kAll), [](auto& to) { book.timeouts(to); }, can_time_out, "in the entries that can time out");
}

// The countries, and after each its journal entries.
void v3mac_journal_variables(const char* world) {
    static thread_local Sieve sieve;
    static thread_local std::vector<Filled> filled;
    const char* journal = world + kJournal;
    sift(sieve, list_at(journal, kAll), has_variables);
    filled.clear();
    for (const char* entry : sieve) filled.push_back({read<std::uint32_t>(entry, kCountry), read<std::uint32_t>(entry, kId), entry});
    std::sort(filled.begin(), filled.end());
    const auto countries = list_at(world, kCountries);
    std::vector<const char*> expected, seen;
    const bool compare = shadow && scans.load(std::memory_order_relaxed) % shadow == 0;
    for (std::int64_t i = 0; i < countries.count; ++i) {
        const char* country = countries.first[i];
        const auto id = read<std::uint32_t>(country, kCountryId);
        if (compare)
            each_entry(journal, country, [&](std::uint32_t number) {
                const auto* entry = reinterpret_cast<const char*>(Objects(Objects::kJournalEntries).get(number));
                if (entry && has_variables(entry)) expected.push_back(entry);
            });
        tick(country + kCountryVariables);
        const auto first = std::lower_bound(filled.begin(), filled.end(), Filled{id, 0, nullptr});
        if (first == filled.end() || first->country != id) continue;
        const auto last = std::find_if(first, filled.end(), [id](const Filled& f) { return f.country != id; });
        each_entry(journal, country, [&](std::uint32_t number) {
            const auto hit = std::lower_bound(first, last, Filled{id, number, nullptr});
            if (hit == last || hit->id != number) return;
            tick(hit->entry + kVariables);
            if (compare) seen.push_back(hit->entry);
        });
    }
    if (compare) check(expected == seen, "in the entries with variables");
}
