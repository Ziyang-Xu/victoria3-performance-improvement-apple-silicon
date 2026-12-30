#pragma once
// Removal of a pop from the member set of an interest group or a political movement (1.15.3 arm64).
// The set is a Robin Hood hash set plus a compact array. The native code scans the whole array one
// element at a time. Here a table remembers where in its array a pop was put, and the scan, for pops
// that are not where the table says, compares 16 at once. Free of game dependencies.
#include <arm_neon.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace v3mac::pop_set {

struct Bucket {
    std::uint8_t distance;  // 0 = empty, 1 = in its home slot, 0xff = end of the table
    std::uint8_t pad[3];
    std::uint32_t id;
};
static_assert(sizeof(Bucket) == 8);

struct Set {
    Bucket* buckets;
    std::int32_t& used;
    std::int32_t mask;
    std::uint32_t* ids;
    std::int32_t& count;
};

inline std::uint32_t hash(std::uint32_t id) {
    std::uint32_t h = 0x811c9dc5u;
    for (int shift = 0; shift < 32; shift += 8) h = (h ^ (id >> shift & 0xff)) * 0x01000193u;
    return h;
}

inline Bucket* find(const Set& set, std::uint32_t id) {
    Bucket* b = set.buckets + static_cast<std::int32_t>(hash(id) & static_cast<std::uint32_t>(set.mask));
    if (!b->distance) return nullptr;
    for (std::uint8_t distance = 1;;) {
        if (b->id == id) return b->distance == 0xff ? nullptr : b;
        if ((++b)->distance < ++distance) return nullptr;
    }
}

// First index >= i holding id, or count.
inline std::int32_t scan(const std::uint32_t* ids, std::int32_t i, std::int32_t count, std::uint32_t id) {
    const uint32x4_t wanted = vdupq_n_u32(id);
    for (; count - i >= 16; i += 16) {
        const uint32x4x4_t v = vld1q_u32_x4(ids + i);
        const uint32x4_t any = vorrq_u32(vorrq_u32(vceqq_u32(v.val[0], wanted), vceqq_u32(v.val[1], wanted)),
                                         vorrq_u32(vceqq_u32(v.val[2], wanted), vceqq_u32(v.val[3], wanted)));
        if (vmaxvq_u32(any)) break;
    }
    while (i < count && ids[i] != id) ++i;
    return i;
}

// Where the pops of all sets were last seen in the arrays. A wrong or lost entry does no harm: it
// only counts if the pop is really there, and a pop is in the array of a set only once. So this
// needs no locks and need not know about every change.
class Places {
    static constexpr unsigned kBits = 22, kSets = 12;
    static constexpr std::int32_t kSmall = 64;  // faster to scan
    std::unique_ptr<std::atomic<std::int32_t>[]> places_{new std::atomic<std::int32_t>[std::size_t{1} << kBits]};
    std::unique_ptr<std::atomic<std::int64_t>[]> scanned_{new std::atomic<std::int64_t>[std::size_t{1} << kSets]};

    static std::uint64_t mix(const void* set, std::uint64_t id) {
        return (reinterpret_cast<std::uintptr_t>(set) * 0x9e3779b97f4a7c15u ^ id) * 0xd6e8feb86659fd93u;
    }
    std::atomic<std::int32_t>& place(const void* set, std::uint32_t id) const { return places_[mix(set, id) >> (64 - kBits)]; }

public:
    void put(const void* set, std::uint32_t id, std::int32_t i) { place(set, id).store(i, std::memory_order_relaxed); }

    // Index of id, or count.
    std::int32_t find(const void* key, const Set& set, std::uint32_t id) {
        const std::int32_t count = set.count;
        if (count < kSmall) return scan(set.ids, 0, count, id);
        const auto i = place(key, id).load(std::memory_order_relaxed);
        if (i >= 0 && i < count && set.ids[i] == id) return i;
        // Notes the whole array once scanning has cost more than that.
        auto& scanned = scanned_[mix(key, 0) >> (64 - kSets)];
        if (scanned.fetch_add(count, std::memory_order_relaxed) > 32 * std::int64_t{count}) {
            scanned.store(0, std::memory_order_relaxed);
            for (std::int32_t k = 0; k < count; ++k) put(key, set.ids[k], k);
        }
        return scan(set.ids, 0, count, id);
    }
};

// False if the set does not hold the pop; nothing changes then. `key` tells the sets apart.
inline bool remove(const Set& set, std::uint32_t id, Places& places, const void* key) {
    Bucket* b = find(set, id);
    if (!b) return false;
    if (const auto i = places.find(key, set, id); i < set.count) {
        const auto last = set.ids[--set.count];
        set.ids[i] = last;
        places.put(key, last, i);
    }
    for (; b[1].distance >= 2; ++b) b->distance = b[1].distance - 1, b->id = b[1].id;
    b->distance = 0;
    --set.used;
    return true;
}

} // namespace v3mac::pop_set
