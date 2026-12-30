#pragma once
// Linear search for the number CCombatUnitManager::GenerateUnitNumber picks (1.15.3 arm64). The
// native code sorts the numbers in use, removes duplicates and returns i + 1 for the first sorted
// value above i + 1, or the number of distinct values plus one. Free of game dependencies.
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::unit_number {

// That result equals the smallest t >= 1 with fewer than t distinct values <= t, where zero and
// negative values count too. Add at most `count` values, in any order; asking in between is fine.
class Search {
public:
    explicit Search(std::size_t count = 0) { restart(count); }
    Search(const Search&) = delete;

    void restart(std::size_t count) {
        limit_ = count + 1, zero_ = 0;
        negative_.clear();
        const auto words = limit_ / 64 + 1;
        if (words > kInline) large_.assign(words, 0), bits_ = large_.data();
        else std::fill_n(bits_ = inline_, words, 0);
    }
    std::size_t capacity() const { return limit_ - 1; }

    void add(std::int32_t value) {
        if (value < 0) negative_.push_back(value);  // never seen in game; may allocate
        else if (!value) zero_ = 1;
        else if (static_cast<std::size_t>(value) <= limit_) bits_[value / 64] |= std::uint64_t{1} << value % 64;
    }
    std::int32_t result() {
        std::sort(negative_.begin(), negative_.end());
        negative_.erase(std::unique(negative_.begin(), negative_.end()), negative_.end());
        std::size_t used = zero_ + negative_.size();
        if (!used)  // as ever: the first number nobody has
            for (std::size_t word = 0;; ++word)
                if (const auto free = ~bits_[word] & ~std::uint64_t{!word}) return static_cast<std::int32_t>(word * 64 + static_cast<std::size_t>(std::countr_zero(free)));
        for (std::size_t t = 1;; ++t) {  // ends by limit_, which exceeds the number of values
            used += bits_[t / 64] >> t % 64 & 1;
            if (used < t) return static_cast<std::int32_t>(t);
        }
    }

private:
    static constexpr std::size_t kInline = 128;  // up to 8190 values without the heap
    std::size_t limit_, zero_;
    std::uint64_t inline_[kInline];
    std::uint64_t* bits_;
    std::vector<std::uint64_t> large_;
    std::vector<std::int32_t> negative_;
};

} // namespace v3mac::unit_number
