#undef NDEBUG
#include "../src/communities.hpp"
#include <cassert>
#include <cstdio>

using namespace v3mac::communities;

int main() {
    int checks = 0;
    // The turn as the game computes it: the difference of the two remainders, wrapped into 0…27.
    for (std::int32_t hours = 0; hours < 6 * 28 * 3; ++hours)
        for (std::uint32_t id = 0x5000000; id < 0x5000000 + 60; ++id, ++checks) {
            int left = hours / 6 % 28 - static_cast<int>(id % 28);
            if (left < 0) left += 28;
            assert(due(hours, id) == (left == 0));
        }
    Cultures table;
    std::uint32_t culture = 0;
    assert(!table.get(7, culture) && !table.get(0, culture));
    table.set(7, 42);
    assert(table.get(7, culture) && culture == 42);
    assert(!table.get(0x1000007, culture));  // the successor in the same place
    table.set(0x1000007, 3);
    assert(!table.get(7, culture) && table.get(0x1000007, culture) && culture == 3);
    table.set(9, kNobody);
    assert(!table.get(9, culture));
    table.clear();
    assert(!table.get(0x1000007, culture));
    assert(Cultures::fits(0xff0fffff) && !Cultures::fits(0x100000));
    std::printf("communities: %d checks\n", checks);
}
