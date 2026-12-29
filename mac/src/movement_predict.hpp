#pragma once
// Decides whether a country would give a new political movement enough support (1.15.3 arm64,
// SPoliticalMovementIdentity::PredictMovementSupport as called by CTickTask_CreateNewPoliticalMovements).
//
// The game computes the exact support: for every pop it runs the script formula of the new movement
// and of each existing one. The task then only compares the result with a threshold. A few large pops
// hold most of the weight, so here pops are taken in order of weight and the work stops as soon as
// the pops that are left can no longer change the answer. Free of game dependencies.
#include "fixed.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace v3mac::movement_predict {

using fixed::I;
using fixed::kOne;

// The three measures of a pop: people who take part in politics, wealth, political strength.
struct Measures {
    I people = 0, wealth = 0, strength = 0;
    void add(const Measures& o) { people += o.people; wealth += o.wealth; strength += o.strength; }
    void sub(const Measures& o) { people -= o.people; wealth -= o.wealth; strength -= o.strength; }
};

struct Row {
    void* pop;
    Measures m;
    double weight = 0;  // only decides the order
    I self = 0;         // support for the new movement
    Measures most;      // what the pop can add at most, given `self`
};

inline I round(I v) { return v >= 0 ? (v + kOne / 2) / kOne : -((kOne / 2 - v) / kOne); }

inline Measures scaled(const Measures& m, I share) {
    return {round(fixed::mul(share, fixed::wrap_mul(m.people, kOne))), round(fixed::wrap_mul(share, m.wealth)),
            round(fixed::wrap_mul(share, m.strength))};
}

struct Problem {
    Measures total;    // of all pops, including those that cannot support anything
    Measures factor;   // weight of each measure in the result
    I share_per_self;  // a pop gives at most self * this
    I threshold;

    I support(const Measures& n) const {
        I value = 0;
        if (total.people > 0) value = fixed::mul(fixed::div(n.people, total.people), factor.people);
        if (total.wealth > 0) value += fixed::mul(fixed::div(n.wealth, total.wealth), factor.wealth);
        if (total.strength > 0) value += fixed::mul(fixed::div(n.strength, total.strength), factor.strength);
        return value;
    }
    I share(I self, I others) const {
        return std::min(fixed::div(self, self + others), fixed::mul(self, share_per_self));
    }
};

struct Work {
    std::uint64_t self = 0, others = 0;  // pops for which each formula was run
};

// Rows must have people >= 1. self(pop) is the support for the new movement, others(pop) the sum
// over the existing ones; both are never negative. Empty when the numbers are outside the range the
// bounds were proven for; the caller then asks the game.
template<class Self, class Others>
std::optional<bool> reaches(const Problem& p, std::vector<Row>& rows, Self self, Others others, Work& work) {
    constexpr I kMargin = 16;            // fixed-point rounding of the three terms, in units of 1/100000
    constexpr I kLarge = 40000000000000;  // share * measure stays far from overflow
    const auto in = [](I v, I high) { return v >= 0 && v <= high; };
    const auto usable = [&](const Measures& m, I high) { return in(m.people, high) && in(m.wealth, high) && in(m.strength, high); };
    if (p.threshold <= 0 || !usable(p.factor, kOne) || !in(p.share_per_self, 1000 * kOne)) return {};
    Measures left;  // the most that undecided pops can still add
    for (const Row& r : rows) {
        if (!usable(r.m, kLarge)) return {};
        left.add(r.m);
    }
    if (!usable(p.total, kLarge * 1000)) return {};

    const auto per = [](I factor, I total) { return total > 0 ? static_cast<double>(factor) / static_cast<double>(total) : 0; };
    const double a = per(p.factor.people, p.total.people), b = per(p.factor.wealth, p.total.wealth),
                 c = per(p.factor.strength, p.total.strength);
    const auto weight = [&](const Measures& m) {
        return a * static_cast<double>(m.people) + b * static_cast<double>(m.wealth) + c * static_cast<double>(m.strength);
    };
    const auto heaviest_first = [](const Row& x, const Row& y) { return x.weight > y.weight; };
    const auto hopeless = [&](const Measures& most) { return p.support(most) + kMargin < p.threshold; };

    for (Row& r : rows) r.weight = weight(r.m);
    std::sort(rows.begin(), rows.end(), heaviest_first);
    std::size_t kept = 0;
    for (Row& r : rows) {
        if (hopeless(left)) return false;
        ++work.self;
        r.self = self(r.pop);
        if (!in(r.self, kLarge)) return {};
        left.sub(r.m);
        if (r.self < 1) continue;
        r.most = scaled(r.m, std::min(kOne, fixed::mul(r.self, p.share_per_self)));
        r.weight = weight(r.most);
        left.add(r.most);
        rows[kept++] = r;
    }
    rows.resize(kept);
    std::sort(rows.begin(), rows.end(), heaviest_first);

    Measures sure;
    for (const Row& r : rows) {
        Measures most = left;
        most.add(sure);
        if (hopeless(most)) return false;
        if (p.support(sure) - kMargin >= p.threshold) return true;
        ++work.others;
        const I other = others(r.pop);
        if (!in(other, kLarge)) return {};
        left.sub(r.most);
        sure.add(scaled(r.m, p.share(r.self, other)));
    }
    return p.support(sure) >= p.threshold;  // every pop counted: this is the game's own number
}

} // namespace v3mac::movement_predict
