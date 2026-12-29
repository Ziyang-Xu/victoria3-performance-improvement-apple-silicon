#pragma once
// Picks the pops of one state that may move to a target state (CTickTask_ProcessEconomicMigration,
// 1.15.3 arm64). For every culture and every target state the game walks the whole pop list again
// and repeats the same tests; only the number of people still free to move changes in between.
// Here the tests run once per culture. Free of game dependencies.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::migration_scan {

struct Entry {
    const void* pop;
    std::int64_t left;  // people who can still move
};

class Candidates {
public:
    void forget() { fresh_ = false; }

    // The first entry in [at, end) with people left that passes the tests, or `end`. The first call
    // after forget() must come from the start of the list.
    template<class Suits>  // bool(const void* pop), must not change until the next forget()
    Entry* next(Entry* at, Entry* end, Suits suits) {
        if (!fresh_) {
            fresh_ = true;
            first_ = at;
            place_ = 0;
            found_.clear();
            for (Entry* e = at; e != end; ++e)
                if (e->left >= 1 && suits(e->pop)) found_.push_back(static_cast<std::uint32_t>(e - at));
        }
        const auto from = static_cast<std::size_t>(at - first_);
        if (place_ && found_[place_ - 1] >= from) place_ = 0;  // the walk started over for the next target
        for (; place_ < found_.size(); ++place_)
            if (found_[place_] >= from && first_[found_[place_]].left >= 1) return first_ + found_[place_++];
        return end;
    }

private:
    std::vector<std::uint32_t> found_;
    Entry* first_ = nullptr;
    std::size_t place_ = 0;  // everything before it lies before the current position of the walk
    bool fresh_ = false;
};

} // namespace v3mac::migration_scan
