#pragma once
#include <arm_neon.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace v3mac::dead_pop {

// The first place that holds `wanted`, or null.
inline const std::uint64_t* find(const std::uint64_t* list, std::size_t count, std::uint64_t wanted) {
    const uint64x2_t want = vdupq_n_u64(wanted);
    std::size_t i = 0;
    for (; count - i >= 8; i += 8) {
        const uint64x2x4_t v = vld1q_u64_x4(list + i);
        const uint64x2_t any = vorrq_u64(vorrq_u64(vceqq_u64(v.val[0], want), vceqq_u64(v.val[1], want)),
                                         vorrq_u64(vceqq_u64(v.val[2], want), vceqq_u64(v.val[3], want)));
        if (vmaxvq_u32(vreinterpretq_u32_u64(any))) break;
    }
    for (; i < count; ++i)
        if (list[i] == wanted) return list + i;
    return nullptr;
}

// The last place before `end` and not before `begin` that holds `wanted`, or null.
inline const std::uint64_t* find_back(const std::uint64_t* begin, const std::uint64_t* end, std::uint64_t wanted) {
    const uint64x2_t want = vdupq_n_u64(wanted);
    for (; end - begin >= 8; end -= 8) {
        const uint64x2x4_t v = vld1q_u64_x4(end - 8);
        const uint64x2_t any = vorrq_u64(vorrq_u64(vceqq_u64(v.val[0], want), vceqq_u64(v.val[1], want)),
                                         vorrq_u64(vceqq_u64(v.val[2], want), vceqq_u64(v.val[3], want)));
        if (vmaxvq_u32(vreinterpretq_u32_u64(any))) break;
    }
    while (end != begin)
        if (*--end == wanted) return end;
    return nullptr;
}

// Remembers where pops are in the lists of their countries. New pops join at the end; when one is taken
// out, the last one takes its place. A wrong memory only makes the search longer. A pop is in a list
// only once.
class Spots {
    static constexpr unsigned kBits = 20, kLists = 10;
    std::unique_ptr<std::atomic<std::int32_t>[]> spots_{new std::atomic<std::int32_t>[std::size_t{1} << kBits]};    // 1 more; 0: unknown
    std::unique_ptr<std::atomic<std::int64_t>[]> looked_{new std::atomic<std::int64_t>[std::size_t{1} << kLists]};
    static std::size_t mix(std::uint64_t x, unsigned bits) { return (x >> 4) * 0x9e3779b97f4a7c15u >> (64 - bits); }

    void put(std::uint64_t pop, std::size_t i) { spots_[mix(pop, kBits)].store(static_cast<std::int32_t>(i) + 1, std::memory_order_relaxed); }

public:
    // Finds a pop that is about to be taken out of the list. `looked`: how many entries that took.
    const std::uint64_t* find(const std::uint64_t* list, std::size_t count, std::uint64_t pop, std::uint64_t& looked) {
        auto& spot = spots_[mix(pop, kBits)];
        const auto known = static_cast<std::size_t>(spot.load(std::memory_order_relaxed));
        spot.store(0, std::memory_order_relaxed);
        const auto* const end = list + count;
        const std::uint64_t* found = nullptr;
        if (known && known <= count && list[known - 1] == pop) {
            looked = 1;
            found = list + known - 1;
        }
        if (!found) {
            found = find_back(list, end, pop);
            looked = count - (found ? static_cast<std::size_t>(found - list) : 0);
        }
        // Notes the whole list once looking has cost more than that.
        auto& sum = looked_[mix(reinterpret_cast<std::uintptr_t>(list), kLists)];
        if (sum.fetch_add(static_cast<std::int64_t>(looked), std::memory_order_relaxed) > 16 * static_cast<std::int64_t>(count) + 4096) {
            sum.store(0, std::memory_order_relaxed);
            for (std::size_t i = 0; i < count; ++i) put(list[i], i);
            spot.store(0, std::memory_order_relaxed);
        }
        if (found) put(end[-1], static_cast<std::size_t>(found - list));
        return found;
    }
};

} // namespace v3mac::dead_pop
