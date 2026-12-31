// Tests support_table.hpp against a transcription of the game's insertion (100a80984) and removal (100a2fc38),
// and the arithmetic of merge_support.hpp on a few pops worked out by hand.
#include "../src/merge_support.hpp"
#include "../src/support_table.hpp"
#include <cstdio>
#include <map>
#include <random>
#include <vector>

using namespace v3mac;
using support_table::Entry;
using support_table::Table;

namespace {

long checks = 0, failures = 0;
void expect(bool ok, const char* what) {
    ++checks;
    if (!ok && ++failures < 10) std::printf("FAIL %s\n", what);
}

struct Movements {
    std::vector<Entry> entries;
    std::int32_t used = 0, mask, most;
    Movements(int bits, int most) : entries((std::size_t{1} << bits) + static_cast<std::size_t>(most) + 1, Entry{7, 0, 0xdddddddd, -1}), mask((1 << bits) - 1), most(most) { entries.back().distance = 0xff; }
    Table view() { return {entries.data(), used, mask}; }

    bool insert(std::uint32_t movement, std::int64_t people) {
        const auto before = entries;
        std::size_t i = pop_set::hash(movement) & static_cast<std::uint32_t>(mask);
        for (int distance = 1; distance <= most; ++distance, ++i) {
            auto& e = entries[i];
            if (e.distance >= distance) continue;
            const Entry held = e;
            e.distance = static_cast<std::uint8_t>(distance), e.movement = movement, e.people = people;
            if (!held.distance) return ++used, true;
            distance = held.distance, movement = held.movement, people = held.people;
        }
        entries = before;
        return false;
    }
};

} // namespace

int main() {
    std::mt19937 random(1);
    for (int round = 0; round < 3000; ++round) {
        Movements m(3 + round % 4, 8);
        std::map<std::uint32_t, std::int64_t> expected;
        const std::uint32_t range = 1 + random() % 40, high = random() << 24;
        for (int step = 0; step < 200; ++step) {
            const std::uint32_t id = high + random() % range;
            Table t = m.view();
            auto* const e = support_table::find(t, id);
            const auto known = expected.find(id);
            expect((e != nullptr) == (known != expected.end()), "found");
            if (e && known != expected.end()) {
                expect(e->people == known->second, "people");
                support_table::erase(t, e);
                m.used = t.used;
                expected.erase(known);
            } else if (!e && m.used * 10 < m.mask * 8 && m.insert(id, step)) expected[id] = step;
        }
        std::map<std::uint32_t, std::int64_t> all;
        support_table::each(m.view(), [&](std::uint32_t id, std::int64_t people) { all[id] = people; });
        expect(all == expected, "each");
    }
    using namespace merge_support;
    expect(participants({100, 200}, 0) == 100, "no dependents");
    expect(participants({100, 200}, 25000) == 150, "a quarter of the dependents");
    expect(participants({100, 3}, 50000) == 102, "rounded up at a half");
    expect(participants({100, 3}, 200000) == 103, "no more than there are");
    expect(part(share({100, 200}, {100, 200}), 77) == 77, "everybody");
    expect(part(share({50, 100}, {100, 200}), 77) == 39, "half of 77");
    expect(part(share({1, 0}, {1000, 2000}), 77) == 0, "hardly anybody");
    expect(part(share({40000000, 80000000}, {60000000, 120000000}), 90000000) == 59999400, "beyond the range of a simple product");  // 0.66666
    expect(limited(-1, 5) == 0 && limited(9, 5) == 5 && limited(3, 5) == 3 && limited(3, -2) == -2, "limits");
    expect(!nobody({132, 400}, 33000), "as many workers as dependents taking part");
    expect(nobody({0, 400}, 0) && nobody({0, 0}, 33000) && !nobody({0, 400}, 33000) && !nobody({1, 0}, 0), "nobody takes part");
    std::printf("merge_support_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
