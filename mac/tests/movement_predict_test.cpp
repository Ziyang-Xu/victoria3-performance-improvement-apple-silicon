// Tests movement_predict.hpp against a plain transcription of the native loop (100a0c250).
#include "../src/movement_predict.hpp"
#include <cmath>
#include <cstdio>
#include <random>

using namespace v3mac::movement_predict;

int main() {
    struct Pop { Measures m; I self, others; };
    std::mt19937_64 random(1);
    const auto below = [&](I n) { return static_cast<I>(random() % static_cast<std::uint64_t>(n)); };
    long checks = 0, failures = 0, close = 0, yes = 0, refused = 0;
    std::uint64_t full = 0, used = 0;
    for (int round_ = 0; round_ < 120000; ++round_) {
        const int kind = round_ % 6;
        std::vector<Pop> pops(static_cast<std::size_t>(below(kind == 5 ? 4 : 200)));
        Measures total;
        std::vector<Row> rows;
        bool huge = false;
        for (Pop& p : pops) {
            const I size = static_cast<I>(std::exp(static_cast<double>(below(1000)) / (kind == 1 ? 60 : 90)));  // long tail
            p.m = {below(8) ? size : 0, below(6) ? size * below(5000) : 0, below(3) ? size * below(200000) : 0};
            if (kind == 2) p.m.wealth *= 40000, p.m.strength *= 1000;  // the approximate branches of div and mul
            p.self = below(3) ? below(300000) : 0;
            p.others = below(4) ? below(900000) : 0;
            huge |= std::max({p.m.people, p.m.wealth, p.m.strength}) > 40000000000000;
            total.add(p.m);
            if (p.m.people > 0) rows.push_back({&p, p.m, 0, 0, {}});
        }
        Problem problem{total, {below(kOne + 1), below(kOne + 1), below(kOne + 1)}, below(200001), 0};

        Measures sum;
        std::uint64_t cost = 0;
        for (const Pop& p : pops) {
            if (p.m.people < 1) continue;
            ++cost;
            if (p.self < 1) continue;
            cost += 8;
            sum.add(scaled(p.m, problem.share(p.self, p.others)));
        }
        const I exact = problem.support(sum);
        // Half of the thresholds sit on or next to the exact value.
        problem.threshold = round_ & 1 ? exact + below(5) - 2 : below(kOne);

        Work work;
        const auto answer = reaches(problem, rows, [](void* p) { return static_cast<Pop*>(p)->self; },
                                    [](void* p) { return static_cast<Pop*>(p)->others; }, work);
        if (!answer) {  // allowed only outside the proven range
            ++refused;
            failures += problem.threshold > 0 && !huge;
            continue;
        }
        ++checks;
        close += std::abs(exact - problem.threshold) <= 2;
        yes += *answer;
        failures += *answer != (exact >= problem.threshold);
        full += cost, used += work.self + 8 * work.others;
    }
    std::printf("movement_predict_test: %ld checks (%ld close, %ld yes, %ld left to the game), %.0f%% of the work, %ld failures\n",
                checks, close, yes, refused, 100.0 * static_cast<double>(used) / static_cast<double>(full), failures);
    return failures != 0;
}
