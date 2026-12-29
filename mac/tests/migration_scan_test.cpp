// Tests migration_scan.hpp against the native walk (100c4df90..100c4e28c).
#include "../src/migration_scan.hpp"
#include <algorithm>
#include <cstdio>
#include <random>

using namespace v3mac::migration_scan;

int main() {
    struct Pop { int culture; bool barred; };
    std::mt19937 random(1);
    const auto below = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    long checks = 0, failures = 0, native_tests = 0, our_tests = 0;
    Candidates candidates;  // shared by all rounds, like the one of a worker thread
    for (int round = 0; round < 20000; ++round) {
        std::vector<Pop> pops(static_cast<std::size_t>(below(round % 4 ? 60 : 400)));
        std::vector<Entry> list;
        for (Pop& p : pops) {
            p = {below(5), below(3) == 0};
            list.push_back({&p, below(6) ? below(50) : 0});
        }
        auto mirror = list;
        for (int culture = 0; culture < 5; ++culture) {
            candidates.forget();
            for (int target = below(12); target > 0; --target) {
                if (list.empty()) break;  // the native code does not reach the walk
                std::int64_t wanted = 1 + below(120), same = wanted;
                Entry *at = list.data(), *end = at + list.size();
                Entry *m = mirror.data(), *m_end = m + mirror.size();
                for (;;) {
                    at = candidates.next(at, end, [&](const void* p) {
                        ++our_tests;
                        const Pop& pop = *static_cast<const Pop*>(p);
                        return pop.culture == culture && !pop.barred;
                    });
                    for (; m != m_end; ++m) {
                        ++native_tests;
                        const Pop& pop = *static_cast<const Pop*>(m->pop);
                        if (m->left >= 1 && pop.culture == culture && !pop.barred) break;
                    }
                    ++checks;
                    if (at - list.data() != m - mirror.data()) { ++failures; break; }
                    if (at == end) break;
                    if (at->left > wanted && below(4) == 0) break;  // the game also gives up on a target early
                    const auto moved = std::min(at->left, wanted);
                    at->left -= moved, wanted -= moved;
                    m->left -= std::min(m->left, same), same -= moved;
                    if (++at == end || wanted < 1) break;
                    ++m;
                }
            }
        }
    }
    std::printf("migration_scan_test: %ld checks, %ld tests instead of %ld, %ld failures\n", checks, our_tests, native_tests, failures);
    return failures != 0;
}
