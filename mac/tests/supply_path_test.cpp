// Random networks in the game's layout: the search on the compact copy finds the same way, connection
// by connection, as a plain transcription of the game's.
#include "../src/supply_path.hpp"
#include <cstdio>
#include <queue>
#include <random>
#include <set>
#include <tuple>

using namespace v3mac::supply_path;
using v3mac::path_reach::type_of;

namespace {

std::mt19937 rng(5);
int pick(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }
long checks, failures, found, longest, remembered;
void expect(bool ok, const char* what) {
    ++checks;
    if (!ok && ++failures < 10) std::printf("FAILED: %s\n", what);
}

struct NodeDefinition { std::int32_t id; std::uint16_t flags; char pad[8]; std::uint16_t gate; std::int64_t x, y; };
struct ConnectionDefinition { std::int32_t id; std::uint8_t type; char rest[27]; };
struct FakeNode { std::int32_t id; std::uint16_t pad, province; const void* definition; std::int32_t area; char pad2[4]; const void* const* connections; std::int32_t capacity, count; const void* allocator; };
struct FakeConnection { std::int32_t id; char pad[4]; const ConnectionDefinition* definition; const FakeNode *a, *b; std::int64_t cost; char pad2[12]; std::int32_t joins; char pad3[8]; };
struct FakeManager { char pad[0x10]; const void* land; std::int32_t c1, lands; char pad2[0x20]; const void* sea; std::int32_t c2, seas; };
static_assert(sizeof(FakeNode) == 0x30 && sizeof(FakeConnection) == 0x40 && offsetof(FakeManager, sea) == 0x40 && offsetof(FakeManager, seas) == 0x4c);

std::int64_t slow_length(std::int64_t x, std::int64_t y) {  // CVector<CFixedPoint, 2>::CalcLength
    const std::int64_t n = x * x + y * y;
    if (n < 2) return n;
    std::int64_t root = std::int64_t{1} << (32 - __builtin_clzll(static_cast<unsigned long long>(n)) / 2);
    for (;;) {
        const auto next = (n / root + root) / 2;
        if (next >= root) return root;
        root = next;
    }
}

// As CPathfinder::FindPathLandAndNaval does it.
template<class Valid>
bool plain(const std::vector<FakeNode>& land, const std::vector<FakeNode>& sea, const FakeNode* start, const FakeNode* goal, const Rules& r, std::int64_t at_sea, Valid&& valid, std::vector<const FakeConnection*>& way) {
    const auto definition = [](const FakeNode* n) { return static_cast<const NodeDefinition*>(n->definition); };
    const auto on_land = [&](const FakeNode* n) { return (definition(n)->flags & 0x7f) != 0; };
    const auto index = [&](const FakeNode* n) { return n->id + (on_land(n) ? 0 : static_cast<int>(land.size())); };
    const auto rest = [&](const FakeNode* n) {
        auto x = definition(n)->x - definition(goal)->x;
        if (r.whole) { if (x > r.half) x = r.whole - x; else if (x < -r.half) x += r.whole; }
        return slow_length(x, definition(n)->y - definition(goal)->y);
    };
    struct Item { bool changed; std::int64_t estimate; int index; std::int64_t cost; const FakeNode* node; };
    const auto later = [](const Item& a, const Item& b) { return std::tie(a.changed, a.estimate, a.index) > std::tie(b.changed, b.estimate, b.index); };
    std::priority_queue<Item, std::vector<Item>, decltype(later)> queue(later);
    std::vector<int> state(land.size() + sea.size());
    std::vector<std::int64_t> cost(state.size());
    std::vector<const FakeConnection*> via(state.size());
    queue.push({false, rest(start), index(start), 0, start});
    const bool both = on_land(start) && on_land(goal);
    while (!queue.empty()) {
        const auto top = queue.top();
        queue.pop();
        if (top.cost > r.most) return false;
        if (state[static_cast<std::size_t>(top.index)] == 2) continue;
        if (top.node == goal) {
            for (const auto* at = goal; const auto* c = via[static_cast<std::size_t>(index(at))]; at = c->a == at ? c->b : c->a) way.push_back(c);
            return true;
        }
        state[static_cast<std::size_t>(top.index)] = 2;
        for (int i = 0; i < top.node->count; ++i) {
            const auto* c = static_cast<const FakeConnection*>(top.node->connections[i]);
            const auto* far = c->a == top.node ? c->b : c->a;
            const auto type = c->definition->type;
            const bool l = type == 1 || type == 2 || type == 8;
            if (l && goal->area != -1 && !c->joins && top.node->area != start->area && far->area != goal->area) continue;
            const auto at = static_cast<std::size_t>(index(far));
            if (state[at] == 2 || !valid(c, far)) continue;
            const auto total = top.cost + (l ? c->cost : v3mac::fixed::mul(at_sea, c->cost));
            if (state[at] && cost[at] <= total) continue;
            state[at] = 1, cost[at] = total, via[at] = c;
            queue.push({both && (top.changed || type == 6), total + rest(far), static_cast<int>(at), total, far});
        }
    }
    return false;
}

void round(Search& search) {
    const int lands = 1 + pick(40), seas = pick(30), n = lands + seas, m = pick(4 * n), grid = pick(2) ? 4 : 2000;
    std::vector<NodeDefinition> spots(static_cast<std::size_t>(n));
    std::vector<ConnectionDefinition> types(10);
    for (int i = 0; i < 10; ++i) types[static_cast<std::size_t>(i)].type = static_cast<std::uint8_t>(i);
    std::vector<FakeNode> land(static_cast<std::size_t>(lands)), sea(static_cast<std::size_t>(seas));
    std::vector<FakeNode*> all;
    for (auto& x : land) all.push_back(&x);
    for (auto& x : sea) all.push_back(&x);
    for (int i = 0; i < n; ++i) {
        auto& spot = spots[static_cast<std::size_t>(i)];
        spot.flags = static_cast<std::uint16_t>(i < lands ? 1 << pick(7) : 0x80 << pick(3));
        spot.gate = static_cast<std::uint16_t>(pick(9));
        spot.x = pick(grid) * 100000LL + (grid > 4 ? pick(100000) : 0), spot.y = pick(grid) * 100000LL;
        auto& node = *all[static_cast<std::size_t>(i)];
        node.id = i < lands ? i : i - lands;
        node.province = static_cast<std::uint16_t>(pick(9));
        node.definition = &spot;
        node.area = pick(5) - 1;
    }
    std::vector<FakeConnection> links(static_cast<std::size_t>(m));
    std::vector<std::vector<const void*>> lists(static_cast<std::size_t>(n));
    for (auto& c : links) {
        const auto a = static_cast<std::size_t>(pick(n)), b = static_cast<std::size_t>(pick(n));
        const bool both = a < land.size() && b < land.size(), neither = a >= land.size() && b >= land.size();
        const int kinds[] = {1, 2, 8, 1};
        c.definition = &types[static_cast<std::size_t>(both ? kinds[pick(4)] : neither ? 3 + pick(3) : pick(8) ? 6 : pick(10))];
        c.a = all[a], c.b = all[b];
        c.cost = pick(3) ? pick(5) * 100000LL : pick(300000000);
        c.joins = !pick(4);
        lists[a].push_back(&c);
        if (a != b) lists[b].push_back(&c);
    }
    for (std::size_t i = 0; i < lists.size(); ++i) all[i]->connections = lists[i].data(), all[i]->count = static_cast<std::int32_t>(lists[i].size());
    FakeManager manager{};
    manager.land = land.data(), manager.lands = lands, manager.sea = sea.data(), manager.seas = seas;
    Network net;
    const std::int64_t at_sea = pick(2) ? 100000 : 20000 + pick(400000);
    expect(net.build(Network::source(&manager, at_sea)), "network is usable");
    for (int i = 0; i < n; ++i) {
        const auto* node = all[static_cast<std::size_t>(i)];
        const auto* spot = static_cast<const NodeDefinition*>(node->definition);
        const auto at = net.find(node);
        const auto& place = net.places[at];
        expect(place.number == static_cast<Index>(i) && net.nodes[at] == node && place.land == (i < lands) && place.gate == ((spot->flags & 0x200) != 0), "place of a node");
        expect(net.provinces[at].own == node->province && net.provinces[at].gate == spot->gate, "provinces of a node");
    }
    // As CFormationPathfinder::IsConnectionValid: straits of their own, open sea, otherwise it depends on
    // the state that a province is in.
    std::vector<std::int32_t> states(9);
    for (auto& s : states) s = pick(6);
    std::set<std::pair<std::int32_t, bool>> shut;
    for (int s = 0; s < 6; ++s) for (const bool land_way : {false, true}) if (!pick(4)) shut.insert({s, land_way});
    const auto valid = [&](const void* connection, const void* to) {
        const auto type = type_of(connection);
        if (type == 0) return false;
        if (type == 4 || type >= 8) return static_cast<const FakeConnection*>(connection)->cost % 7 != 3;
        const auto* node = static_cast<const FakeNode*>(to);
        const auto* spot = static_cast<const NodeDefinition*>(node->definition);
        const bool gate = type > 2 && spot->flags & 0x200;
        if (type != 1 && type != 2 && type != 6 && !gate) return true;
        const std::size_t province = gate ? spot->gate : node->province;
        return province >= states.size() || !shut.count({states[province], type <= 2});
    };
    // A second pass asks the same again after some places have opened or closed: what is remembered must
    // be what a search would find now.
    Memory memory(2);
    Changes changes;
    Access access;
    std::vector<std::pair<std::size_t, std::size_t>> asked;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 && m) {  // costs change
            changes.anything();
            for (int j = pick(6); j-- > 0;) {
                auto& c = links[static_cast<std::size_t>(pick(m))];
                c.cost = pick(300000000);
                bool changed = false;
                expect(net.refresh(&c, changed) && changed, "new cost fits");
            }
            expect(!net.outdated(), "costs are the game's");
            auto& c = links[static_cast<std::size_t>(pick(m))];
            const auto before = c.cost;
            c.cost = std::int64_t{1} << 32;
            bool changed = false;
            expect(!net.refresh(&c, changed) && net.outdated(), "cost that does not fit");
            c.cost = before;
            expect(net.refresh(&c, changed) && !net.outdated(), "and back");
        }
        const bool again = i >= 8 && !asked.empty();
        if (again && !pick(3)) {
            if (pick(2)) {  // a state opens or closes
                const std::pair<std::int32_t, bool> one{pick(6), pick(2)};
                if (!shut.erase(one)) shut.insert(one);
            } else {  // a province changes hands
                const auto province = static_cast<std::uint16_t>(pick(9));
                states[province] = pick(6);
                changes.province(province);
            }
        }
        const auto [s, g] = again ? asked[static_cast<std::size_t>(pick(static_cast<int>(asked.size())))] : std::pair{static_cast<std::size_t>(pick(n)), static_cast<std::size_t>(pick(n))};
        if (s == g) continue;
        asked.push_back({s, g});
        const bool wraps = pick(2);
        const Rules rules{again || pick(4) ? INT64_MAX / 4 : pick(2000) * 100000LL, wraps ? grid * 50000LL : 0, wraps ? grid * 100000LL : 0};
        std::vector<const FakeConnection*> expected, way;
        const bool there = plain(land, sea, all[s], all[g], rules, at_sea, valid, expected);
        const auto start = net.find(all[s]), goal = net.find(all[g]);
        const Memory::Key key{1, 2, start, goal, rules};
        std::vector<Memory::Question> questions;
        std::vector<Index> steps;
        bool known = false;
        const bool recalled = memory.recall(key, changes, known, steps, [&](const Memory::Question& q) { return valid(net.connections[q.edge], net.nodes[q.place]) == static_cast<bool>(q.allowed); });
        access.begin();
        const auto answer = search.run(net, start, goal, rules, [&](Index edge, Index place, Search::Kind kind) {
            const bool allowed = access(net, states, place, kind, [&] {
                questions.push_back({edge, place, valid(net.connections[edge], net.nodes[place])});
                return static_cast<bool>(questions.back().allowed);
            });
            expect(allowed == valid(net.connections[edge], net.nodes[place]), "asked once per state");
            return allowed;
        });
        expect(answer != Answer::unable, "numbers fit");
        const bool ours = answer == Answer::found;
        expect(there == ours, "same answer");
        std::vector<Index> now;
        if (ours) search.walk(net, goal, [&](Index edge, Index, Index) { now.push_back(edge); });
        if (recalled) ++remembered, expect(known == ours && steps == now, "what is remembered");
        else memory.keep(key, changes.now(), ours, now, questions, access.provinces);
        if (!there || !ours) continue;
        ++found;
        auto at = goal;
        search.walk(net, goal, [&](Index edge, Index before, Index after) {
            expect(after == at, "steps join");
            way.push_back(static_cast<const FakeConnection*>(net.connections[edge])), at = before;
        });
        expect(at == start && way == expected, "same way");
        longest = std::max(longest, static_cast<long>(way.size()));
    }
}

} // namespace

int main() {
    for (int i = 0; i < 2000000; ++i) {
        const std::int64_t span = std::int64_t{1} << (1 + pick(30)), x = static_cast<std::int64_t>(rng()) % span, y = static_cast<std::int64_t>(rng()) % span;
        expect(length(x, y) == slow_length(x, y), "length");
    }
    Search search;
    for (int i = 0; i < 60000; ++i) round(search);
    std::printf("supply_path_test: %ld checks, %ld ways, longest %ld, %ld remembered, %ld failures\n", checks, found, longest, remembered, failures);
    return failures != 0;
}
