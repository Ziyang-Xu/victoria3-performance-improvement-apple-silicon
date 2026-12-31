#pragma once
#include "read.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// The game keeps the pops of a state and type as a list of addresses. Beside it stand columns with what
// is most often asked of them, so that looking for some of them need not fetch every pop from memory.
//
// The list only grows at its end and loses pops from anywhere without changing their order. The column
// keeps the addresses it knows and compares them with the list before each use: what is gone is dropped,
// what is new is read. A pop's culture and number stay the same for as long as it is on a list; one that
// joins a list, perhaps again or at the address of an earlier one, has to be forgotten first.
namespace v3mac {

struct PopList { char* const* data; std::int32_t capacity, count; void* allocator; };  // CPdxArray<CPop*>

class PopColumn {
public:
    static constexpr std::size_t kNumber = 8, kCulture = 0x48;  // in the pop

    void match(const PopList& list) {
        const auto count = static_cast<std::size_t>(std::max(list.count, 0));
        auto done = alike(list.data, pops_.data(), std::min(count, pops_.size()));
        if (done == count && count == pops_.size()) return;
        // Those who are gone leave gaps: what follows them moves up, in long runs. Everything before `done` is right.
        std::size_t next = done;
        while (done < count) {
            const auto from = next + find(pops_.data() + next, pops_.size() - next, list.data[done]);
            if (from == pops_.size()) {  // new, so nobody moves up into its place
                if (next == pops_.size()) break;
                insert(done, list.data[done]), ++done, ++next;
                continue;
            }
            const auto run = alike(list.data + done, pops_.data() + from, std::min(count - done, pops_.size() - from));
            if (from != done) each_column([&](auto& column) { std::memmove(column.data() + done, column.data() + from, run * sizeof column[0]); });
            done += run, next = from + run;
        }
        each_column([&](auto& column) { column.resize(done); });
        for (; done < count; ++done) insert(done, list.data[done]);
    }
    void forget(const void* pop) {
        const auto at = find(pops_.data(), pops_.size(), pop);
        if (at < pops_.size()) pops_[at] = nullptr;
    }
    std::size_t size() const { return pops_.size(); }
    char* const* pops() const { return pops_.data(); }
    const std::uint32_t* cultures() const { return cultures_.data(); }
    const std::uint32_t* numbers() const { return numbers_.data(); }
    std::uint64_t times_read() const { return read_; }

private:
    template<class F> void each_column(F&& f) { f(pops_), f(cultures_), f(numbers_); }
    void insert(std::size_t at, char* pop) {
        const auto place = static_cast<std::ptrdiff_t>(at);
        pops_.insert(pops_.begin() + place, pop);
        cultures_.insert(cultures_.begin() + place, read<std::uint32_t>(pop, kCulture));
        numbers_.insert(numbers_.begin() + place, read<std::uint32_t>(pop, kNumber));
        ++read_;
    }
    // How many are the same from the start on.
    static std::size_t alike(char* const* a, char* const* b, std::size_t count) {
        std::size_t i = 0;
        for (; i + 16 <= count; i += 16) {
            std::uint64_t different = 0;
            for (std::size_t k = 0; k < 16; ++k) different |= reinterpret_cast<std::uint64_t>(a[i + k]) ^ reinterpret_cast<std::uint64_t>(b[i + k]);
            if (different) break;
        }
        while (i < count && a[i] == b[i]) ++i;
        return i;
    }
    static std::size_t find(char* const* data, std::size_t count, const void* wanted) {
        std::size_t i = 0;
        for (; i + 8 <= count; i += 8) {
            std::uint64_t found = 0;  // as wide as an address, for whole vectors
            for (std::size_t k = 0; k < 8; ++k) found |= std::uint64_t{data[i + k] == wanted};
            if (found) break;
        }
        for (; i < count; ++i) if (data[i] == wanted) return i;
        return count;
    }

    std::vector<char*> pops_;  // nullptr: forgotten
    std::vector<std::uint32_t> cultures_, numbers_;
    std::uint64_t read_ = 0;
};

} // namespace v3mac
