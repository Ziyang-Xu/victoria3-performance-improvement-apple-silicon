#pragma once
// Number of valid construction orders per state and building type, kept up to date while a country's
// queues are checked. The game counts them again for every order. Free of game dependencies; the
// offsets are those of CConstructionQueue and its elements.
#include "read.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::queue_valid {

struct Order {  // CConstructionQueue::SElement
    static constexpr std::size_t kSize = 0x48;
    const char* at;
    std::uint32_t state() const { return read<std::uint32_t>(at, 0); }
    const void* type() const { return read<const void*>(at, 8); }
    bool valid() const { return read<std::uint8_t>(at, 0x40) == 1; }
};

struct Queue {  // CConstructionQueue
    static constexpr std::size_t kIndexEntry = 0x28;
    const char* at;
    const char* orders() const { return read<const char*>(at, 0x50); }
    std::int32_t size() const { return read<std::int32_t>(at, 0x5c); }
    Order operator[](std::size_t i) const { return {orders() + i * Order::kSize}; }
    bool contains(const void* order) const {
        const auto offset = reinterpret_cast<std::uintptr_t>(order) - reinterpret_cast<std::uintptr_t>(orders());
        return offset < static_cast<std::size_t>(size()) * Order::kSize;
    }
    // The game counts through an index from state to order numbers and falls back to all orders for
    // a state without an entry. True when both ways see the same orders.
    bool index_matches(std::vector<bool>& seen) const {
        const char* entries = read<const char*>(at, 0x28);
        const std::int64_t last = std::int64_t{read<std::int32_t>(at, 0x34)} + read<std::uint8_t>(at, 0x38);
        const std::int32_t count = size();
        seen.assign(static_cast<std::size_t>(count), false);
        std::int64_t listed = 0;
        bool any = false;
        for (std::int64_t i = 0; i <= last; ++i) {
            const char* entry = entries + i * static_cast<std::int64_t>(kIndexEntry);
            if (!read<std::uint8_t>(entry, 4)) continue;
            any = true;
            const auto* numbers = read<const std::int32_t*>(entry, 0x10);
            for (std::int32_t n = 0, end = read<std::int32_t>(entry, 0x1c); n < end; ++n, ++listed) {
                const std::int32_t number = numbers[n];
                if (number < 0 || number >= count || seen[number] || (*this)[number].state() != read<std::uint32_t>(entry, 8)) return false;
                seen[number] = true;
            }
        }
        return !any || listed == count;
    }
};

class Counts {
public:
    void begin(std::size_t orders) {
        std::size_t size = 64;
        while (size < 2 * orders) size *= 2;
        if (slots_.size() < size) slots_.assign(size, {}), period_ = 0;
        if (!++period_) slots_.assign(slots_.size(), {}), period_ = 1;
    }
    void add(std::uint32_t state, const void* type, std::int32_t delta) {
        Slot& slot = slots_[place(state, type)];
        if (slot.period != period_) slot = {period_, state, type, 0};
        slot.count += delta;
    }
    std::int32_t of(std::uint32_t state, const void* type) const {
        const Slot& slot = slots_[place(state, type)];
        return slot.period == period_ ? slot.count : 0;
    }
    void add(const Queue& queue) {
        for (std::int32_t i = 0, end = queue.size(); i < end; ++i)
            if (const Order order = queue[i]; order.valid()) add(order.state(), order.type(), 1);
    }

private:
    struct Slot {
        std::uint32_t period = 0, state = 0;
        const void* type = nullptr;
        std::int32_t count = 0;
    };
    // The slot of the pair, or the free one where it belongs. At most half of the slots are in use.
    std::size_t place(std::uint32_t state, const void* type) const {
        const auto key = (reinterpret_cast<std::uintptr_t>(type) >> 4) * 0x9e3779b97f4a7c15u ^ state * 0xd6e8feb86659fd93u;
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = (key ^ key >> 32) & mask;; i = (i + 1) & mask)
            if (const Slot& s = slots_[i]; s.period != period_ || (s.state == state && s.type == type)) return i;
    }
    std::vector<Slot> slots_;
    std::uint32_t period_ = 0;
};

} // namespace v3mac::queue_valid
