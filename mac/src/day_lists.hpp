#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::day_lists {

struct Change {
    std::uint32_t id;
    const void* pop;  // null: it leaves the list
};

// A list of pops in the order of their ids, and what happened to it since. A pop is in it only once.
struct Day {
    std::vector<std::uint32_t> ids;  // of the pops in the list, in the same order
    std::vector<Change> changes;     // oldest first
};

// The list as it would be if each change had been made at once. `pops` goes with day.ids; the pops
// themselves are not looked at, for some that leave the list may no longer exist.
inline void merge(Day& day, const void* const* pops, std::vector<const void*>& result) {
    static thread_local std::vector<std::uint32_t> ids;
    auto& changes = day.changes;
    std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) { return a.id < b.id; });
    ids.clear();
    result.clear();
    const std::size_t count = day.ids.size();
    std::size_t at = 0;
    const auto keep_until = [&](std::size_t end) {
        ids.insert(ids.end(), day.ids.data() + at, day.ids.data() + end);
        result.insert(result.end(), pops + at, pops + end);
        at = end;
    };
    for (std::size_t i = 0; i < changes.size(); ++i) {
        if (i + 1 < changes.size() && changes[i + 1].id == changes[i].id) continue;  // only the last one counts
        const auto& change = changes[i];
        keep_until(static_cast<std::size_t>(std::lower_bound(day.ids.begin() + static_cast<std::ptrdiff_t>(at), day.ids.end(), change.id) - day.ids.begin()));
        if (at < count && day.ids[at] == change.id) ++at;
        if (change.pop) ids.push_back(change.id), result.push_back(change.pop);
    }
    keep_until(count);
    day.ids.swap(ids);
    changes.clear();
}

} // namespace v3mac::day_lists
