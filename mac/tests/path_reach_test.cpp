// Random networks in the game's layout: a route is called cut off only if a full search from the start
// fails, and always if few enough nodes lead to the goal.
#include "../src/path_reach.hpp"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <random>
#include <set>
#include <vector>

using namespace v3mac::path_reach;

namespace {

std::mt19937 rng(11);
int pick(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }

struct Definition { std::int32_t id; std::uint8_t type; char rest[27]; };
struct FakeNode { std::int32_t id; char pad[4]; const void* definition; std::int32_t area; char pad2[4]; const void* const* connections; std::int32_t capacity, count; const void* allocator; };
struct FakeConnection { std::int32_t id; char pad[4]; const Definition* definition; const void *a, *b; std::int64_t cost; char pad2[12]; std::int32_t joins; char pad3[8]; };
static_assert(sizeof(FakeNode) == 0x30 && sizeof(FakeConnection) == 0x40);

long checks, failures, cuts, beyond;
void expect(bool ok, const char* what) {
    ++checks;
    if (!ok && ++failures < 10) std::printf("FAILED: %s\n", what);
}

constexpr std::size_t kLimit = 16;

template<class Rule>
void round(Rule rule) {
    const int n = 2 + pick(60), m = pick(3 * n), open = 1 + pick(10);
    std::vector<FakeNode> nodes(static_cast<std::size_t>(n));
    std::vector<Definition> types(9);
    for (int i = 0; i < 9; ++i) types[static_cast<std::size_t>(i)].type = static_cast<std::uint8_t>(i);
    std::vector<FakeConnection> all(static_cast<std::size_t>(m));
    std::vector<std::vector<const void*>> lists(static_cast<std::size_t>(n));
    for (auto& node : nodes) node.area = pick(4) - 1;
    for (auto& c : all) {
        const auto a = static_cast<std::size_t>(pick(n)), b = static_cast<std::size_t>(pick(n));
        c.definition = &types[static_cast<std::size_t>(pick(9))];
        c.a = &nodes[a], c.b = &nodes[b];
        c.joins = !pick(4);
        lists[a].push_back(&c);
        if (a != b) lists[b].push_back(&c);
    }
    for (std::size_t i = 0; i < lists.size(); ++i) nodes[i].connections = lists[i].data(), nodes[i].count = static_cast<std::int32_t>(lists[i].size());
    int alone = 0;
    for (auto& node : nodes) alone += one_way({&node});
    expect(!alone, "every connection is listed at both ends");

    std::set<std::pair<const void*, const void*>> closed;
    for (auto& c : all) {
        if (pick(10) >= open) closed.insert({&c, c.a});
        if (pick(10) >= open) closed.insert({&c, c.b});
    }
    const auto valid = [&](const void* c, Node to) { return !closed.count({c, to.at}); };
    const Node start{&nodes[0]}, goal{&nodes[1]};
    rule.start = start, rule.goal = goal;
    // Everything the start can get to, and everything that can get to the goal, by plain searches.
    const auto flood = [&](Node first, bool forward) {
        std::set<const void*> seen{first.at};
        for (std::deque<Node> queue{first}; !queue.empty(); queue.pop_front())
            for (std::int32_t i = 0; i < queue.front().degree(); ++i) {
                const void* c = queue.front().connection(i);
                const Node here = queue.front(), there = other_end(c, here), from = forward ? here : there, to = forward ? there : here;
                if (there.at && rule(c, from, to) && valid(c, to) && seen.insert(there.at).second) queue.push_back(there);
            }
        return seen;
    };
    const bool reachable = flood(start, true).count(goal.at);
    const auto sources = flood(goal, false);
    expect(reachable == (sources.count(start.at) != 0), "both directions agree");
    const auto result = cut_off<kLimit>(rule, valid);
    expect(!(result && reachable), "a reachable goal is never cut off");
    if (!reachable) {
        const bool small = sources.size() <= kLimit;
        expect(result.has_value() == small, "found whenever few nodes lead to the goal");
        expect(!result || *result == static_cast<int>(sources.size()), "number of nodes");
        ++(small ? cuts : beyond);
    }
    if (m) {  // a connection missing at one end must be noticed
        const auto& c = all[static_cast<std::size_t>(pick(m))];
        if (c.a != c.b) {
            --const_cast<FakeNode*>(static_cast<const FakeNode*>(c.a))->count;
            int missing = 0;
            for (auto& node : nodes) missing += one_way({&node});
            expect(missing == 1 || lists[static_cast<std::size_t>(static_cast<const FakeNode*>(c.a) - nodes.data())].back() != &c, "missing end");
        }
    }
}

} // namespace

int main() {
    for (int i = 0; i < 100000; ++i) round(Mixed{});
    for (int i = 0; i < 100000; ++i) round(Single{{}, {}, i % 2 == 0});
    std::printf("path_reach_test: %ld checks, %ld cut off, %ld beyond the limit, %ld failures\n", checks, cuts, beyond, failures);
    return failures != 0;
}
