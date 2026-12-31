#pragma once
// The table that a pop keeps of the political movements it supports (1.15.3 arm64): a Robin Hood hash
// table from a movement's reference to the number of people. Free of game dependencies.
#include "pop_set.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace v3mac::support_table {

struct Entry {
    std::uint32_t unused;
    std::uint8_t distance;  // 0: empty, 1: in its home slot, 0xff: end of the table
    std::uint32_t movement;
    std::int64_t people;
};
static_assert(sizeof(Entry) == 0x18 && offsetof(Entry, movement) == 8 && offsetof(Entry, people) == 0x10);

struct Table {
    Entry* entries;
    std::int32_t used, mask;
};

inline Entry* find(const Table& table, std::uint32_t movement) {
    Entry* e = table.entries + static_cast<std::int32_t>(pop_set::hash(movement) & static_cast<std::uint32_t>(table.mask));
    if (!e->distance) return nullptr;
    for (std::uint8_t distance = 1;;) {
        if (e->movement == movement) return e->distance == 0xff ? nullptr : e;
        if ((++e)->distance < ++distance) return nullptr;
    }
}

inline void erase(Table& table, Entry* e) {
    for (; e[1].distance >= 2; ++e) {
        std::memcpy(e, e + 1, sizeof *e);
        --e->distance;
    }
    e->distance = 0;
    --table.used;
}

// Calls f(movement, people) for each, in no particular order.
template<class F>
void each(const Table& table, F&& f) {
    std::int32_t n = 0;
    for (const auto* e = table.entries; n < table.used; ++e)
        if (e->distance) ++n, f(e->movement, e->people);
}

} // namespace v3mac::support_table
