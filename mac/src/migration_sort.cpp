#include "features.hpp"
#include "fixed.hpp"
#include "migration_sort.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

namespace v3mac::migration_sort {
namespace {

// The comparator is a lambda that holds the culture.
using Sort = void (*)(void** first, void** last, const void* const* comparator, std::ptrdiff_t count, void** buffer, std::ptrdiff_t size);
using VacancyMult = std::int64_t (*)(const void* state, std::uint32_t culture);
Sort target, native;
VacancyMult vacancy_mult;

std::uint64_t shadow = 0;  // compare every Nth call with the native result; 0 = never
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, states, checked, mismatched;
Split split;

void sort_states(void** first, void** last, const void* const* comparator, std::ptrdiff_t count, void** buffer, std::ptrdiff_t size) {
    const auto by_game = [&] { native(first, last, comparator, count, buffer, size); };
    const auto ours = [&](void** begin, void** end) {
        const auto culture = read<std::uint32_t>(*comparator, 8);
        sort(begin, end, [culture](void* state) {
            return Item{fixed::mul(read<std::int64_t>(state, 0xc50), vacancy_mult(state, culture)), read<std::uint32_t>(state, 8), state};
        });
    };
    if (multiplayer()) return by_game();
    if (!counting()) return ours(first, last);
    calls.fetch_add(1, std::memory_order_relaxed);
    states.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
    if (shadow && ++turn % shadow == 0) {
        std::vector<void*> copy(first, last);
        ours(copy.data(), copy.data() + copy.size());
        by_game();
        checked.fetch_add(1, std::memory_order_relaxed);
        if (!std::equal(first, last, copy.begin()) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("migration_sort MISMATCH states=%td", count);
        return;
    }
    if (Split::on()) return split.run(static_cast<std::uint64_t>(count), by_game, [&] { ours(first, last); });
    ours(first, last);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    symbols.push_back({"__ZNK6CState28CalcMigrationPullVacancyMultE7TPdxRefI8CCultureE", reinterpret_cast<void**>(&vacancy_mult)});
    symbols.push_back({"__ZNSt3__113__stable_sortINS_17_ClassicAlgPolicyERZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration"
                       "25CalcMigrationDistributionERK8CCultureRK6CStatexRK9CPdxArrayIPS7_iERK16CPdxUnorderedMapI7TPdxRefI8CCountry"
                       "ESF_ISG_IS4_Ei8SPdxHashISJ_vENS_8equal_toISJ_EEESK_ISI_vENSM_ISI_EEERxRSA_INS2_12_GLOBAL__N_116SMigrationAmount"
                       "EiEEUlPS8_SZ_E_PSB_EEvT1_S13_T0_NS_15iterator_traitsIS13_E15difference_typeEPNS16_10value_typeEl",
                       reinterpret_cast<void**>(&target)});
    hooks.push_back({&target, reinterpret_cast<void*>(sort_states), reinterpret_cast<void**>(&native)});
}

void report() {
    log("migration_sort calls=%llu states=%llu checked=%llu mismatched=%llu", calls.load(), states.load(), checked.load(), mismatched.load());
    split.report("migration_sort");
}

} // namespace v3mac::migration_sort
