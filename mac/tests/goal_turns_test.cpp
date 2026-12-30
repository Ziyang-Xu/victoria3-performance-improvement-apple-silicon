#undef NDEBUG
#include "../src/goal_turns.hpp"
#include <cassert>
#include <cstdio>
#include <initializer_list>

using namespace v3mac::goal_turns;

int main() {
    // Leaving out the impossible never leaves out a turn, whichever of the two numbers holds.
    int kept = 0, checks = 0;
    for (const Turns t : {Turns{4, 200}, Turns{30, 200}, Turns{10, 10}, Turns{1, 1}, Turns{5, 5}})
        for (int sum = -500; sum <= 5000; ++sum, ++checks) {
            const bool may = possible(sum, t);
            kept += may;
            assert(may || (sum % t.often != 0 && sum % t.seldom != 0));
            assert(!may || sum % t.often == 0 || sum % t.seldom == 0);
        }
    assert(!possible(31, {30, 200}) && possible(60, {30, 200}) && possible(200, {30, 200}) && possible(0, {30, 200}));
    std::printf("goal_turns: %d checks, %d kept\n", checks, kept);
}
