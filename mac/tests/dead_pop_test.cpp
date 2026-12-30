#include "../src/dead_pop.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

int main() {
    std::mt19937_64 random(3);
    std::uint64_t checks = 0, missing = 0, failures = 0;
    for (std::size_t size = 0; size < 200; ++size)
        for (int round = 0; round < 500; ++round) {
            std::vector<std::uint64_t> list(size);
            for (auto& v : list) v = random() % 4 ? random() : (random() % 40) << 32;  // equal halves must not match
            const std::uint64_t wanted = size && random() % 4 ? list[random() % size] : random() % 40;
            const auto expected = std::find(list.begin(), list.end(), wanted);
            const auto* found = v3mac::dead_pop::find(list.data(), size, wanted);
            ++checks;
            missing += expected == list.end();
            failures += expected == list.end() ? found != nullptr : found != list.data() + (expected - list.begin());
        }
    std::printf("dead_pop_test: %llu checks, %llu missing, %llu failures\n", static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(missing), static_cast<unsigned long long>(failures));
    return failures || !missing;
}
