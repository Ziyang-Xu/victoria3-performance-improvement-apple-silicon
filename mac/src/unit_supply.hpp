#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Which units of a formation consume the same goods. A unit is known by the fields that
// CalcUnitSupplyGoods and its consumption multiplier read; units from different barracks still share
// an entry when their type, their strength and their multiplier agree.
namespace v3mac::unit_supply {

struct Unit {
    const void *type, *group;       // group: whose modifiers count once the unit is fully organised
    std::int64_t manpower;
    std::uint32_t country, building, formation;
    bool organised;
    bool operator==(const Unit&) const = default;
};

// Slots of what was calculated in one formation: up to `Slots` different results, reached by up to
// `Units` different units.
template<std::size_t Units, std::size_t Slots>
class Index {
    static constexpr std::size_t kTable = std::bit_ceil(Units * 2);
    struct Known { Unit unit; std::uint32_t slot; } known_[Units];
    struct Slot { const void* type; std::int64_t manpower, multiplier; } slots_[Slots];
    std::uint16_t table_[kTable] = {};  // 1 + where in known_
    std::size_t units_ = 0, used_ = 0;
    static_assert(Units < 0xffff);

    static std::size_t hash(const Unit& unit) {
        auto value = reinterpret_cast<std::uintptr_t>(unit.type) ^ std::uint64_t{unit.building} << 32;
        value = (value ^ static_cast<std::uint64_t>(unit.manpower) << 1 ^ unit.organised) * 0x9e3779b97f4a7c15;
        return value >> 40 & (kTable - 1);
    }

public:
    static constexpr std::size_t kNone = ~std::size_t{0};
    void clear() {
        if (units_) std::memset(table_, 0, sizeof(table_));
        units_ = used_ = 0;
    }
    std::size_t size() const { return used_; }
    std::size_t units() const { return units_; }

    // The slot of the unit and whether it is new, that is, still to be calculated. kNone if there is
    // no room. `multiplier` is only called for units not seen before.
    template<class Multiplier>
    std::size_t find(const Unit& unit, bool& fresh, Multiplier&& multiplier) {
        fresh = false;
        auto at = hash(unit);
        for (; table_[at]; at = (at + 1) & (kTable - 1))
            if (const auto& known = known_[table_[at] - 1]; known.unit == unit) return known.slot;
        if (units_ == Units) return kNone;
        const std::int64_t value = multiplier();
        std::size_t slot = 0;
        while (slot < used_ && !(slots_[slot].type == unit.type && slots_[slot].manpower == unit.manpower && slots_[slot].multiplier == value)) ++slot;
        if (slot == Slots) return kNone;
        if (slot == used_) {
            slots_[used_++] = {unit.type, unit.manpower, value};
            fresh = true;
        }
        known_[units_++] = {unit, static_cast<std::uint32_t>(slot)};
        table_[at] = static_cast<std::uint16_t>(units_);
        return slot;
    }
};

} // namespace v3mac::unit_supply
