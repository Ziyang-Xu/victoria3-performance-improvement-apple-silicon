#include "migrant_sort.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Before people move abroad for work, the game lists the groups that want to leave, state by state, and
// sorts the whole list again after each of them: ten thousand entries on average, of which only a few
// are new. Both sorts are stable, so there is one right order.
namespace v3mac::migrant_sort {
namespace {

using Sort = void (*)(Migrants* first, Migrants* last, std::ptrdiff_t count, Migrants* buffer, std::ptrdiff_t room);  // the comparator is not passed on
void* sort_at;
Sort native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, entries, added, checked, mismatched;
Split split;

void on_sort(Migrants* first, Migrants* last, std::ptrdiff_t length, Migrants* buffer, std::ptrdiff_t room) {
    static thread_local bool in_native = false;  // it calls itself for the halves
    if (in_native) return native(first, last, length, buffer, room);
    const auto by_game = [&] {
        in_native = true;
        native(first, last, length, buffer, room);
        in_native = false;
    };
    const auto count = static_cast<std::size_t>(last - first);
    if (multiplayer()) return by_game();
    if (Split::on()) return split.run(count, by_game, [&] { sort(first, count); });
    if (!counting()) return void(sort(first, count));
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    entries.fetch_add(count, std::memory_order_relaxed);
    if (!shadow || turn % shadow) return void(added.fetch_add(sort(first, count), std::memory_order_relaxed));
    std::vector<Migrants> second(first, last);
    added.fetch_add(sort(second.data(), count), std::memory_order_relaxed);
    by_game();
    checked.fetch_add(1, std::memory_order_relaxed);
    for (std::size_t i = 0; i < count; ++i)
        if (std::memcmp(first + i, second.data() + i, 28)) {  // the rest is filler
            if (mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("migrant_sort MISMATCH: %zu of %zu", i, count);
            break;
        }
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNSt3__113__stable_sortINS_17_ClassicAlgPolicyERZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration23CollectPopsForMigrationERK6CStateRNS3_17SMigrationContextER9CPdxArrayI13SPopMigrationiEEUlRKSA_SE_E_PSA_EEvT1_SI_T0_NS_15iterator_traitsISI_E15difference_typeEPNSL_10value_typeEl", &sort_at});
    hooks.push_back({&sort_at, reinterpret_cast<void*>(on_sort), reinterpret_cast<void**>(&native)});
}

void report() {
    log("migrant_sort calls=%llu entries=%llu added=%llu checked=%llu mismatched=%llu", calls.load(), entries.load(), added.load(), checked.load(), mismatched.load());
    split.report("migrant_sort");
}

} // namespace v3mac::migrant_sort
