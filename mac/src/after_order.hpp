#pragma once
// What is known about each order in a country's construction queues, by position. See after_order.cpp.
#include "fixed.hpp"
#include "read.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace v3mac::after_order {

struct Array {  // CPdxArray<CConstructionQueue::SElement>
    char* data;
    std::int32_t capacity, count;
};

struct Order {  // CConstructionQueue::SElement
    static constexpr std::size_t kSize = 0x48;
    char* at;
    std::uint32_t state() const { return read<std::uint32_t>(at, 0); }
    const void* type() const { return read<const void*>(at, 8); }
    const void* owner() const { return at + 0x10; }
    std::int64_t speed() const { return read<std::int64_t>(at, 0x28); }
    std::int64_t left() const { return read<std::int64_t>(at, 0x38); }
    std::uint8_t valid() const { return read<std::uint8_t>(at, 0x40); }
    std::uint8_t progress() const { return static_cast<std::uint8_t>((valid() == 1) | (speed() > 0) << 1 | (left() > 0) << 2); }
    template<class T>
    void set(std::size_t offset, T value) const { std::memcpy(at + offset, &value, sizeof(T)); }
};

struct Known {
    const void* type = nullptr;
    std::uint64_t owner = 0;
    std::uint32_t state = 0, owner_state = 0;
    std::int32_t owner_kind = 0;
    std::uint32_t task = 0;    // in which the rest was found out; 0: never
    std::uint16_t region = 0;
    bool usable = false;       // the state exists
    bool abroad = false;       // it belongs to another country: that one checks the order
    bool foreign = false;      // the one who pays is not the one who owns the state
    std::uint8_t progress = 0;  // of the order when it was last found valid
    std::uint64_t term = 0, change = 0;  // when that was
    std::uint64_t values = 0;
    std::int64_t efficiency = 0;

    bool is(const Order& order) const {
        return type == order.type() && state == order.state() && owner == read<std::uint64_t>(order.at, 0x10) && owner_state == read<std::uint32_t>(order.at, 0x18) &&
               owner_kind == read<std::int32_t>(order.at, 0x20);
    }
    void begin(const Order& order) {
        *this = {};
        type = order.type(), state = order.state();
        owner = read<std::uint64_t>(order.at, 0x10), owner_state = read<std::uint32_t>(order.at, 0x18), owner_kind = read<std::int32_t>(order.at, 0x20);
    }
};

// What an order takes of the points: no more than `most` a week, and what is over at the end of an
// order that would be done sooner goes into it as well.
struct Share { std::int64_t speed, points; };
inline Share share(std::int64_t left, std::int64_t most, std::int64_t points, std::int64_t efficiency) {
    const auto limit = std::min(most, points), goal = std::min(most, left);
    const auto needed = efficiency ? fixed::div(goal, efficiency) : std::numeric_limits<std::int64_t>::max();
    const auto taken = std::min(limit, needed);
    const auto done = fixed::mul(taken, efficiency), rest = goal - done;
    return rest > 0 && needed < limit ? Share{goal, taken + rest} : Share{done, taken};
}
inline std::int64_t wanted(std::int64_t left, std::int64_t most, std::int64_t efficiency) {
    return efficiency > 0 ? share(left, most, most, efficiency).points : 0;
}

inline std::uint32_t hash(std::uint32_t id) {  // the game's, of a reference
    std::uint32_t h = 0x811c9dc5;
    for (int i = 0; i < 4; ++i) h = (h ^ (id >> 8 * i & 0xff)) * 0x1000193;
    return h;
}
// The entry of a reference in one of the game's tables, or nullptr. `length`: of a slot.
inline char* find(const void* table, std::size_t length, std::size_t distance, std::size_t key, std::uint32_t id) {
    char* slot = read<char*>(table, 0) + (hash(id) & read<std::uint32_t>(table, 0xc)) * length;
    for (unsigned steps = 1; read<std::uint8_t>(slot, distance) >= steps; ++steps, slot += length)
        if (read<std::uint32_t>(slot, key) == id) return slot;
    return nullptr;
}

} // namespace v3mac::after_order
