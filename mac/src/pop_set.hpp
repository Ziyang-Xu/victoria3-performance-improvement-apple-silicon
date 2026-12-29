#pragma once
// Removal of a pop from the member set of an interest group or a political movement (1.15.3 arm64).
// The set is a Robin Hood hash set plus a compact array. The native code scans the whole array one
// element at a time; this scan compares 16 at once and leaves the same bytes behind, duplicates
// included. Free of game dependencies.
#include <arm_neon.h>
#include <cstddef>
#include <cstdint>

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

// False if the set does not hold the pop; nothing changes then.
inline bool remove(const Set& set, std::uint32_t id) {
    Bucket* b = find(set, id);
    if (!b) return false;
    std::int32_t count = set.count;
    for (std::int32_t i = 0; (i = scan(set.ids, i, count, id)) < count;) set.ids[i] = set.ids[--count];
    if (count < set.count) set.count = count;
    for (; b[1].distance >= 2; ++b) b->distance = b[1].distance - 1, b->id = b[1].id;
    b->distance = 0;
    --set.used;
    return true;
}

} // namespace v3mac::pop_set
