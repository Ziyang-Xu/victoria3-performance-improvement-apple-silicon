#pragma once
// Orders the candidate states of CTickTask_ProcessEconomicMigration (1.15.3 arm64): highest score
// first, then lowest id. The native comparator computes both scores again for every comparison;
// here each state is scored once. Ids are unique, so any algorithm gives the native order.
// Free of game dependencies.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::migration_sort {

struct Item {
    std::int64_t score;
    std::uint32_t id;
    void* state;
    bool operator<(const Item& other) const { return score != other.score ? score > other.score : id < other.id; }
};

template<class Describe>  // Item(void* state)
void sort(void** first, void** last, Describe describe) {
    const auto count = static_cast<std::size_t>(last - first);
    if (count < 2) return;
    constexpr std::size_t kInline = 256;
    Item small[kInline];
    std::vector<Item> large(count > kInline ? count : 0);
    Item* items = count > kInline ? large.data() : small;
    for (std::size_t i = 0; i < count; ++i) items[i] = describe(first[i]);
    std::sort(items, items + count);
    for (std::size_t i = 0; i < count; ++i) first[i] = items[i].state;
}

} // namespace v3mac::migration_sort
