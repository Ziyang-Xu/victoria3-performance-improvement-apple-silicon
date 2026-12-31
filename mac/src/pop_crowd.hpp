#pragma once
#include "pop_column.hpp"
#include <array>
#include <atomic>

// All pops of a state in one block, sorted by culture and otherwise in the order of the game's lists. It
// is made from the columns of the state, and has to be made anew when one of them changes. Beside each pop
// stands a word that its user may fill in, 0 for nothing; the column keeps a copy for the next block.
namespace v3mac {

class PopCrowd {
public:
    struct Member { char* pop; const void* faith; std::uint64_t word; std::uint32_t number, origin; };  // origin: the column, then 24 bits for the place
    struct Group { std::uint32_t culture, begin, end; };

    // `column(i)` for i below `count` gives a column or nullptr.
    template<class Column> void make(std::int32_t count, Column&& column) {
        std::size_t total = 0;
        for (std::int32_t i = 0; i < count; ++i) if (const PopColumn* const c = column(i)) total += c->size();
        valid_ = true;
        // First how many there are of each culture, then where each goes.
        groups_.clear();
        slots_.fill(0);
        at_.resize(total);
        std::size_t n = 0;
        for (std::int32_t i = 0; i < count; ++i) {
            const PopColumn* const c = column(i);
            if (!c) continue;
            for (std::size_t k = 0; k < c->size(); ++k) {
                const auto group = group_of(c->cultures()[k]);
                ++groups_[group].end;
                at_[n++] = group;
            }
        }
        std::uint32_t begin = 0;
        for (auto& group : groups_) {
            const auto size = group.end;
            group.begin = group.end = begin;
            begin += size;
        }
        members_.resize(total);
        n = 0;
        for (std::int32_t i = 0; i < count; ++i) {
            const PopColumn* const c = column(i);
            if (!c) continue;
            for (std::size_t k = 0; k < c->size(); ++k)
                members_[groups_[at_[n++]].end++] = {c->pops()[k], c->faiths()[k], c->words()[k], c->numbers()[k], static_cast<std::uint32_t>(i) << 24 | static_cast<std::uint32_t>(k)};
        }
    }
    // Those of a culture; begin == end if there are none.
    Group find(std::uint32_t culture) const {
        for (auto slot = first_slot(culture);; slot = (slot + 1) % kSlots) {
            if (!slots_[slot]) return {culture, 0, 0};
            if (const auto& group = groups_[slots_[slot] - 1u]; group.culture == culture) return group;
        }
    }
    Member* members() { return members_.data(); }
    bool valid() const { return valid_; }
    void forget() { valid_ = false; }  // a column was changed, or a word in it
    std::size_t size() const { return members_.size(); }

private:
    static constexpr std::size_t kSlots = 1024;
    static std::size_t first_slot(std::uint32_t culture) { return culture * 0x9e3779b1u >> 22; }
    std::uint16_t group_of(std::uint32_t culture) {
        for (auto slot = first_slot(culture);; slot = (slot + 1) % kSlots) {
            if (!slots_[slot]) {
                if (groups_.size() == kSlots - 1) __builtin_trap();  // there are some 300 cultures
                groups_.push_back({culture, 0, 0});
                slots_[slot] = static_cast<std::uint16_t>(groups_.size());
                return static_cast<std::uint16_t>(groups_.size() - 1);
            }
            if (groups_[slots_[slot] - 1u].culture == culture) return static_cast<std::uint16_t>(slots_[slot] - 1);
        }
    }

    std::vector<Member> members_;
    std::vector<Group> groups_;
    std::vector<std::uint16_t> at_;
    std::array<std::uint16_t, kSlots> slots_{};  // by culture: 1 + its group
    bool valid_ = false;
};

// One bit for each number of a pop: something about it changed. Set on any thread, cleared by who looks.
class PopMarks {
public:
    static constexpr std::uint32_t kPops = 1 << 24;
    void set(std::uint32_t number) {
        auto& word = words_[(number & 0xffffff) / 64];
        const auto bit = std::uint64_t{1} << number % 64;
        if (!(word.load(std::memory_order_relaxed) & bit)) word.fetch_or(bit, std::memory_order_relaxed);
    }
    bool has(std::uint32_t number) const { return words_[(number & 0xffffff) / 64].load(std::memory_order_relaxed) >> number % 64 & 1; }
    void clear(std::uint32_t number) { words_[(number & 0xffffff) / 64].fetch_and(~(std::uint64_t{1} << number % 64), std::memory_order_acquire); }

private:
    std::atomic<std::uint64_t> words_[kPops / 64];
};

} // namespace v3mac
