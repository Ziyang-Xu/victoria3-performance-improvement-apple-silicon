#pragma once
// The arithmetic of CTickTask_ProcessEconomicMigration::CalcMigrationDistribution (1.15.3 arm64).
// Free of game dependencies.
#include "fixed.hpp"
#include <algorithm>
#include <cstdint>

namespace v3mac::migration_table {

using fixed::I;

struct Rules {        // script values, read once per call
    I discrimination;  // added to the side that does not discriminate, if the other one does
    I homeland;        // added to the side that is a homeland, if the other one is not
    I least;           // smaller differences attract nobody
    I per_difference;  // people per point of difference
    I community;       // divides difference times size of the community that lives there already
};
struct Side {
    I pull;
    bool unwelcome, home;  // discriminated against in that country; homeland of the culture
};

// How many people of a culture `to` would take from `from`, before all takers share the emigrants.
inline I wanted(const Side& from, const Side& to, I community, const Rules& r) {
    I leave = fixed::kOne, arrive = fixed::kOne;
    if (from.unwelcome && !to.unwelcome) arrive += r.discrimination;
    if (!from.unwelcome && to.unwelcome) leave += r.discrimination;
    if (to.home && !from.home) arrive += r.homeland;
    if (from.home && !to.home) leave += r.homeland;
    const I difference = fixed::wrap_add(fixed::mul(arrive, to.pull), -fixed::mul(leave, from.pull));
    if (difference <= r.least) return 0;
    const I base = fixed::rounded(fixed::mul(r.per_difference, difference));
    const I weighted = fixed::mul(fixed::wrap_mul(community, fixed::kOne), difference);
    const I extra = r.community ? fixed::div(weighted, r.community) : I{0xffffffff};
    return std::max<I>(0, base + fixed::rounded(extra));
}

// The part of each wish that is granted, if `amount` people leave and `sum` are wanted.
inline I granted(I amount, I sum) {
    if (sum < 1) return 0;
    return std::min(fixed::kOne, fixed::div(fixed::wrap_mul(amount, fixed::kOne), fixed::wrap_mul(sum, fixed::kOne)));
}
inline I share(I wish, I part) {  // rounds down
    const I product = fixed::wrap_mul(wish, part), whole = product / fixed::kOne;
    return whole - (product < 0 && product % fixed::kOne != 0);
}

} // namespace v3mac::migration_table
