// Tests migration_sort.hpp against std::stable_sort with the comparator of the native code (100c516bc).
#include "../src/migration_sort.hpp"
#include <cstdio>
#include <random>

using v3mac::migration_sort::Item;

int main() {
    struct State { std::int64_t score; std::uint32_t id; };
    std::mt19937_64 random(1);
    long checks = 0, failures = 0, scored = 0;
    for (int round = 0; round < 60000; ++round) {
        const std::size_t count = round < 4000 ? static_cast<std::size_t>(round % 1000) : random() % 40;
        const std::int64_t range = round % 3 ? 1 + static_cast<std::int64_t>(random() % 12) : INT64_C(1) << 40;  // many ties, or few
        std::vector<State> states(count);
        for (std::size_t i = 0; i < count; ++i)
            states[i] = {static_cast<std::int64_t>(random()) % range, static_cast<std::uint32_t>(i) | (round % 5 ? 0u : 0xff000000u)};
        if (count > 2 && round % 7 == 0) states[0].score = INT64_MIN, states[1].score = INT64_MAX;
        std::vector<void*> ours(count);
        for (std::size_t i = 0; i < count; ++i) ours[i] = &states[i];
        std::shuffle(ours.begin(), ours.end(), random);
        auto native = ours;
        std::stable_sort(native.begin(), native.end(), [](void* a, void* b) {
            const auto *x = static_cast<State*>(a), *y = static_cast<State*>(b);
            return x->score == y->score ? x->id < y->id : x->score > y->score;
        });
        scored = 0;
        v3mac::migration_sort::sort(ours.data(), ours.data() + count, [&](void* p) {
            ++scored;
            const auto* s = static_cast<State*>(p);
            return Item{s->score, s->id, p};
        });
        ++checks;
        if (ours != native || scored != (count < 2 ? 0 : static_cast<long>(count))) ++failures;
    }
    std::printf("migration_sort_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
