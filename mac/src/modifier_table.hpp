#pragma once
#include "fixed.hpp"
#include "read.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>

// The game's map from a modifier type to its value: open addressing, where every slot stores its
// distance from the slot the key hashes to, plus one; zero means empty.
namespace v3mac {

struct ModifierKey {
    std::uint16_t type;
    std::uint32_t hash;  // FNV-1a over the two bytes, once for all tables
    explicit ModifierKey(std::uint16_t t)
        : type(t), hash((((0x811c9dc5u ^ (t & 0xff)) * 0x1000193u) ^ (t >> 8)) * 0x1000193u) {}
};

struct ModifierTable {
    const std::uint8_t* slots;
    std::int32_t mask;

    static constexpr std::size_t kSlot = 0x18;  // +4 distance, +8 type, +0x10 value

    static ModifierTable at(const void* map) { return {read<const std::uint8_t*>(map, 0), read<std::int32_t>(map, 0xc)}; }
    // Of NJominiModifier::CObjectModifier and of CDatabaseModifier behind a name.
    static ModifierTable of_object(const void* modifier) { return at(static_cast<const std::uint8_t*>(modifier) + 0x10); }

    std::int64_t operator[](const ModifierKey& key) const {
        const auto* slot = slots + static_cast<std::ptrdiff_t>(static_cast<std::int32_t>(key.hash) & mask) * static_cast<std::ptrdiff_t>(kSlot);
        for (std::uint8_t distance = 1; slot[4] >= distance && distance; ++distance, slot += kSlot)
            if (read<std::uint16_t>(slot, 8) == key.type) return read<std::int64_t>(slot, 0x10);
        return 0;
    }
};

// The same map, to be changed.
struct ModifierSlot {
    std::uint32_t hash;
    std::uint8_t distance;
    alignas(8) std::uint16_t type;
    std::int64_t value;
};
static_assert(sizeof(ModifierSlot) == ModifierTable::kSlot);

struct ModifierMap {
    ModifierSlot* slots;
    std::int32_t count, mask;
    std::uint8_t longest;  // distance; so many more slots follow the last one a key can hash to
    float load;
    void* allocator;

    // Slots are used at random, so asking about each one costs a wrong guess of the processor every
    // other time.
    void clear() {
        for (auto* slot = slots; count > 0; ++slot) {
            count -= slot->distance != 0;
            slot->distance = 0;
        }
    }

    void erase(ModifierSlot* slot) {
        for (; slot[1].distance > 1; ++slot) {
            slot[0] = slot[1];
            --slot[0].distance;
        }
        slot->distance = 0;
        --count;
    }

    // Puts a new entry at `slot`, where the search for it ended after `distance` steps. False, and
    // nothing done, if the table has to grow for it.
    bool insert(ModifierSlot* slot, std::uint32_t hash, std::uint8_t distance, std::uint16_t type, std::int64_t value) {
        if (longest < distance || static_cast<float>(count + 1) / static_cast<float>(mask) > load) return false;
        if (slot->distance) {
            auto moved = static_cast<std::uint8_t>(slot->distance + 1);
            for (auto* next = slot + 1; next->distance; ++next) {
                if (next->distance < moved) moved = static_cast<std::uint8_t>(next->distance + 1);
                else if (++moved > longest) return false;
            }
            ModifierSlot carried = *slot;
            ++carried.distance;
            for (auto* next = slot + 1;; ++next, ++carried.distance) {
                if (next->distance >= carried.distance) continue;
                const ModifierSlot other = *next;
                *next = carried;
                if (!other.distance) break;
                carried = other;
            }
        }
        *slot = {hash, distance, type, value};
        ++count;
        return true;
    }
};
static_assert(sizeof(ModifierMap) == 0x20);

// How large a table for so many entries is, as a power of two: at most seven eighths full.
inline int power_for(std::int32_t entries) {
    const auto room = static_cast<std::uint32_t>(entries) + (static_cast<std::uint32_t>(entries) + 6) / 7;
    return room <= 8 ? 3 : 32 - __builtin_clz(room - 1);
}

// Adds factor times every entry of `from` whose type has one of the wanted categories, and returns
// how many there were. The game grows the table: grow(to, power of two) and
// emplace(to, key, value, factor, applied), which returns the slot of the new entry.
//
// The game makes room for every entry of `from`, wanted or not, and tables never shrink: characters
// end up with 1024 slots for 16 entries, and clearing or reading them means walking through 24 KB.
// Here only wanted entries count. That changes the order of the slots, but nothing in the game depends
// on it: whatever cares about the order sorts the entries first (ForEachSortedEntryConst).
template<class Grow, class Emplace>
std::int32_t add_modifiers(ModifierMap& to, const ModifierMap& from, std::int64_t factor, std::uint64_t wanted, const std::uint64_t* categories,
                           std::int32_t types, Grow&& grow, Emplace&& emplace) {
    constexpr std::ptrdiff_t kBatch = 256;
    const ModifierSlot* used[kBatch];
    std::int32_t applied = 0, left = from.count;
    const auto *at = from.slots, *const end = at + from.mask + 1 + from.longest;
    while (left > 0 && at < end) {
        int n = 0, chosen = 0;
        for (const auto* const stop = at + std::min(kBatch, end - at); at < stop; ++at) {  // about half the slots are empty: no branches
            used[n] = at;
            n += at->distance != 0;
        }
        left -= n;
        for (int i = 0; i < n; ++i) {
            const auto type = used[i]->type;
            used[chosen] = used[i];
            chosen += type < types && (categories[type] & wanted) != 0;
        }
        if (!chosen) continue;
        if (const int power = power_for(to.count + chosen); 1 << power > to.mask + 1) grow(to, power);
        for (int i = 0; i < chosen; ++i) {
            const auto& entry = *used[i];
            const auto by = factor == fixed::kOne ? entry.value : fixed::mul(factor, entry.value);
            const ModifierKey key(entry.type);
            auto* slot = to.slots + (static_cast<std::int32_t>(key.hash) & to.mask);
            std::uint8_t distance = 1;
            bool known = false;
            if (slot->distance) {
                do {
                    if ((known = slot->type == key.type)) break;
                    ++distance;
                    ++slot;
                } while (slot->distance >= distance);
            }
            if (known) {
                slot->value = fixed::wrap_add(slot->value, by);
                ++applied;
            } else if (to.insert(slot, key.hash, distance, key.type, by)) {
                ++applied;
            } else {
                slot = emplace(to, key, entry.value, factor, applied);
            }
            if (!slot->value) to.erase(slot);
        }
    }
    return applied;
}

} // namespace v3mac
