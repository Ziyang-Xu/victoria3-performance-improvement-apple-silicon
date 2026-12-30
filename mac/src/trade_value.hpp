#pragma once
#include "fixed.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>

// SStateTrade::CalcAndSetValues: what a state would earn by trading a good with the world market, and
// how much it wants to. While the states choose their trades, only the good's own number in each of the
// eight tables of SProductionAndConsumptionChanges moves. Everything else that the game looks up for
// every single answer stays: base orders, tariffs, subventions, access to the market.
namespace v3mac::state_trades {

struct Values { std::int64_t number[6]; };  // of SStateTrade: revenue +0x10, of one unit +0x18, desire +0x20, shortage +0x30, quantity +0x38, advantage +0x40

// The good's numbers in the eight tables.
struct Numbers {
    enum { kSupply, kDemand, kOtherDemand, kOtherSupply, kWorldSupply, kWorldDemand, kWorldA, kWorldB, kCount };
    std::int64_t at[kCount];
};

struct Defines { std::int64_t reserve, room, tariff, subvention, plenty, balance, shortage, none_to_buy; };

struct Calculator {  // CPriceCalculator
    const void *table, *good;
    std::int64_t demand, supply, monopoly;       // in the state
    std::int64_t market_demand, market_supply;
    std::int64_t unknown[5];
    std::int64_t access, unknown_too;
};
static_assert(sizeof(Calculator) == 0x70);

enum : std::uint8_t { kImport, kExport };

struct Side { std::int64_t rates, tariff, subvention; };  // what they add to the revenue of a unit, and to the desire

// What stays the same about a good in a state for the whole update.
struct Facts {
    Calculator calculator;
    std::int64_t need, buy_orders, sell_orders;  // in the market: demand by buildings, and all orders
    std::int64_t imports, exports;               // of the market
    std::int64_t world_supply, world_demand;
    Side side[2];
    std::int64_t potential[2];  // change of consumption because goods can replace each other; [1] with one more trade's supply

    struct Last { std::int64_t asked[4], price; };
    Last here[4], world[4];  // by kind: direction, + 2 for a trade that does not exist yet
};

inline std::int64_t positive(std::int64_t v) { return std::max<std::int64_t>(v, 0); }

// `good` holds this good's facts, with the potential that applies. The game's own functions answer
// what the prices are: game.price(calculator), game.world_price(direction, four numbers) and
// game.penalty(share of the goods needed that can be bought).
template<class Game>
Values value(Facts& good, const Numbers& n, std::uint8_t direction, bool created, std::int64_t quantity, std::int64_t advantage, const Defines& define, Game&& game) {
    using fixed::div, fixed::mul, fixed::wrap_add;
    const auto sum = [](auto... v) { std::int64_t s = 0; ((s = wrap_add(s, v)), ...); return s; };
    const bool import = direction == kImport;
    const std::int64_t more_in = created && import ? quantity : 0, more_out = created && !import ? quantity : 0;
    const int kind = created * 2 + direction;
    const auto ask = [](typename Facts::Last& last, const std::int64_t (&now)[4], auto&& find) {
        if (last.price == std::numeric_limits<std::int64_t>::min() || !std::equal(now, now + 4, last.asked)) {
            last.price = find();
            std::copy(now, now + 4, last.asked);
        }
        return last.price;
    };

    const auto supply = sum(n.at[Numbers::kSupply], more_in);
    const auto demand = sum(n.at[Numbers::kDemand], more_out, good.potential[created && import]);
    const auto here = ask(good.here[kind], {supply, demand, n.at[Numbers::kOtherDemand], n.at[Numbers::kOtherSupply]}, [&] {
        Calculator c = good.calculator;
        c.demand = positive(sum(c.demand, demand));
        c.supply = positive(sum(c.supply, supply));
        c.market_demand = positive(sum(positive(sum(c.market_demand, mul(c.access, demand))), n.at[Numbers::kOtherDemand]));
        c.market_supply = positive(sum(positive(sum(c.market_supply, mul(c.access, supply))), n.at[Numbers::kOtherSupply]));
        return game.price(c);
    });
    const std::int64_t abroad[4] = {import ? supply : sum(n.at[Numbers::kDemand], more_out), sum(n.at[Numbers::kWorldSupply], more_in),
                                    sum(n.at[Numbers::kWorldDemand], more_out), n.at[import ? Numbers::kWorldB : Numbers::kWorldA]};
    const auto world = ask(good.world[kind], abroad, [&] { return game.world_price(direction, abroad); });

    const Side& side = good.side[direction];
    Values v;
    auto& [revenue, unit, desire, shortage, amount, edge] = v.number;
    amount = quantity;
    edge = advantage;
    unit = sum(import ? here : world, fixed::wrap_mul(import ? world : here, -1), side.rates);
    revenue = mul(quantity, unit);

    const auto bought = sum(n.at[Numbers::kDemand], n.at[Numbers::kOtherDemand]), sold = sum(n.at[Numbers::kSupply], n.at[Numbers::kOtherSupply]);
    const auto on_sale = sum(good.sell_orders, sold);
    shortage = 0;
    if (import && good.need > 0) {
        if (const auto wanted = sum(good.buy_orders, bought); wanted > 0) {
            const auto left = created ? on_sale : sum(on_sale, fixed::wrap_mul(quantity, -1));
            shortage = left > 0 ? game.penalty(div(left, wanted)) : define.none_to_buy;
        }
    }

    const auto offered = import ? sum(n.at[Numbers::kWorldDemand], good.world_demand) : sum(mul(quantity, define.reserve), good.world_supply, n.at[Numbers::kWorldSupply]);
    const auto taken = import ? sum(bought, good.exports) : sum(sold, good.imports);
    const auto traded = sum(import ? sold : bought, import ? good.imports : good.exports, created ? quantity : 0);
    if (traded > mul(sum(offered, fixed::wrap_mul(taken, -1)), define.room)) {
        desire = std::numeric_limits<std::int64_t>::min();
        return v;
    }
    auto support = side.subvention;
    if (support > 0 && import && (created ? on_sale < 1 : on_sale <= quantity)) support = mul(support, define.plenty);
    desire = sum(revenue, fixed::wrap_mul(side.tariff, -1), support);
    if (offered > 0) desire = sum(desire, mul(div(taken, offered), define.balance));
    if (shortage > 0) desire = sum(desire, mul(shortage, define.shortage));
    return v;
}

} // namespace v3mac::state_trades
