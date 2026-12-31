#pragma once
// What NTravelNetwork::CalcSeaProvinceDistancesFromSources found, kept so that it can be put into an
// empty table again. See sea_distance.cpp.
#include "read.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace v3mac::sea_distance {

// CPdxUnorderedMap<CProvinceReference, SMultiSourceEntry>. The slots behind the last one that a hash can
// lead to are for entries that were pushed on; one more marks the end.
struct Slot {
    std::uint32_t hash;
    std::uint8_t probe;  // 0: empty
    alignas(8) std::uint16_t province;
    alignas(8) std::int32_t source;
    std::int64_t cost, length;
    std::int32_t borders;
};
static_assert(sizeof(Slot) == 0x30 && offsetof(Slot, province) == 8 && offsetof(Slot, source) == 0x10 && offsetof(Slot, length) == 0x20 && offsetof(Slot, borders) == 0x28);
struct Table {
    Slot* slots;
    std::int32_t count, mask;
    std::uint8_t farthest;
    float load;
    void* allocator;

    std::int32_t places() const { return mask + 1 + farthest; }
};
static_assert(sizeof(Table) == 0x20 && offsetof(Table, load) == 0x14);

class Result {
    struct Entry {
        std::int64_t cost, length;
        std::uint16_t place, province;
        std::int16_t source;
        std::uint8_t probe, borders;
    };
    static_assert(sizeof(Entry) == 24);
    std::vector<Entry> entries_;
    std::int32_t mask_ = 0;

public:
    std::size_t size() const { return entries_.size(); }
    std::int32_t mask() const { return mask_; }

    // False: does not fit into the short form.
    bool take(const Table& t) {
        entries_.clear();
        entries_.reserve(static_cast<std::size_t>(t.count));
        mask_ = t.mask;
        if (t.count && t.places() > 0xffff) return false;
        for (std::int32_t i = 0; t.count && i < t.places(); ++i) {
            const auto& s = t.slots[i];
            if (!s.probe) continue;
            entries_.push_back({s.cost, s.length, static_cast<std::uint16_t>(i), s.province, static_cast<std::int16_t>(s.source), s.probe, static_cast<std::uint8_t>(s.borders)});
            if (entries_.back().source != s.source || entries_.back().borders != s.borders || s.hash != s.province) return false;
        }
        return entries_.size() == static_cast<std::size_t>(t.count);
    }

    // The table has to be empty. grow(table, bits) makes it 1 << bits slots large. False: it is not as
    // large then as the one the result was taken from; nothing has been put in.
    template<class Grow>
    bool put(Table& t, Grow&& grow) const {
        if (entries_.empty()) return true;
        if (t.mask < mask_) grow(t, 32 - __builtin_clz(static_cast<std::uint32_t>(mask_)));
        if (t.mask != mask_) return false;
        for (const auto& e : entries_) {
            auto& s = t.slots[e.place];
            s.hash = s.province = e.province, s.probe = e.probe, s.source = e.source, s.cost = e.cost, s.length = e.length, s.borders = e.borders;
        }
        t.count = static_cast<std::int32_t>(entries_.size());
        return true;
    }
};

// Whether both hold the same; the order may differ.
inline bool same(const Table& a, const Table& b) {
    if (a.count != b.count) return false;
    std::vector<const Slot*> known(std::size_t{1} << 16);
    for (std::int32_t i = 0; a.count && i < a.places(); ++i)
        if (a.slots[i].probe) known[a.slots[i].province] = &a.slots[i];
    for (std::int32_t i = 0; b.count && i < b.places(); ++i) {
        const auto& s = b.slots[i];
        if (!s.probe) continue;
        const auto* o = known[s.province];
        if (!o || o->source != s.source || o->cost != s.cost || o->length != s.length || o->borders != s.borders) return false;
    }
    return true;
}

} // namespace v3mac::sea_distance
