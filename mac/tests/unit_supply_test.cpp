// Index must send two units to the same slot exactly when their type, strength and multiplier agree,
// and give up (never answer wrongly) when it is full.
#include "../src/unit_supply.hpp"
#include <cstdio>
#include <map>
#include <random>
#include <tuple>

using namespace v3mac::unit_supply;

int main() {
    std::mt19937 random(1);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    static const char types[8] = {};
    std::uint64_t checks = 0, failures = 0, full = 0, asked = 0;
    Index<24, 6> index;
    for (int army = 0; army < 200000; ++army) {
        index.clear();
        std::map<std::tuple<const void*, std::int64_t, std::int64_t>, std::size_t> slots;
        const int variety = 1 + pick(6), count = pick(60), salt = pick(1000);
        for (int i = 0; i < count; ++i) {
            const Unit unit{types + pick(1 + variety / 3), types + pick(2), pick(variety) * 1000, 1, static_cast<std::uint32_t>(pick(variety)), 1, pick(4) != 0};
            // the game's multiplier depends on nothing but the fields of Unit
            const std::int64_t expected = (static_cast<const char*>(unit.group) - types + unit.building / 2 + unit.organised + salt) % 3;
            bool fresh, called = false;
            const auto slot = index.find(unit, fresh, [&] { called = true; return expected; });
            asked += called;
            ++checks;
            const std::tuple key{unit.type, unit.manpower, expected};
            const auto known = slots.find(key);
            if (slot == index.kNone) {
                ++full;
                if (fresh) ++failures;
            } else if (known == slots.end()) {
                if (!fresh || slot != slots.size()) ++failures;
                slots[key] = slot;
            } else if (fresh || known->second != slot) {
                ++failures;
            }
        }
        if (index.size() != slots.size()) ++failures;
    }
    std::printf("unit_supply_test: %llu checks, %llu multipliers, %llu without room, %llu failures\n", static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(asked), static_cast<unsigned long long>(full), static_cast<unsigned long long>(failures));
    return failures || !full;
}
