#pragma once
// Removal of a pop from the member set of an interest group or a political movement (1.15.3 arm64).
// The set is a Robin Hood hash set plus a compact array. The native code scans the whole array one
// element at a time. Here each bucket remembers, in three bytes that the game neither reads nor
// writes, where in the array its pop was put. The scan, for pops that are not where their bucket
// says, compares 16 at once. Free of game dependencies.
#include <arm_neon.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace v3mac::pop_set {

struct Bucket {
    std::uint8_t distance;  // 0 = empty, 1 = in its home slot, 0xff = end of the table
    std::uint8_t hint[3];   // padding to the game. A wrong one does no harm: it only counts if the pop is really there
    std::uint32_t id;

    std::int32_t place() const {
        std::uint32_t v;
        std::memcpy(&v, this, 4);
        return static_cast<std::int32_t>(v >> 8);
    }
    void put(std::int32_t i) {
        const auto v = static_cast<std::uint32_t>(i) << 8 | distance;
        std::memcpy(this, &v, 4);
    }
};
static_assert(sizeof(Bucket) == 8 && offsetof(Bucket, id) == 4);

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

// Finds pops in the arrays. The buckets of a set know nothing after loading a game or when the game has
// moved the set to a larger table; they are told once scanning has cost more than that.
class Places {
    static constexpr unsigned kSets = 12;
    static constexpr std::int32_t kSmall = 64;  // faster to scan
    std::unique_ptr<std::atomic<std::int64_t>[]> scanned_{new std::atomic<std::int64_t>[std::size_t{1} << kSets]()};

public:
    std::atomic<std::uint64_t> scans{};

    // Index in the array of the pop of a bucket, or count. `key` tells the sets apart.
    std::int32_t find(const void* key, const Set& set, const Bucket* b) {
        const std::int32_t count = set.count;
        if (const auto i = b->place(); i < count && set.ids[i] == b->id) return i;
        if (count >= kSmall) {
            scans.fetch_add(1, std::memory_order_relaxed);
            auto& scanned = scanned_[reinterpret_cast<std::uintptr_t>(key) * 0x9e3779b97f4a7c15u >> (64 - kSets)];
            if (scanned.fetch_add(count, std::memory_order_relaxed) > 32 * std::int64_t{count}) {
                scanned.store(0, std::memory_order_relaxed);
                for (std::int32_t k = 0; k < count; ++k)
                    if (Bucket* of = pop_set::find(set, set.ids[k])) of->put(k);
            }
        }
        return scan(set.ids, 0, count, b->id);
    }
};

// False if the set does not hold the pop; nothing changes then.
inline bool remove(const Set& set, std::uint32_t id, Places& places, const void* key) {
    Bucket* b = find(set, id);
    if (!b) return false;
    if (const auto i = places.find(key, set, b); i < set.count) {
        const auto last = set.ids[--set.count];
        set.ids[i] = last;
        if (Bucket* of = find(set, last)) of->put(i);
    }
    for (; b[1].distance >= 2; ++b) {
        std::memcpy(b, b + 1, sizeof *b);
        --b->distance;
    }
    b->distance = 0;
    --set.used;
    return true;
}

// The game adds a pop to the end of the array. In the table the new bucket may push others onwards, without
// what they remember. Made before the addition, this carries it along.
class Addition {
    static constexpr int kMost = 24;  // buckets pushed further than that lose it
    Bucket* const table_;
    Bucket* at_;
    const std::uint32_t id_;
    const std::int32_t count_;
    int n_ = 0;
    Bucket before_[kMost];

public:
    // For a pop that the set does not hold.
    Addition(const Set& set, std::uint32_t id) : table_(set.buckets), id_(id), count_(set.count) {
        at_ = table_ + static_cast<std::int32_t>(hash(id) & static_cast<std::uint32_t>(set.mask));
        for (std::uint8_t distance = 1; at_->distance >= distance; ++distance) ++at_;
        while (n_ < kMost) {
            before_[n_] = at_[n_];
            if (const auto d = before_[n_++].distance; !d || d == 0xff) break;
        }
    }
    void finish(const Set& set) const {
        if (set.buckets != table_ || set.count != count_ + 1 || set.ids[count_] != id_) return;
        auto id = id_;
        auto place = count_;
        for (int i = 0; i < n_; ++i) {
            if (at_[i].id != id || !at_[i].distance) continue;
            at_[i].put(place);
            if (!before_[i].distance) return;
            id = before_[i].id;
            place = before_[i].place();
        }
    }
};

} // namespace v3mac::pop_set
