#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace v3mac::migrant_sort {

// One group of people that wants to leave (SPopMigration). The game sorts them by `key`, stably.
struct alignas(8) Migrants {
    std::uint32_t key;
    unsigned char rest[28];
};
static_assert(sizeof(Migrants) == 32);

inline bool before(const Migrants& a, const Migrants& b) { return a.key < b.key; }

// The list is in order but for what was added at its end. That is sorted by itself, and put in its
// places from the back, so that everything moves once. Returns how many had been added.
inline std::size_t sort(Migrants* first, std::size_t count) {
    if (count < 2) return 0;
    std::size_t in_order = 1;
    while (in_order < count && first[in_order - 1].key <= first[in_order].key) ++in_order;
    const auto added = count - in_order;
    if (!added) return 0;
    static thread_local std::vector<Migrants> late;
    late.assign(first + in_order, first + count);
    std::stable_sort(late.begin(), late.end(), before);
    auto* end = first + in_order;
    for (auto left = added; left; --left) {
        const auto& one = late[left - 1];
        auto* const place = std::upper_bound(first, end, one, before);  // after those that are equal
        std::memmove(static_cast<void*>(place + left), place, static_cast<std::size_t>(end - place) * sizeof *first);
        place[left - 1] = one;
        end = place;
    }
    return added;
}

} // namespace v3mac::migrant_sort
