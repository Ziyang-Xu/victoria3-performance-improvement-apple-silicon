#include "../src/day_lists.hpp"
#include <cstdio>
#include <random>

namespace {

struct Pop { std::uint32_t id; };

// The game: binary search by id, then everything behind moves.
void join(std::vector<const void*>& list, const Pop* pop) {
    const auto at = std::upper_bound(list.begin(), list.end(), pop->id, [](std::uint32_t id, const void* p) { return id < static_cast<const Pop*>(p)->id; });
    list.insert(at, pop);
}
void leave(std::vector<const void*>& list, const Pop* pop) {
    const auto at = std::lower_bound(list.begin(), list.end(), pop->id, [](const void* p, std::uint32_t id) { return static_cast<const Pop*>(p)->id < id; });
    if (at != list.end() && static_cast<const Pop*>(*at)->id == pop->id) list.erase(at);
}

} // namespace

int main() {
    using namespace v3mac::day_lists;
    std::mt19937_64 random(1);
    std::uint64_t checks = 0, failures = 0;
    for (int round = 0; round < 2000; ++round) {
        std::vector<Pop> pops(1 + random() % 400), twins;
        for (auto& pop : pops) pop.id = static_cast<std::uint32_t>(random() % 3 ? random() : random() % 1000);
        std::sort(pops.begin(), pops.end(), [](const Pop& a, const Pop& b) { return a.id < b.id; });
        pops.erase(std::unique(pops.begin(), pops.end(), [](const Pop& a, const Pop& b) { return a.id == b.id; }), pops.end());
        twins = pops;  // other pops that got the same ids later
        std::vector<int> inside(pops.size());  // 0 no, 1 the pop, 2 its twin
        std::vector<const void*> game, ours, next;
        Day day;
        for (std::size_t i = 0; i < pops.size(); ++i)
            if (random() % 2) game.push_back(&pops[i]), day.ids.push_back(pops[i].id), inside[i] = 1;
        ours = game;
        for (int flush = 0; flush < 5; ++flush) {
            for (auto left = random() % 200; left; --left) {
                const auto i = random() % pops.size();
                const Pop* pop = inside[i] == 1 || (!inside[i] && random() % 2) ? &pops[i] : &twins[i];
                if (inside[i]) leave(game, pop), inside[i] = 0;
                else if (random() % 20 == 0) leave(game, pop);  // not there: nothing happens
                else {
                    join(game, pop), inside[i] = pop == &pops[i] ? 1 : 2;
                    day.changes.push_back({pop->id, pop});
                    continue;
                }
                day.changes.push_back({pop->id, nullptr});
            }
            merge(day, ours.data(), next);
            ours.swap(next);
            ++checks;
            bool same = ours == game && day.ids.size() == game.size() && day.changes.empty();
            for (std::size_t i = 0; same && i < game.size(); ++i) same = day.ids[i] == static_cast<const Pop*>(game[i])->id;
            failures += !same;
        }
    }
    std::printf("day_lists: %llu checks, %llu failures\n", static_cast<unsigned long long>(checks), static_cast<unsigned long long>(failures));
    return failures != 0;
}
