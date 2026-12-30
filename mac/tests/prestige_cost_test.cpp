// Compares fraction() with a literal version of the game's loop: every good looked up on its own.
#include "../src/prestige_cost.hpp"
#include <cstdio>
#include <random>
#include <vector>

using namespace v3mac;

int main() {
    constexpr int kGoods = 100;
    struct alignas(8) Good { std::uint8_t bytes[0x40]; };
    struct alignas(8) Entry { std::uint8_t bytes[0x20]; };
    std::mt19937_64 random(11);
    const auto pick = [&](std::int64_t n) { return static_cast<std::int64_t>(random() % static_cast<std::uint64_t>(n)); };
    std::vector<Good> goods(kGoods);
    std::vector<const void*> list;
    for (auto& good : goods) {
        const auto price = static_cast<std::int16_t>(pick(120) - 5);
        const auto category = static_cast<std::uint8_t>(pick(4));
        std::memcpy(good.bytes + 0x34, &price, 2);
        std::memcpy(good.bytes + 0x31, &category, 1);
        list.push_back(&good);
    }
    std::uint64_t failures = 0, none = 0, positive = 0;
    constexpr int kRounds = 300000;
    for (int round = 0; round < kRounds; ++round) {
        std::vector<std::int64_t> amounts(kGoods);
        std::vector<Entry> entries;
        std::uint64_t bits[2]{};
        const auto scale = std::int64_t{1} << (4 + pick(44));
        for (int i = 0; i < kGoods; ++i) {
            if (pick(3)) continue;
            bits[i / 64] |= std::uint64_t{1} << (i & 63);
            amounts[i] = pick(scale) - (pick(20) ? 0 : scale / 2);
        }
        if (pick(4))
            for (int i = 0; i < kGoods; ++i) {
                if (pick(8)) continue;  // not always one of the goods in the pool
                Entry entry{};
                const auto good = static_cast<std::int16_t>(i);
                const std::int64_t parts[3] = {pick(scale), pick(scale) - scale / 8, pick(scale)};
                std::memcpy(entry.bytes, &good, 2);
                std::memcpy(entry.bytes + 8, parts, 24);
                entries.push_back(entry);
            }
        alignas(8) std::uint8_t pool[0x50]{};
        const auto* a = amounts.data();
        const auto* e = entries.data();
        const auto n = static_cast<std::int32_t>(entries.size());
        std::memcpy(pool + 8, &a, 8);
        std::memcpy(pool + 0x20, bits, 16);
        std::memcpy(pool + 0x30, &e, 8);
        std::memcpy(pool + 0x3c, &n, 4);
        const auto category = static_cast<std::uint8_t>(pick(5));

        std::int64_t all = 0, prestige = 0;
        for (int i = 0; i < kGoods; ++i) {
            if (!(bits[i / 64] >> (i & 63) & 1)) continue;
            if (category != 4 && goods[i].bytes[0x31] != category) continue;
            const auto price = prestige_cost::cost(&goods[i]);
            all = fixed::wrap_add(all, fixed::mul(price, amounts[i]));
            for (const auto& entry : entries)
                if (read<std::int16_t>(&entry, 0) == i)
                    prestige = fixed::wrap_add(prestige, fixed::mul(price, read<std::int64_t>(&entry, 8) + read<std::int64_t>(&entry, 16) + read<std::int64_t>(&entry, 24)));
        }
        const auto expected = all < 1 || prestige < 1 ? 0 : fixed::div(prestige, all);
        const auto result = prestige_cost::fraction(pool, category, list);
        failures += result != expected;
        none += !n;
        positive += result > 0;
    }
    std::printf("prestige_cost_test: %d checks, %llu without prestige goods, %llu above zero, %llu failures\n", kRounds, none, positive, failures);
    return failures != 0;
}
