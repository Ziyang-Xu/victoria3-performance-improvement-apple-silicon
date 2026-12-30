#undef NDEBUG
#include "../src/dependents.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>

using namespace v3mac;

int main() {
    std::mt19937_64 random(7);
    int checks = 0;
    for (; checks < 200000; ++checks) {
        const auto share = static_cast<fixed::I>(random() % 500000);
        const auto people = static_cast<fixed::I>(random() % (checks % 2 ? 2000 : 400000));
        const auto exact = static_cast<__int128>(share) * people / fixed::kOne;  // both are positive
        assert(dependents::weight(share, people) == static_cast<fixed::I>(static_cast<std::int32_t>(exact)) * fixed::kOne);
        const auto left = static_cast<fixed::I>(random() % 5000) + 1, least = static_cast<fixed::I>(random() % 1000000);
        const auto part = dependents::portion(people, share, least, left);
        assert(part <= left && (part == left || part >= least / fixed::kOne) && (part == left || part >= static_cast<fixed::I>(exact)));
    }
    assert(dependents::weight(50000, 3) == 100000 && dependents::weight(-50000, 3) == -200000 && dependents::weight(-100000, 3) == -300000);
    assert(dependents::weight(100000, fixed::I{1} << 32) == 0);  // 32 bits
    std::printf("dependents: %d checks\n", checks);
}
