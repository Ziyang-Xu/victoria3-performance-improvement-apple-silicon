#include "../src/food_info.hpp"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <random>
#include <set>

using namespace v3mac;
using namespace v3mac::food_info;

namespace {
int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok && ++failures < 20) std::printf("FAILED: %s\n", what);
}

std::map<void*, std::size_t> live;
struct Heap {  // laid out like the game's: two destructors, allocate, release
    static void none(void*) {}
    static void* allocate(void*, std::size_t bytes, std::size_t) {
        void* p = std::malloc(bytes);
        std::memset(p, 0xa5, bytes);
        live[p] = bytes;
        return p;
    }
    static void release(void*, void* p) {
        expect(!p || live.erase(p) == 1, "only live memory is freed");
        std::free(p);
    }
};
void* const heap_table[] = {reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::allocate),
                            reinterpret_cast<void*>(Heap::release)};
struct { void* const* table = heap_table; } heap_object;
auto* const heap = reinterpret_cast<Allocator*>(&heap_object);

using Food = std::pair<std::int64_t, std::vector<std::pair<int, std::int64_t>>>;  // total; goods and amounts
}

int main() {
    std::mt19937_64 random(12);
    const auto below = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    std::deque<std::vector<std::uint8_t>> goods(Block::kGoods, std::vector<std::uint8_t>(0x40));
    for (std::int32_t i = 0; i < Block::kGoods; ++i) std::memcpy(goods[i].data() + 8, &i, 4);
    std::uint8_t none[8] = {};  // the entry that all empty tables of the game share

    for (int round = 0; round < 300; ++round) {
        Table table{none, 0, 0, 0, 0.5f, heap};
        std::map<int, Food> expected;
        std::set<int> before;
        const int levels = 1 + below(Block::kLevels);
        int width = below(6);
        const auto same = [&] {
            for (int level = -1; level <= levels; ++level) {
                Food got;
                got.first = load(table, none, level, [&](int good, std::int64_t amount) { got.second.push_back({good, amount}); });
                const auto found = expected.find(level);
                if (found == expected.end() ? got.first != -1 || !got.second.empty() : got != found->second) return false;
            }
            return true;
        };
        expect(same(), "an empty table knows no level");
        for (int step = 0; step < 160; ++step) {
            if (!below(step < 100 ? 100 : 8)) {
                std::set<int> idle, now;
                forget(table, none, [&](int level) { idle.insert(level); });
                for (const auto& [level, food] : expected) now.insert(level);
                for (int level : now) before.erase(level);
                expect(idle == before, "the levels that were used before, but not the last time");
                before = now;
                expected.clear();
            } else {
                if (!below(10)) width = below(12);  // of the need; a list may still be longer
                Food food{static_cast<std::int64_t>(random() >> 1), {}};
                std::vector<Item> items;
                for (int i = below(4) ? below(width + 1) : below(20); i > 0; --i) {
                    food.second.push_back({below(Block::kGoods), static_cast<std::int64_t>(random())});
                    items.push_back({goods[food.second.back().first].data(), food.second.back().second, nullptr, 0, 0, nullptr});
                }
                const int level = below(levels);
                store(table, none, level, levels, width, items, food.first);
                expected[level] = food;
            }
            expect(same(), "every level gives what was stored last");
            expect(!table.count && !table.mask && !table.longest, "the game sees an empty table");
            expect(live.size() == (table.entries != none), "one block for a table");
        }
        // What the game does to add an entry of its own: it looks for a free slot, and there is one.
        if (table.entries != none) expect(!read<std::uint64_t>(table.entries, 0), "the slot is free");
        if (table.entries != none) heap->release(table.entries);
        expect(live.empty(), "nothing is left");
    }
    if (failures) return std::printf("food_info: %d failures\n", failures), 1;
    std::printf("food_info: ok\n");
}
