// Random rounds of changes: whatever the memo still knows equals a fresh calculation from the same
// numbers the game would use, and everything that did not change is still known.
#include "../src/trade_memo.hpp"
#include <cstdio>
#include <random>
#include <vector>

using namespace v3mac;
using namespace v3mac::state_trades;

namespace {

std::mt19937 rng(11);
int pick(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }
long checks, failures, hits;
void expect(bool ok, const char* what) {
    ++checks;
    if (!ok && ++failures < 10) std::printf("FAILED: %s\n", what);
}

struct Pool {
    const void* vtable;
    const std::int64_t* amounts;
    std::int32_t capacity, size;
    const void* allocator;
    std::uint64_t bits[2];
    std::uint8_t rest[0x20];
};
static_assert(sizeof(Pool) == 0x50);

struct Changes {
    Pool pool[kPools]{};
    std::vector<std::int64_t> store[kPools];
    std::int64_t get(int p, int g) const { return pool[p].bits[g / 64] >> (g % 64) & 1 ? store[p][static_cast<std::size_t>(g)] : 0; }
    void set(int p, int g, std::int64_t value, int goods, bool keep) {
        if (store[p].empty()) store[p].resize(static_cast<std::size_t>(goods));
        store[p][static_cast<std::size_t>(g)] = value;
        pool[p].amounts = store[p].data();
        pool[p].size = pool[p].capacity = goods;
        const auto bit = std::uint64_t{1} << (g % 64);
        if (value || keep) pool[p].bits[g / 64] |= bit;
        else pool[p].bits[g / 64] &= ~bit, store[p][static_cast<std::size_t>(g)] = pick(2) ? 77 : 0;  // a leftover nobody may read
    }
};

// Depends on exactly what the game's calculation depends on.
Values calculate(const Changes& c, int kind, int g, const std::vector<GoodsSet>& shared) {
    std::int64_t sum = kind * 1000003 + g;
    for (int p = 0; p < kPools; ++p) sum = sum * 31 + c.get(p, g);
    shared[static_cast<std::size_t>(g)].all([&](std::uint32_t other) { sum = sum * 37 + c.get(0, static_cast<int>(other)); return true; });
    return {{sum, sum + 1, sum + 2, sum + 3, sum + 4, sum + 5}};
}

void game() {
    const int goods = 1 + pick(kMaxGoods);
    std::vector<GoodsSet> shared(static_cast<std::size_t>(goods));
    for (int g = 0; g < goods; ++g) shared[static_cast<std::size_t>(g)].add(static_cast<std::uint32_t>(g));
    for (int n = pick(10); n--;) {  // needs
        std::vector<std::uint32_t> members;
        for (int i = 1 + pick(6); i--;) members.push_back(static_cast<std::uint32_t>(pick(goods)));
        for (auto a : members) for (auto b : members) shared[a].add(b);
    }
    TradeMemo memo;
    memo.start(pick(kMaxGoods) + 1);
    memo.start(goods);
    Changes c;
    for (int round = 0; round < 60; ++round) {
        std::vector<char> touched(static_cast<std::size_t>(goods));
        const auto before = c;
        for (int n = pick(round ? 4 : 40); n--;) {
            const int p = pick(kPools), g = pick(goods);
            c.set(p, g, pick(5) - 2, goods, pick(4) == 0);
        }
        for (int g = 0; g < goods; ++g) {
            for (int p = 0; p < kPools; ++p) touched[static_cast<std::size_t>(g)] |= c.get(p, g) != before.get(p, g);
            shared[static_cast<std::size_t>(g)].all([&](std::uint32_t o) { touched[static_cast<std::size_t>(g)] |= c.get(0, static_cast<int>(o)) != before.get(0, static_cast<int>(o)); return true; });
        }
        for (int n = 0; n < 5; ++n) {
            const int g = pick(goods);
            expect(!round || memo.holds(&c, static_cast<std::uint32_t>(g), shared.data()) == !touched[static_cast<std::size_t>(g)], "holds");
        }
        expect(memo.refresh(&c, shared.data()), "refresh");
        for (int g = 0; g < goods; ++g)
            for (int kind = 0; kind < kKinds; ++kind) {
                const auto now = calculate(c, kind, g, shared);
                if (const auto* values = memo.find(kind, static_cast<std::uint32_t>(g))) {
                    ++hits;
                    expect(!std::memcmp(values, &now, sizeof(now)), "a known value is out of date");
                } else {
                    expect(!round || touched[static_cast<std::size_t>(g)], "forgotten without need");
                    memo.put(kind, static_cast<std::uint32_t>(g), now);
                }
            }
    }
    if (goods > 1) {
        Changes other;
        other.set(3, 0, 5, goods - 1, false);
        expect(!memo.refresh(&other, shared.data()), "a table of another size");
    }
}

// Prices that move the way the game's do: up with demand, down with supply.
struct Market {
    long* asked;
    std::int64_t price(const Calculator& c) const { return ++*asked, 100000 + (c.demand - c.supply) / 7 + (c.market_demand - c.market_supply) / 3; }
    std::int64_t world_price(std::uint8_t direction, const std::int64_t (&n)[4]) const { return ++*asked, 90000 + direction * 11 + (n[2] - n[1]) / 5 - n[0] / 13 + n[3] / 17; }
    std::int64_t penalty(std::int64_t share) const { return share < fixed::kOne ? fixed::kOne - share : 0; }
};

// The same steps as the game takes, one after the other.
Values step_by_step(const Facts& f, const Numbers& n, bool export_, bool created, std::int64_t quantity, std::int64_t advantage, const Defines& d, const Market& market) {
    using fixed::div, fixed::mul;
    auto m = n.at;
    std::int64_t changed[8];
    std::copy(m, m + 8, changed);
    if (created) changed[export_ ? 1 : 0] += quantity, changed[export_ ? 5 : 4] += quantity;
    Calculator c = f.calculator;
    const auto demand = changed[1] + f.potential[created && !export_], supply = changed[0];
    c.demand = std::max<std::int64_t>(c.demand + demand, 0);
    c.supply = std::max<std::int64_t>(c.supply + supply, 0);
    c.market_demand = std::max<std::int64_t>(changed[2] + std::max<std::int64_t>(c.market_demand + mul(c.access, demand), 0), 0);
    c.market_supply = std::max<std::int64_t>(changed[3] + std::max<std::int64_t>(c.market_supply + mul(c.access, supply), 0), 0);
    const auto here = market.price(c);
    const auto world = market.world_price(export_, {changed[export_ ? 1 : 0], changed[4], changed[5], changed[export_ ? 6 : 7]});
    Values v{};
    auto* out = v.number;
    out[4] = quantity, out[5] = advantage;
    out[1] = (export_ ? world - here : here - world) + f.side[export_].rates;
    out[0] = mul(quantity, out[1]);
    if (!export_ && f.need > 0 && f.buy_orders + m[1] + m[2] > 0) {
        const auto left = f.sell_orders + m[0] + m[3] - (created ? 0 : quantity);
        out[3] = left <= 0 ? d.none_to_buy : market.penalty(div(left, f.buy_orders + m[1] + m[2]));
    }
    std::int64_t offered, taken, traded;
    if (export_) offered = mul(quantity, d.reserve) + f.world_supply + m[4], taken = m[3] + m[0] + f.imports, traded = m[2] + m[1] + f.exports;
    else offered = f.world_demand + m[5], taken = m[2] + m[1] + f.exports, traded = m[3] + m[0] + f.imports;
    if (created) traded += quantity;
    if (traded > mul(offered - taken, d.room)) return out[2] = std::numeric_limits<std::int64_t>::min(), v;
    out[2] = out[0] - f.side[export_].tariff;
    auto support = f.side[export_].subvention;
    if (support >= 1 && !export_) {
        const auto sell = f.sell_orders + m[0] + m[3];
        if (created ? !(sell >= 1) : !(sell > quantity)) support = mul(support, d.plenty);
    }
    out[2] += support;
    if (offered >= 1) out[2] += mul(div(taken, offered), d.balance);
    if (out[3] >= 1) out[2] += mul(out[3], d.shortage);
    return v;
}

long asked, fresh;
void values() {
    const auto amount = [](int most) { return static_cast<std::int64_t>(pick(2 * most + 1) - most) * 25000; };
    Facts f;
    std::memset(static_cast<void*>(&f), 0, sizeof f);
    f.calculator.demand = amount(9), f.calculator.supply = amount(9), f.calculator.market_demand = amount(99), f.calculator.market_supply = amount(99);
    f.calculator.access = pick(5) * 25000;
    f.need = pick(2) * 100000, f.buy_orders = amount(20), f.sell_orders = amount(20), f.imports = amount(20), f.exports = amount(20);
    f.world_supply = amount(400), f.world_demand = amount(400);
    for (auto& side : f.side) side = {amount(3), pick(2) * 30000, amount(4)};
    f.potential[0] = amount(2), f.potential[1] = amount(2);
    for (auto* last : {f.here, f.world})
        for (int i = 0; i < kKinds; ++i) last[i].price = std::numeric_limits<std::int64_t>::min();
    const Defines d{pick(3) * 50000, 100000 + pick(3) * 50000, 50000, 70000, 25000, amount(4), 40000, 123456};
    const std::int64_t quantity = (1 + pick(8)) * 25000;
    Numbers n{};
    for (int round = 0; round < 40; ++round) {
        for (int i = pick(3); i--;) n.at[pick(8)] = amount(5);
        if (!pick(8)) f.potential[pick(2)] = amount(2);
        const bool out = pick(2), created = pick(2);
        const auto expected = step_by_step(f, n, out, created, quantity, 77, d, Market{&fresh});
        const auto found = value(f, n, out, created, quantity, 77, d, Market{&asked});
        expect(!std::memcmp(&expected, &found, sizeof found), "a value differs from the game's steps");
    }
}

} // namespace

int main() {
    for (int i = 0; i < 400; ++i) game();
    for (int i = 0; i < 20000; ++i) values();
    expect(asked < fresh, "no price was known");
    std::printf("trade_memo_test: %ld checks, %ld known, %ld of %ld prices asked for, %ld failures\n", checks, hits, asked, fresh, failures);
    return failures != 0;
}
