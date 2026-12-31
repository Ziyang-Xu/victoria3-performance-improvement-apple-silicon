// Tests battle_units.hpp against going through the list.
#include "../src/battle_units.hpp"
#include <algorithm>
#include <cstdio>
#include <random>

int main() {
    std::mt19937 random(7);
    v3mac::battle_units::Marks marks;
    long checks = 0, failures = 0, refused = 0;
    for (int round = 0; round < 20000; ++round) {
        std::vector<std::uint32_t> units;
        const std::uint32_t places = 1 + random() % 3000;
        for (std::size_t i = 0, n = random() % 200; i < n; ++i) units.push_back(random() % places | (random() % 8 ? 0 : random() % 3) << 24);
        if (random() % 50 == 0) units.push_back(0xffffffff);
        bool clash = false;
        for (const auto a : units) clash |= a == 0xffffffff || std::any_of(units.begin(), units.end(), [&](auto b) { return a != b && (a & 0xffffff) == (b & 0xffffff); });
        const bool set = marks.set(units.data(), units.size());
        failures += set == clash, refused += !set, ++checks;
        for (int i = 0; i < 100; ++i) {
            const auto unit = i ? random() % places | random() % 3 << 24 : 0xffffffff;
            const bool there = set && std::find(units.begin(), units.end(), unit) != units.end();
            failures += marks.has(unit) != there, ++checks;
        }
        if (set) marks.clear(units.data(), units.size());
    }
    std::printf("battle_units_test: %ld checks, %ld lists refused, %ld failures\n", checks, refused, failures);
    return failures || !refused;
}
