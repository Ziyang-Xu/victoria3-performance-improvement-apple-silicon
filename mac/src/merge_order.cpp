#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// Each week small pops join a larger one in the same building. To find it, the pops of the building are
// sorted by size, once for each small pop. The game looks up the size of both pops at each comparison,
// three steps through memory each. Here every size is looked up once. The sort is stable, so there is
// only one correct order.
namespace v3mac::merge_order {
namespace {

using Sort = void (*)(const void** first, const void** last, void* less, std::ptrdiff_t count, const void** buffer, std::ptrdiff_t room);
void* sort_at;
Sort native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, pops_sorted, checked, mismatched;
Split split;

struct Item {
    std::int64_t size;
    const void* pop;
};

bool sort(const void** first, std::size_t count) {
    static thread_local std::vector<Item> items;
    items.clear();
    const auto columns = pops::Columns::current();
    constexpr std::size_t kAhead = 8;
    for (std::size_t i = 0; i < count; ++i) {
        if (i + 2 * kAhead < count) __builtin_prefetch(first[i + 2 * kAhead]);
        if (i + kAhead < count) {
            if (const auto id = pops::id(first[i + kAhead]); (id & 0xffffff) < read<std::uint64_t>(columns.self, 8)) __builtin_prefetch(columns.cell(0xd8, 16, id));
        }
        const auto id = pops::id(first[i]);
        if (id == 0xffffffff || !columns.has(id)) return false;  // the game knows what to do
        const auto size = columns.size(id);
        items.push_back({fixed::wrap_add(size.workers, size.dependents), first[i]});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.size > b.size; });
    for (std::size_t i = 0; i < count; ++i) first[i] = items[i].pop;
    return true;
}

void on_sort(const void** first, const void** last, void* less, std::ptrdiff_t length, const void** buffer, std::ptrdiff_t room) {
    const auto count = static_cast<std::size_t>(last - first);
    if (count < 2) return;
    if (multiplayer()) return native(first, last, less, length, buffer, room);
    const auto ours = [&] { if (!sort(first, count)) native(first, last, less, length, buffer, room); };
    if (Split::on()) return split.run(count, [&] { native(first, last, less, length, buffer, room); }, ours);
    if (!counting()) return ours();
    pops_sorted.fetch_add(count, std::memory_order_relaxed);
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!shadow || turn % shadow) return ours();
    std::vector<const void*> second(first, last);
    ours();
    native(second.data(), second.data() + count, less, length, buffer, room);
    checked.fetch_add(1, std::memory_order_relaxed);
    if (!std::equal(second.begin(), second.end(), first) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("merge_order MISMATCH: %zu pops", count);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNSt3__113__stable_sortINS_17_ClassicAlgPolicyERZN12_GLOBAL__N_124CTickTask_MergeSmallPops24FillSmallPopMergeContextER9CBuildingR17SModifyPopContextEUlP4CPopS9_E_PS9_EEvT1_SD_T0_NS_15iterator_traitsISD_E15difference_typeEPNSG_10value_typeEl", &sort_at});
    hooks.push_back({&sort_at, reinterpret_cast<void*>(on_sort), reinterpret_cast<void**>(&native)});
}

void report() {
    log("merge_order sorts=%llu pops=%llu checked=%llu mismatched=%llu", calls.load(), pops_sorted.load(), checked.load(), mismatched.load());
    split.report("merge_order");
}

} // namespace v3mac::merge_order
