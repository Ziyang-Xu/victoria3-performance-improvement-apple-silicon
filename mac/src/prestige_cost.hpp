#pragma once
#include "fixed.hpp"
#include "read.hpp"
#include <cstdint>

// CGoodsPool::CalcTotalPrestigeGoodCostFraction: how much of the cost of these goods is paid for
// prestige goods. Most pools have none, and then the game still adds up the cost of all the others.
namespace v3mac::prestige_cost {

constexpr std::uint8_t kAll = 4;           // categories
constexpr std::size_t kPrestige = 0x20;    // an entry: +0 good (int16), +8 three amounts; sorted by good

inline std::int64_t cost(const void* good) {  // CGoods::GetCost
    const auto value = read<std::int16_t>(good, 0x34);
    return value < 1 ? fixed::kOne : value * fixed::kOne;
}

template<class Goods>  // goods[index] is the CGoods
std::int64_t fraction(const void* pool, std::uint8_t category, Goods&& goods) {
    const auto entries = read<std::int32_t>(pool, 0x3c);
    if (entries < 1) return 0;
    const auto* entry = read<const std::uint8_t*>(pool, 0x30);
    const auto* const end = entry + entries * kPrestige;
    const auto* amounts = read<const std::int64_t*>(pool, 8);
    std::int64_t all = 0, prestige = 0;
    for (int word = 0; word < 2; ++word) {
        for (auto bits = read<std::uint64_t>(pool, 0x20 + word * 8); bits; bits &= bits - 1) {
            const int index = word * 64 + __builtin_ctzll(bits);
            const void* good = goods[index];
            if (category != kAll && read<std::uint8_t>(good, 0x31) != category) continue;
            const auto price = cost(good);
            all = fixed::wrap_add(all, fixed::mul(price, amounts[index]));
            while (entry < end && read<std::int16_t>(entry, 0) < index) entry += kPrestige;
            if (entry < end && read<std::int16_t>(entry, 0) == index)
                prestige = fixed::wrap_add(prestige, fixed::mul(price, read<std::int64_t>(entry, 8) + read<std::int64_t>(entry, 0x10) + read<std::int64_t>(entry, 0x18)));
        }
    }
    return all < 1 || prestige < 1 ? 0 : fixed::div(prestige, all);
}

} // namespace v3mac::prestige_cost
