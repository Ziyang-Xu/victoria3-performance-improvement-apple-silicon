// Tests migrant_sort.hpp against a plain stable sort: lists in order with some more at the end, and any others.
#include "../src/migrant_sort.hpp"
#include <cstdio>
#include <random>

using namespace v3mac::migrant_sort;

int main() {
    std::mt19937 random(11);
    long checks = 0, failures = 0;
    for (int round = 0; round < 4000; ++round) {
        const std::size_t count = random() % (round % 10 ? 300 : 5000);
        const std::uint32_t range = round % 3 ? (round % 3 == 1 ? 40u : 70000u) : 0xffffffffu;
        std::vector<Migrants> migrants(count);
        for (auto& m : migrants) {
            m.key = static_cast<std::uint32_t>(random()) % range;
            for (auto& byte : m.rest) byte = static_cast<unsigned char>(random());
        }
        const auto added = round % 4 ? std::min<std::size_t>(count, random() % 60) : count;
        std::stable_sort(migrants.begin(), migrants.end() - static_cast<std::ptrdiff_t>(added), before);
        auto expected = migrants;
        std::stable_sort(expected.begin(), expected.end(), before);
        const auto moved = sort(migrants.data(), count);
        ++checks;
        if (moved > added || (count && std::memcmp(static_cast<const void*>(migrants.data()), expected.data(), count * sizeof(Migrants)))) ++failures;
    }
    std::printf("migrant_sort: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
