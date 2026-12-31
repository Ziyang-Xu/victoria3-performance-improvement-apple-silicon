// Pools added, subtracted and scaled against a plain map from good to amount.
#include "../src/goods_pool.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

using namespace v3mac;
using namespace v3mac::goods_pool;

namespace {
struct Heap : Allocator {
    void* allocate(std::size_t bytes, std::size_t) override { ++live; return std::malloc(bytes); }
    void release(void* p) override { if (p) --live, std::free(p); }
    int live = 0;
} heap;
int goods_count = 0;
std::vector<int> removed;
std::vector<std::pair<int, std::int64_t>> merged;

void allocate(Pool& pool) {
    pool.amounts = static_cast<std::int64_t*>(heap.allocate(static_cast<std::size_t>(goods_count) * 8, 8));
    std::memset(pool.amounts, 0, static_cast<std::size_t>(goods_count) * 8);
    pool.capacity = pool.count = goods_count;
}
void remove_prestige(Pool&, int good) { removed.push_back(good); }
void merge_prestige(Pool&, const Prestige& entry, std::int64_t factor) { merged.emplace_back(entry.good, factor); }
constexpr Native kGame{allocate, remove_prestige, merge_prestige};
} // namespace

goods_pool::Allocator::~Allocator() = default;

int main() {
    std::mt19937_64 random(7);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    std::uint64_t checks = 0, failures = 0, left_pool = 0, declined = 0;
    using Map = std::map<int, std::int64_t>;
    for (int round = 0; round < 60000; ++round) {
        goods_count = 1 + pick(128);
        const auto fill = [&](Pool& pool, Map& map, int most) {
            std::memset(static_cast<void*>(&pool), 0, sizeof pool);
            pool.allocator = pool.prestige_allocator = &heap;
            if (pick(8)) allocate(pool);
            for (int n = pool.count ? pick(most) : 0; n > 0; --n) {
                const int good = pick(goods_count);
                const std::int64_t amount = pick(12) ? pick(7) * 50000 - 150000 : static_cast<std::int64_t>(random()) >> pick(40);
                pool.amounts[good] = map[good] = amount;
                pool.bits[good >> 6] |= std::uint64_t{1} << (good & 63);
            }
        };
        Pool pool, more;
        Map expected, other;
        fill(pool, expected, 40);
        fill(more, other, 40);
        pool.keeps_zero = !pick(4);
        pool.prestige_count = pick(2);  // removing is only asked for if there are any
        std::vector<Prestige> entries(static_cast<std::size_t>(pick(3)));
        for (auto& e : entries) e.good = static_cast<std::int16_t>(pick(goods_count));
        more.prestige = entries.data();
        more.prestige_count = static_cast<std::int32_t>(entries.size());
        if (pick(5) == 0)  // amounts under a cleared bit do not count
            for (int g = 0; g < pool.count; ++g)
                if (!(pool.bits[g >> 6] >> (g & 63) & 1)) pool.amounts[g] = 999;

        const std::int64_t factor = pick(3) ? pick(400000) - 200000 : (pick(2) ? 100000 : -100000);
        const auto scale = [&](std::int64_t v) { return fixed::mul(v, factor); };
        std::vector<int> gone;
        for (const auto& [good, amount] : other) {
            const auto by = scale(amount);
            if (!amount || !by) continue;
            const auto known = expected.find(good);
            const auto sum = known == expected.end() ? by : fixed::wrap_add(known->second, by);
            if (known != expected.end() && !sum && !pool.keeps_zero) {
                expected.erase(known);
                if (pool.prestige_count) gone.push_back(good);
                ++left_pool;
            } else {
                expected[good] = sum;
            }
        }
        const bool unknown = pick(50) == 0 && goods_count < 128;
        if (unknown) more.bits[goods_count >> 6] |= std::uint64_t{1} << (goods_count & 63);
        removed.clear();
        merged.clear();
        const Map untouched = [&] { Map m; for (int g = 0; g < pool.count; ++g) if (pool.bits[g >> 6] >> (g & 63) & 1) m[g] = pool.amounts[g]; return m; }();
        const bool done = add(pool, more, factor, scale, goods_count, kGame);
        if (unknown) expected = untouched, gone.clear(), ++declined;
        Map result;
        for (int g = 0; g < 128; ++g)
            if (pool.bits[g >> 6] >> (g & 63) & 1) result[g] = pool.amounts[g];
        ++checks;
        if (done == unknown || result != expected || removed != gone || merged.size() != (unknown ? 0 : entries.size())) ++failures;
        for (std::size_t i = 0; i < merged.size(); ++i)
            if (merged[i] != std::pair<int, std::int64_t>(entries[i].good, factor)) ++failures;

        // what it costs at the other pool's amounts
        std::int64_t cost = 0;
        for (const auto& [good, amount] : result)
            if (const auto at = other.find(good); at != other.end()) cost = fixed::wrap_add(cost, fixed::mul(fixed::mul(amount, factor), at->second));
        ++checks;
        if (price(pool, more, factor) != cost) ++failures;

        // what it costs at base prices, which are read from the goods
        static std::int16_t base[128][0x1b];
        static const void* described[128];
        std::int64_t total = 0;
        for (int g = 0; g < 128; ++g) described[g] = base[g], base[g][0x1a] = static_cast<std::int16_t>(g % 9 ? g * 5 : g / 9 - 3);
        for (const auto& [good, amount] : result) total = fixed::wrap_add(total, fixed::mul(amount, std::max<std::int64_t>(base[good][0x1a], 1) * fixed::kOne));
        ++checks;
        if (total_cost(pool, described) != total) ++failures;

        // the same pool as a list, behind what is there already
        static std::uint8_t database[0xf40];
        std::vector<const void*> all(static_cast<std::size_t>(goods_count));
        for (std::size_t i = 0; i < all.size(); ++i) all[i] = database + i;
        const void* const* first = all.data();
        std::memcpy(database + 0xb0, &first, 8);
        std::memcpy(database + 0xbc, &goods_count, 4);
        Items items{nullptr, 0, 0, &heap};
        const int before = pick(3);
        if (pick(2)) items.data = static_cast<Item*>(heap.allocate(sizeof(Item) * 200, 8)), items.capacity = 200, items.count = before;
        const bool room = items.capacity != 0;
        const auto start = items.count;
        ++checks;
        if (!list(pool, items, {database}, &heap)) ++failures;
        auto* item = items.data + start;
        if (items.count - start != static_cast<int>(result.size()) || (!room && items.capacity != items.count)) ++failures;
        else
            for (const auto& [good, amount] : result) {
                if (item->good != all[static_cast<std::size_t>(good)] || item->amount != amount || item->list || item->list_count || item->list_allocator != &heap) ++failures;
                ++item;
            }
        if (items.data) heap.release(items.data);
        more.prestige = nullptr;
    }
    if (heap.live) ++failures;
    std::printf("goods_pool_test: %llu checks, %llu goods left a pool, %llu left to the game, %llu failures\n", static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(left_pool), static_cast<unsigned long long>(declined), static_cast<unsigned long long>(failures));
    return failures || !left_pool || !declined;
}
