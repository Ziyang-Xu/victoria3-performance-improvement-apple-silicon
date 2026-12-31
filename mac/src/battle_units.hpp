#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// Which units take part in a battle, so that asking for one does not mean going through all of them.
namespace v3mac::battle_units {

class Marks {
public:
    // False if two of them share a place, or a number is out of the ordinary. Then nothing is marked.
    bool set(const std::uint32_t* units, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t place = units[i] & 0xffffff;
            if (place >= kMost || (place < marks_.size() && marks_[place] != kNone && marks_[place] != units[i])) return clear(units, i), false;
            if (place >= marks_.size()) marks_.resize(place + 1024, kNone);
            marks_[place] = units[i];
        }
        return true;
    }
    void clear(const std::uint32_t* units, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) marks_[units[i] & 0xffffff] = kNone;
    }
    bool has(std::uint32_t unit) const {
        const std::size_t place = unit & 0xffffff;
        return place < marks_.size() && marks_[place] == unit && unit != kNone;
    }

private:
    static constexpr std::uint32_t kNone = 0xffffffff;
    static constexpr std::size_t kMost = 1 << 22;
    std::vector<std::uint32_t> marks_;  // by place in the game's table of units: its number
};

} // namespace v3mac::battle_units
