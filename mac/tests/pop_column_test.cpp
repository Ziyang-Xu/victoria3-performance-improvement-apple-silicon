// Tests pop_column.hpp against looking at every pop, while pops come, go and are replaced by others.
#include "../src/pop_column.hpp"
#include <cstddef>
#include <cstdio>
#include <memory>
#include <random>

int main() {
    using v3mac::PopColumn;
    struct Pop { std::uint64_t unused; std::uint32_t number, more[3]; const void* faith; char other[40]; std::uint32_t culture; };
    static_assert(offsetof(Pop, number) == PopColumn::kNumber && offsetof(Pop, culture) == PopColumn::kCulture && offsetof(Pop, faith) == PopColumn::kFaith);
    std::mt19937 random(5);
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
    const auto make = [&] { return Pop{0, random(), {}, reinterpret_cast<const void*>(8 + 8 * below(3)), {}, static_cast<std::uint32_t>(below(12))}; };
    long checks = 0, failures = 0;
    std::uint64_t fetched = 0, looked_at = 0;
    for (int round = 0; round < 300; ++round) {
        std::vector<std::unique_ptr<Pop>> all;
        for (std::size_t i = 0, n = 2 + below(400); i < n; ++i) all.push_back(std::make_unique<Pop>());
        std::vector<Pop*> list, away;
        for (auto& pop : all) *pop = make(), away.push_back(pop.get());
        PopColumn column;
        for (int step = 0; step < 3000; ++step) {
            const auto what = below(10);
            if (what < 3 && !away.empty()) {
                const auto i = below(away.size());
                auto* const pop = away[i];
                away.erase(away.begin() + static_cast<std::ptrdiff_t>(i));
                if (below(2)) *pop = make();  // another one at the same address
                column.joins(), list.push_back(pop);
            } else if (what < 6 && !list.empty()) {  // the order of the others stays
                const auto i = below(2) ? list.size() - 1 : below(list.size());
                away.push_back(list[i]), list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                const auto before = column.times_read();
                column.match({reinterpret_cast<char* const*>(list.data()), 0, static_cast<std::int32_t>(list.size()), nullptr});
                fetched += column.times_read() - before, looked_at += list.size();
                bool right = column.size() == list.size();
                for (std::size_t i = 0; right && i < list.size(); ++i)
                    right = column.pops()[i] == reinterpret_cast<char*>(list[i]) && column.cultures()[i] == list[i]->culture && column.numbers()[i] == list[i]->number && column.faiths()[i] == list[i]->faith;
                ++checks, failures += !right;
            }
        }
    }
    std::printf("pop_column_test: %ld checks, %llu of %llu pops fetched, %ld failures\n", checks, static_cast<unsigned long long>(fetched), static_cast<unsigned long long>(looked_at), failures);
    return failures || !checks || fetched * 4 > looked_at;
}
