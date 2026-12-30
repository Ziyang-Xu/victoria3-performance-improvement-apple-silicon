#include "../src/dead_pop.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

namespace {

// Lists that pops join at the end and leave as in the game; the same address may come back.
void run(std::mt19937_64& random, std::uint64_t& checks, std::uint64_t& failures) {
    v3mac::dead_pop::Spots spots;
    for (int round = 0; round < 300; ++round) {
        std::vector<std::vector<std::uint64_t>> lists(1 + random() % 4);
        std::vector<std::uint64_t> free;
        for (std::uint64_t i = 1; i <= 1 + random() % 3000; ++i) free.push_back(i * (random() % 2 ? 0x300 : 0x40));
        std::sort(free.begin(), free.end());
        free.erase(std::unique(free.begin(), free.end()), free.end());
        std::shuffle(free.begin(), free.end(), random);
        const auto joining = 3 + random() % 5;
        for (int step = 0; step < 3000; ++step) {
            auto& list = lists[random() % lists.size()];
            if (random() % 10 < joining && !free.empty()) {
                list.push_back(free.back());
                free.pop_back();
                continue;
            }
            if (list.empty()) continue;
            const bool there = random() % 50;
            const auto at = random() % 3 ? random() % list.size() : list.size() - 1 - random() % std::min<std::size_t>(list.size(), 5);
            const std::uint64_t pop = there ? list[at] : 7;
            std::uint64_t looked;
            const auto* found = spots.find(list.data(), list.size(), pop, looked);
            ++checks;
            failures += found != (there ? list.data() + at : nullptr);
            if (!there) continue;
            list[at] = list.back(), list.pop_back();
            free.insert(free.begin() + static_cast<std::ptrdiff_t>(random() % (free.size() + 1)), pop);
        }
    }
}

} // namespace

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
    run(random, checks, failures);
    std::printf("dead_pop_test: %llu checks, %llu missing, %llu failures\n", static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(missing), static_cast<unsigned long long>(failures));
    return failures || !missing;
}
