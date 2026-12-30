// Tests migration_table.hpp against the same formula in exact 128 bit arithmetic.
#include "../src/migration_table.hpp"
#include <cstdio>
#include <random>

using namespace v3mac::migration_table;
using Wide = __int128;

namespace {
Wide part(Wide a, Wide b) { return a * b / 100000; }
Wide half_away(Wide a) { return (a >= 0 ? a + 50000 : a - 50000) / 100000; }
Wide expected(const Side& from, const Side& to, Wide community, const Rules& r) {
    const Wide arrive = 100000 + (from.unwelcome && !to.unwelcome ? r.discrimination : 0) + (to.home && !from.home ? r.homeland : 0);
    const Wide leave = 100000 + (!from.unwelcome && to.unwelcome ? r.discrimination : 0) + (from.home && !to.home ? r.homeland : 0);
    const Wide difference = part(arrive, to.pull) - part(leave, from.pull);
    if (difference <= r.least) return 0;
    const Wide people = half_away(part(r.per_difference, difference)) + half_away(part(community * 100000, difference) * 100000 / r.community);
    return people > 0 ? people : 0;
}
}

int main() {
    std::mt19937_64 random(1);
    const auto below = [&](I n) { return static_cast<I>(random() % static_cast<std::uint64_t>(n)); };
    long checks = 0, failures = 0, some = 0, capped = 0;
    for (int i = 0; i < 2000000; ++i) {
        const Rules rules{below(200000), below(200000), below(3) ? 0 : below(500000), below(5000000), 1 + below(50000000)};
        const Side from{below(20000000) - 1000000, below(2) != 0, below(2) != 0}, to{below(20000000), below(2) != 0, below(2) != 0};
        const I community = below(4) ? below(5000000) : 0;
        const I wish = wanted(from, to, community, rules);
        ++checks, some += wish > 0;
        failures += wish != static_cast<I>(expected(from, to, community, rules));

        const I sum = wish + below(100000), amount = below(100000), grant = granted(amount, sum), got = share(wish, grant);
        const Wide exact = sum < 1 ? 0 : std::min<Wide>(100000, Wide{amount} * 100000 / sum);
        capped += grant == 100000;
        ++checks;
        failures += grant != static_cast<I>(exact) || got != static_cast<I>(Wide{wish} * exact / 100000) || got > std::min(wish, sum > 0 ? amount : 0);
    }
    failures += share(-1, 50000) != -1 || share(-3, 100000) != -3 || granted(5, 0) != 0;  // rounds down
    std::printf("migration_table: %ld checks, %ld wishes, %ld granted in full, %ld failures\n", checks, some, capped, failures);
    return failures || !some || !capped;
}
