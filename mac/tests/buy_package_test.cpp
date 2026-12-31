#include "../src/buy_package.hpp"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <random>

using namespace v3mac;
using namespace v3mac::buy_package;

namespace {
int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok && ++failures < 20) std::printf("FAILED: %s\n", what);
}
using Bytes = std::vector<std::uint8_t>;
template<class T>
void write(Bytes& to, std::size_t offset, T value) { std::memcpy(to.data() + offset, &value, sizeof(T)); }
std::int64_t times(std::int64_t a, std::int64_t b) { return static_cast<std::int64_t>(static_cast<__int128>(a) * b / 100000); }
std::int64_t over(std::int64_t a, std::int64_t b) { return static_cast<std::int64_t>(static_cast<__int128>(a) * 100000 / b); }

int blocks = 0;
struct Heap {  // laid out like the game's: two destructors, allocate, release
    static void none(void*) {}
    static void* allocate(void*, std::size_t bytes, std::size_t) { return ++blocks, std::malloc(bytes); }
    static void release(void*, void* p) { blocks -= p != nullptr, std::free(p); }
};
void* const heap_table[] = {reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::allocate),
                            reinterpret_cast<void*>(Heap::release)};
struct { void* const* table = heap_table; } heap_object;
auto* const heap = reinterpret_cast<Allocator*>(&heap_object);

constexpr int kGoods = 40, kKinds = 3;
void allocate(Pool& pool) {
    if (pool.count) return;
    if (pool.capacity < kGoods) {
        heap->release(pool.amounts);
        pool.amounts = static_cast<std::int64_t*>(heap->allocate(kGoods * 8, 8));
        pool.capacity = kGoods;
    }
    std::memset(pool.amounts, 0, kGoods * 8);
    pool.count = kGoods;
}
Pool new_pool() {
    Pool like;
    std::memset(static_cast<void*>(&like), 0, sizeof like);
    like.allocator = like.prestige_allocator = heap;
    return Pool::empty_like(like);
}
}

int main() {
    std::mt19937 random(11);
    const auto below = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    std::deque<Bytes> goods(kGoods, Bytes(0x40));
    for (int i = 0; i < kGoods; ++i) {
        write<std::int32_t>(goods[i], 8, i);
        write<std::uint32_t>(goods[i], 0xc, random() % 7 * 16 + random() % 3);  // many collide
        write<std::int16_t>(goods[i], 0x34, static_cast<std::int16_t>(i == 5 ? 0 : i == 6 ? -4 : 10 + below(90)));
    }
    const int missing = 7;  // never in a table
    std::vector<const void*> types(kGoods * kKinds);
    for (auto& type : types) type = &type;
    struct {
        const std::vector<const void*>& types;
        const void* invalid;
        bool valid(const void* good) const { return good != invalid; }
        std::span<const void* const> kinds(const void* good) const { return {&types[read<std::int32_t>(good, 8) * kKinds], kKinds}; }
    } known{types, goods[9].data()};
    const goods_pool::Native native{allocate, [](Pool&, int) {}, nullptr};
    const Defaults defaults{&native, heap};
    std::uint64_t compared = 0, strange = 0;

    for (int round = 0; round < 300; ++round) {
        // Needs, each with some goods, their weights and the usual one.
        const int need_count = 1 + below(12);
        std::deque<Bytes> needs, lists, tables;
        std::vector<std::vector<int>> of(need_count);
        std::vector<std::map<int, std::int64_t>> weights(need_count);
        Bytes heads(0x20 * need_count);
        for (int n = 0; n < need_count; ++n) {
            const int count = 1 + below(8);
            for (int k = 0; k < count; ++k)
                if (const int good = below(kGoods); good != missing && std::find(of[n].begin(), of[n].end(), good) == of[n].end()) of[n].push_back(good);
            if (of[n].empty()) of[n].push_back(3);
            if (round % 50 == 49 && n == 0) of[n].push_back(missing);
            auto& need = needs.emplace_back(0x50);
            auto& list = lists.emplace_back(0x28 * of[n].size());
            for (std::size_t k = 0; k < of[n].size(); ++k) write<const void*>(list, 0x28 * k + 0x20, goods[of[n][k]].data());
            write<std::int32_t>(need, 8, n);
            write<const void*>(need, 0x30, list.data());
            write<std::int32_t>(need, 0x3c, static_cast<std::int32_t>(of[n].size()));
            write<const void*>(need, 0x48, goods[below(4) ? of[n][below(static_cast<int>(of[n].size()))] : below(kGoods)].data());
            const bool nothing = !below(5);
            // The table, filled as robin-hood tables are.
            auto& table = tables.emplace_back(0x18 * (16 + 8 + 1));
            for (const int good : of[n]) {
                if (good == missing) continue;
                weights[n][good] = nothing ? 0 : below(4) ? below(300000) : below(3);
                std::uint8_t distance = 1;
                const void* key = goods[good].data();
                auto weight = weights[n][good];
                for (std::size_t at = read<std::uint32_t>(key, 0xc) & 15;; ++at, ++distance) {
                    const auto entry = at * 0x18;
                    const auto there = table[entry + 4];
                    if (there >= distance) continue;
                    const auto old_key = read<const void*>(&table[entry], 8);
                    const auto old_weight = read<std::int64_t>(&table[entry], 0x10);
                    table[entry + 4] = distance;
                    write(table, entry + 8, key);
                    write(table, entry + 0x10, weight);
                    if (!there) break;
                    distance = there, key = old_key, weight = old_weight;
                }
            }
            write<const void*>(heads, 0x20 * n, table.data());
            write<std::uint32_t>(heads, 0x20 * n + 0xc, 15);
            write<std::uint8_t>(heads, 0x20 * n + 0x10, 8);
        }
        Pool extra = new_pool(), state = new_pool();
        for (int k = below(6); k > 0; --k) goods_pool::change(extra, below(kGoods), below(400000) - 150000, native);
        std::vector<goods_pool::Prestige> prestige;
        for (int good = 0; good < kGoods; ++good) {
            if (below(4)) goods_pool::change(state, good, below(1000) ? 1 + below(9000000) : 0, native);
            if (!below(6)) prestige.push_back({static_cast<std::int16_t>(good), {below(2) ? below(100000) : 0, below(2) ? below(100000) : 0, below(100000)}});
        }
        state.prestige = prestige.data();
        state.prestige_count = static_cast<std::int32_t>(prestige.size());

        Book book;
        const Place place{heads.data(), extra, state};
        Array<Cost> costs{nullptr, 0, 0, heap};
        Array<Bought> amounts{nullptr, 0, 0, heap};
        Pool pool = new_pool();
        const void* listed = needs[below(need_count)].data();
        for (int level = 0; level < 12; ++level) {
            std::vector<Wanted> list;
            for (int n = 0; n < need_count; ++n)
                if (below(4)) list.push_back({needs[n].data(), below(5) ? 1000 * below(200000) : below(3)});
            Bytes package(0x50);
            write<const void*>(package, 0x40, list.data());
            write<std::int32_t>(package, 0x4c, static_cast<std::int32_t>(list.size()));

            // The game's steps, one after the other, with exact arithmetic.
            bool possible = !list.empty();
            std::vector<std::int64_t> adjusted, cost(list.size());
            std::int64_t total = 0;
            for (const auto& w : list) adjusted.push_back(w.amount), total += w.amount;
            std::vector<std::int64_t> bought(kGoods);
            std::map<const void*, std::int64_t> kinds;
            std::vector<std::pair<const void*, std::int64_t>> special;
            for (std::size_t i = 0; i < list.size(); ++i) {
                const int n = read<std::int32_t>(list[i].need, 8);
                std::int64_t sum = 0;
                for (const int good : of[n]) sum += extra.bits[0] >> good & 1 ? extra.amounts[good] : 0;
                auto by = times(list[i].amount, over(sum, static_cast<std::int64_t>(of[n].size()) * 100000));
                by = std::max(std::min(by, list[i].amount), -list[i].amount);
                if (!by) continue;
                adjusted[i] = std::max<std::int64_t>(adjusted[i] + by, 0);
                if (total - list[i].amount < 1) continue;
                for (std::size_t j = 0; j < list.size(); ++j)
                    if (j != i) adjusted[j] = std::max<std::int64_t>(adjusted[j] - times(over(list[j].amount, total - list[i].amount), by), 0);
            }
            for (std::size_t i = 0; i < list.size() && possible; ++i) {
                const int n = read<std::int32_t>(list[i].need, 8);
                auto w = weights[n];
                std::int64_t sum = 0;
                for (const int good : of[n]) {
                    if (good == missing) possible = false;
                    sum += w[good];
                }
                if (sum < 1) {
                    const void* usual = read<const void*>(list[i].need, 0x48);
                    if (known.valid(usual)) {
                        for (const int good : of[n])
                            if (goods[good].data() == usual) w[good] = 100000, sum += 100000;
                        if (sum < 1) possible = false;
                    } else {
                        w[of[n][0]] = sum = 100000;
                    }
                }
                if (!possible) break;
                for (const int good : of[n]) {
                    const auto share = times(w[good], 10000000000 / sum);
                    if (share < 1) continue;
                    const int base = read<std::int16_t>(goods[good].data(), 0x34);
                    const auto amount = times(base ? 10000000000 / (base * std::int64_t{100000}) : -1, times(share, adjusted[i]));
                    cost[i] += times(amount, base < 1 ? 100000 : base * std::int64_t{100000});
                    bought[good] += amount;
                    if (list[i].need == listed) special.emplace_back(goods[good].data(), amount);
                    for (const auto& entry : prestige)
                        for (int k = 0; k < kKinds && entry.good == good; ++k)
                            if (entry.amounts[k] >= 1) {
                                const auto all = state.bits[0] >> good & 1 ? state.amounts[good] : 0;
                                kinds[types[good * kKinds + k]] += times(all ? over(entry.amounts[k], all) : -1, amount);
                            }
                }
            }

            Amounts wanted;
            const bool done = wanted.find(book, package.data(), place, known);
            expect(done == possible, "which wealth levels only the game can do");
            if (!done) {
                ++strange;
                continue;
            }
            std::map<const void*, std::int64_t> got;
            buy(book, wanted, costs, amounts, pool, listed, kGoods, defaults, native, [&](Pool&, const void* type, std::int64_t by) { got[type] += by; });
            ++compared;
            expect(costs.count == static_cast<std::int32_t>(list.size()), "one cost for each need");
            for (std::size_t i = 0; i < list.size(); ++i) expect(costs.data[i].need == list[i].need && costs.data[i].cost == cost[i], "cost of a need");
            for (int good = 0; good < kGoods; ++good) expect((pool.bits[0] >> good & 1 ? pool.amounts[good] : 0) == bought[good], "amount of a good");
            expect(got == kinds, "prestige kinds");
            const bool has = std::any_of(list.begin(), list.end(), [&](const Wanted& w) { return w.need == listed; });
            expect(amounts.count == 1 && (amounts.data[0].need == listed) == has && amounts.data[0].count == static_cast<std::int32_t>(special.size()), "the list that is needed later");
            for (std::size_t i = 0; i < special.size(); ++i)
                expect(amounts.data[0].items[i].good == special[i].first && amounts.data[0].items[i].amount == special[i].second, "a good in that list");
        }
        for (std::int32_t i = 0; i < amounts.count; ++i) drop(amounts.data[i]);
        heap->release(amounts.data);
        heap->release(costs.data);
        state.prestige = nullptr;
    }
    expect(!blocks, "all memory is given back");

    // The prestige share is worked out once, and again after the pool has changed.
    for (const std::int64_t value : {std::int64_t{0}, std::int64_t{1}, fixed::kOne, std::int64_t{INT32_MAX}, std::int64_t{1} << 40, std::int64_t{-1}}) {
        Pool pool = new_pool();
        int asked = 0;
        const auto work_out = [&](const void* of) { ++asked; expect(of == &pool, "the pool that is meant"); return value; };
        expect(pool.prestige_share == 0 && share(pool, work_out) == 0 && !asked, "nothing to work out without prestige goods");
        pool.prestige_count = 1;
        const bool fits = value >= 0 && value < INT32_MAX;
        for (int i = 0; i < 3; ++i) expect(share(pool, work_out) == value, "the share");
        expect(asked == (fits ? 1 : 3), "a share that fits is kept");
        forget_share(pool);
        expect(share(pool, work_out) == value && asked == (fits ? 2 : 4), "forgotten once the pool changes");
        pool.prestige_count = 0;
    }
    expect(compared > 1000 && strange > 20, "both kinds of wealth levels were tried");
    std::printf("buy_package: %llu wealth levels, %llu left to the game, %d failures\n", static_cast<unsigned long long>(compared),
                static_cast<unsigned long long>(strange), failures);
    return failures != 0;
}
