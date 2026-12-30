// What an order takes of the points, against the plain formula in wide numbers, and the search in the
// game's tables.
#include "../src/after_order.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace v3mac::after_order;

int main() {
    std::mt19937_64 random(7);
    const auto pick = [&](std::int64_t most) { return static_cast<std::int64_t>(random() % static_cast<std::uint64_t>(most + 1)); };
    std::uint64_t checks = 0, failed = 0;
    const auto expect = [&](bool good) { ++checks, failed += !good; };
    for (int i = 0; i < 300000; ++i) {
        const auto left = pick(100000000), most = pick(10000000), points = pick(i & 1 ? 20000000 : 200000), efficiency = i % 50 ? pick(300000) : 0;
        const auto times = [](std::int64_t a, std::int64_t b) { return static_cast<std::int64_t>(static_cast<__int128>(a) * b / 100000); };
        const auto limit = std::min(most, points), goal = std::min(most, left);
        std::int64_t taken = limit, speed = 0;
        if (efficiency) {
            const auto needed = static_cast<std::int64_t>(static_cast<__int128>(goal) * 100000 / efficiency);
            taken = std::min(limit, needed);
            speed = times(taken, efficiency);
            if (needed < limit && goal > speed) taken += goal - speed, speed = goal;
        }
        const auto got = share(left, most, points, efficiency);
        expect(got.speed == speed && got.points == taken);
        expect(got.speed <= goal && got.points >= 0);
        if (efficiency) expect(wanted(left, most, efficiency) == share(left, most, most, efficiency).points);
    }
    expect(wanted(100, 100, 0) == 0 && wanted(100, 100, -5) == 0);

    // A table as the game fills it: linear probing, the distance from the first choice in each slot.
    constexpr std::size_t kSlot = 0x28, kMask = 255;
    std::vector<char> slots((kMask + 40) * kSlot);
    struct { char* data; std::int32_t count; std::uint32_t mask; } table{slots.data(), 0, kMask};
    std::vector<std::uint32_t> inside;
    for (int i = 0; i < 180; ++i) {
        const auto id = static_cast<std::uint32_t>(random());
        std::uint8_t distance = 1;
        char* slot = slots.data() + (hash(id) & kMask) * kSlot;
        auto carried = id;
        for (;; slot += kSlot, ++distance) {
            const auto there = v3mac::read<std::uint8_t>(slot, 4);
            if (there >= distance) continue;
            auto old = v3mac::read<std::uint32_t>(slot, 8);
            std::memcpy(slot + 8, &carried, 4), slot[4] = static_cast<char>(distance);
            if (!there) break;
            carried = old, distance = there;
        }
        inside.push_back(id);
    }
    for (const auto id : inside) {
        const char* slot = find(&table, kSlot, 4, 8, id);
        expect(slot && v3mac::read<std::uint32_t>(slot, 8) == id);
        const auto other = id ^ 0x5a5a5a5a;
        slot = find(&table, kSlot, 4, 8, other);
        expect(!slot);
    }
    std::printf("after_order: %llu checks, %llu failed\n", static_cast<unsigned long long>(checks), static_cast<unsigned long long>(failed));
    return failed ? 1 : 0;
}
