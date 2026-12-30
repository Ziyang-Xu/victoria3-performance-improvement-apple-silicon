#include "features.hpp"
#include "migration_sort.hpp"
#include "migration_table.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

// Emigrants of a culture choose among all states of the migration area. For every state they leave,
// the game sorts the destinations again and asks again how each of them treats the culture. None of
// that depends on where they come from. A country is one task, and the largest one keeps everybody
// waiting: here its destinations are sorted and judged once per culture, and the rest is arithmetic.
namespace v3mac::migration_table {
namespace {

struct Amount { char* state; I people; };
struct Array { void* data; std::int32_t capacity, size; void* allocator; };
using Distribute = void (*)(const char* culture, const char* from, I amount, const Array* states, const void* discrimination, I* total, Array* out);
using Begin = std::int32_t (*)(void* function, void* country);
using Unwelcome = bool (*)(const void* closure, const char* country, std::uint32_t culture);
using Homeland = bool (*)(const char* culture, const char* state);
using Vacancies = I (*)(const void* state, std::uint32_t culture);
using Lookup = const char* (*)(const std::uint32_t* reference);
Distribute native_distribute;
Begin native_begin;
Unwelcome unwelcome;
Homeland homeland;
Vacancies vacancies;
Lookup country_of;

constexpr std::size_t kPull = 0xc50, kCountry = 0xe68, kCommunities = 0x12c0;  // CState

struct Table {
    const void *culture = nullptr, *discrimination = nullptr, *data = nullptr;
    std::vector<void*> states;  // as given
    struct Target { char* state; Side side; };
    std::vector<Target> best;
};
// Direct mapped by culture. A new country, that is a new task, starts with empty tables.
constexpr std::size_t kSlots = 512;
thread_local std::vector<Table> tables;
thread_local std::vector<std::uint16_t> used;

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, built, checked, mismatched;
Split split;

// The game's test keeps answers in a temporary hash map, which it expects to find.
class Judge {
public:
    explicit Judge(const void* discrimination) : closure_{discrimination, &map_} {
        map_ = {at<const void*>(0x106c6a69c), 0, 0, 0.9f, at<void**>(0x106c96b60)};
    }
    ~Judge() {
        if (map_.data != at<const void*>(0x106c6a69c)) reinterpret_cast<void (*)(void*, const void*)>((*reinterpret_cast<void***>(map_.allocator))[3])(map_.allocator, map_.data);
    }
    Judge(const Judge&) = delete;
    bool operator()(const char* state, std::uint32_t culture) {
        const auto reference = read<std::uint32_t>(state, kCountry);
        if (!known_ || reference != last_) {
            last_ = reference;
            known_ = true;
            answer_ = unwelcome(&closure_, country_of(&reference), culture);
        }
        return answer_;
    }

private:
    struct Map { const void* data; std::uint64_t size; std::uint8_t probe; float load; void** allocator; } map_;
    struct { const void* discrimination; Map* map; } closure_;
    std::uint32_t last_ = 0;
    bool known_ = false, answer_ = false;
};
static_assert(sizeof(float) == 4);

I community(const char* state, std::uint32_t culture) {
    std::uint32_t hash = 0x811c9dc5;
    for (int shift = 0; shift < 32; shift += 8) hash = (hash ^ (culture >> shift & 0xff)) * 0x1000193;
    const auto* data = read<const char*>(state, kCommunities);
    const auto* entry = data + std::ptrdiff_t{0x18} * static_cast<std::int32_t>(hash & static_cast<std::uint32_t>(read<std::int32_t>(state, kCommunities + 0xc)));
    if (!read<std::uint8_t>(entry, 4)) return 0;
    for (std::uint8_t distance = 1;; entry += 0x18) {
        if (read<std::uint32_t>(entry, 8) == culture) return read<I>(entry, 0x10);
        if (read<std::uint8_t>(entry, 0x1c) < ++distance) return 0;
    }
}

const Table& table(const char* culture, const Array* states, const void* discrimination) {
    const auto id = read<std::uint32_t>(culture, 8);
    if (tables.empty()) tables.resize(kSlots);
    const auto slot = static_cast<std::uint16_t>((id ^ id >> 9) % kSlots);
    Table& t = tables[slot];
    const auto count = static_cast<std::size_t>(states->size);
    if (t.culture == culture && t.discrimination == discrimination && t.data == states->data && t.states.size() == count) return t;
    if (!t.culture) used.push_back(slot);
    if (counting()) built.fetch_add(1, std::memory_order_relaxed);
    t.culture = culture, t.discrimination = discrimination, t.data = states->data;
    auto* const* first = static_cast<void* const*>(states->data);
    t.states.assign(first, first + count);
    std::vector<void*> sorted(t.states);
    migration_sort::sort(sorted.data(), sorted.data() + count, [&](void* state) {
        return migration_sort::Item{fixed::mul(read<I>(state, kPull), vacancies(state, id)), read<std::uint32_t>(state, 8), state};
    });
    t.best.clear();
    Judge judge(discrimination);
    for (void* state : sorted) {
        auto* s = static_cast<char*>(state);
        t.best.push_back({s, {read<I>(s, kPull), judge(s, id), homeland(culture, s)}});
    }
    return t;
}

void distribute(const char* culture, const char* from, I amount, const Array* states, const void* discrimination, I* total, Array* out) {
    *total = 0;
    out->size = 0;
    const auto id = read<std::uint32_t>(culture, 8);
    const Rules rules{*at<I*>(0x106ddbe78), *at<I*>(0x106ddbe90), *at<I*>(0x106ddc418), *at<I*>(0x106ddc3e8), *at<I*>(0x106ddc400)};
    const Table& t = table(culture, states, discrimination);
    if (out->capacity < states->size) {
        auto** methods = *static_cast<void***>(out->allocator);
        void* old = out->data;
        out->data = reinterpret_cast<void* (*)(void*, std::size_t, std::size_t)>(methods[2])(out->allocator, sizeof(Amount) * static_cast<std::size_t>(states->size), 8);
        out->capacity = states->size;
        reinterpret_cast<void (*)(void*, void*)>(methods[3])(out->allocator, old);
    }
    auto* const amounts = static_cast<Amount*>(out->data);
    const I pull = read<I>(from, kPull);
    Side here{pull, false, false};
    I there = 0, sum = 0;
    std::int32_t n = 0;
    for (const auto& target : t.best) {
        if (target.side.pull <= pull) continue;
        if (!n) {
            here = {pull, Judge(discrimination)(from, id), homeland(culture, from)};
            there = community(from, id);
        }
        const I people = wanted(here, target.side, there, rules);
        amounts[n++] = {target.state, people};
        sum = fixed::wrap_add(sum, people);
    }
    out->size = n;
    const I part = granted(amount, sum);
    for (std::int32_t i = 0; i < n; ++i) {
        amounts[i].people = share(amounts[i].people, part);
        *total = fixed::wrap_add(*total, amounts[i].people);
    }
}

void on_distribute(const char* culture, const char* from, I amount, const Array* states, const void* discrimination, I* total, Array* out) {
    // The flag guards the empty hash table that Judge starts with.
    if (multiplayer() || !*at<const volatile std::uint8_t*>(0x106c6a6c0)) return native_distribute(culture, from, amount, states, discrimination, total, out);
    if (!counting()) return distribute(culture, from, amount, states, discrimination, total, out);
    calls.fetch_add(1, std::memory_order_relaxed);
    if (Split::on()) return split.run(1, [&] { native_distribute(culture, from, amount, states, discrimination, total, out); },
                                      [&] { distribute(culture, from, amount, states, discrimination, total, out); });
    distribute(culture, from, amount, states, discrimination, total, out);
    if (!shadow || ++turn % shadow) return;
    const auto* amounts = static_cast<const Amount*>(out->data);
    const std::vector<Amount> mine(amounts, amounts + out->size);
    const I sum = *total;
    native_distribute(culture, from, amount, states, discrimination, total, out);
    amounts = static_cast<const Amount*>(out->data);
    checked.fetch_add(1, std::memory_order_relaxed);
    const bool same = sum == *total && static_cast<std::size_t>(out->size) == mine.size() && (mine.empty() || !std::memcmp(mine.data(), amounts, sizeof(Amount) * mine.size()));
    if (!same && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("migration_table MISMATCH culture=%u states=%d targets=%d/%zu total=%lld/%lld", read<std::uint32_t>(culture, 8), states->size, out->size, mine.size(), *total, sum);
}

// Called for every country of the area while a task prepares, before anybody chooses.
std::int32_t on_begin(void* function, void* country) {
    for (const auto slot : used) tables[slot].culture = nullptr;
    used.clear();
    return native_begin(function, country);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void *distribute_target, *begin_target;
#define DISTRIBUTION "25CalcMigrationDistributionERK8CCultureRK6CStatexRK9CPdxArrayIPS4_iERK16CPdxUnorderedMapI7TPdxRefI8CCountryESC_ISD_IS1_Ei8SPdxHashISG_vENSt3__18equal_toISG_EEESH_ISF_vENSK_ISF_EEERxRS7_INS_12_GLOBAL__N_116SMigrationAmountEiE"
    symbols.push_back({"__ZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration" DISTRIBUTION, &distribute_target});
    symbols.push_back({"__ZZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration" DISTRIBUTION "ENKUlRKSE_SG_E_clESY_SG_", reinterpret_cast<void**>(&unwelcome)});
#undef DISTRIBUTION
    symbols.push_back({"__ZN20NJominiForEachHelper14InvokeCallbackIZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration21CollectDiscriminationERNS2_17SMigrationContextEEUlRK8CCountryE_JS7_EEE16EForEachBehaviorOT_DpOT0_", &begin_target});
    symbols.push_back({"__ZNK8CCulture10IsHomelandERK6CState", reinterpret_cast<void**>(&homeland)});
    symbols.push_back({"__ZNK6CState28CalcMigrationPullVacancyMultE7TPdxRefI8CCultureE", reinterpret_cast<void**>(&vacancies)});
    symbols.push_back({"__ZNK7TPdxRefI8CCountryE6LookupEv", reinterpret_cast<void**>(&country_of)});
    hooks.push_back({&distribute_target, reinterpret_cast<void*>(on_distribute), reinterpret_cast<void**>(&native_distribute)});
    hooks.push_back({&begin_target, reinterpret_cast<void*>(on_begin), reinterpret_cast<void**>(&native_begin)});
}

void report() {
    log("migration_table calls=%llu tables=%llu checked=%llu mismatched=%llu", calls.load(), built.load(), checked.load(), mismatched.load());
    split.report("migration_table");
}

} // namespace v3mac::migration_table
