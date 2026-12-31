#pragma once
// The game's search for a mixed route over land and sea (CPathfinder::FindPathLandAndNaval), step by
// step the same A*, on a compact copy of the network. See supply_path.cpp.
#include "fixed.hpp"
#include "path_reach.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace v3mac::supply_path {

using path_reach::Node;
using Index = std::uint32_t;

inline bool is_land(const void* definition) { return read<std::uint16_t>(definition, 4) & 0x7f; }  // of a node
inline bool over_land(std::uint8_t type) { return type == 1 || type == 2 || type == 8; }            // of a connection

// CVector<CFixedPoint, 2>::CalcLength: the integer root, rounded down.
inline std::int64_t length(std::int64_t x, std::int64_t y) {
    const auto square = static_cast<std::uint64_t>(x) * static_cast<std::uint64_t>(x) + static_cast<std::uint64_t>(y) * static_cast<std::uint64_t>(y);
    auto root = static_cast<std::uint64_t>(std::sqrt(static_cast<double>(square)));
    while (root * root > square) --root;
    while ((root + 1) * (root + 1) <= square) ++root;
    return static_cast<std::int64_t>(root);
}

// The place of a point on a curve that fills the square, so that neighbours end up close together.
inline std::uint64_t along_curve(std::uint32_t x, std::uint32_t y) {
    std::uint64_t distance = 0;
    for (std::uint32_t half = std::uint32_t{1} << 30; half; half >>= 1) {
        const bool right = x & half, up = y & half;
        distance = distance << 2 | ((right ? 3u : 0u) ^ (up ? 1u : 0u));
        if (!up) {
            if (right) x = ~x, y = ~y;
            std::swap(x, y);
        }
    }
    return distance;
}

// Nodes, neighbours and positions stay as they are for as long as a map is loaded. Costs do not:
// `refresh` has to be told. Areas are read from the game each time.
class Network {
public:
    static constexpr int kNumberBits = 17;
    static constexpr Index kNone = ~Index{0};

    struct Edge {
        Index far : 24, type : 8;
        std::uint32_t cost;  // as the search counts it, that is with the factor for the sea
    };
    struct Place {
        std::int32_t x, y;
        Index first;                                     // edge; they end where those of the next place begin
        Index number : kNumberBits, land : 1, gate : 1;  // by the game's count; passable only with access to another province
    };
    struct Provinces { std::uint16_t own, gate; };

    std::vector<Place> places;  // neighbours close together
    std::vector<Edge> edges;
    std::vector<const void*> nodes, connections;  // of places and edges, in the game
    std::vector<Provinces> provinces;             // of places
    std::vector<Index> where;                     // place by number: the land nodes, then those at sea

    // Which network this is a copy of.
    struct Source {
        const void *manager, *land, *sea;
        std::int32_t lands, seas;
        std::int64_t at_sea;  // factor for the cost of connections that are not over land
        bool operator==(const Source&) const = default;
    };
    static Source source(const void* manager, std::int64_t at_sea) {
        return {manager, read<const void*>(manager, 0x10), read<const void*>(manager, 0x40), read<std::int32_t>(manager, 0x1c), read<std::int32_t>(manager, 0x4c), at_sea};
    }
    Source from{};

    // False if something does not fit; then the game has to search.
    bool build(const Source& s) {
        from = s;
        struct Raw { const void *node, *definition; std::int64_t x, y; };
        std::vector<Raw> raw;
        for (const auto& [list, count] : {std::pair{s.land, s.lands}, std::pair{s.sea, s.seas}})
            for (std::int32_t i = 0; i < count; ++i) {
                const void* node = static_cast<const char*>(list) + 0x30 * std::ptrdiff_t{i};
                const auto* definition = read<const void*>(node, 8);
                if (read<std::int32_t>(node, 0) != i || is_land(definition) != (list == s.land)) return false;
                raw.push_back({node, definition, read<std::int64_t>(definition, 0x10), read<std::int64_t>(definition, 0x18)});
                if ((raw.back().x | raw.back().y) >> 31) return false;  // also if one is negative
            }
        if (raw.size() >> kNumberBits) return false;
        std::vector<std::pair<std::uint64_t, Index>> order;
        for (Index i = 0; i < raw.size(); ++i) order.push_back({along_curve(static_cast<std::uint32_t>(raw[i].x), static_cast<std::uint32_t>(raw[i].y)), i});
        std::sort(order.begin(), order.end());
        places.clear(), edges.clear(), nodes.clear(), connections.clear(), provinces.clear();
        where.resize(raw.size());
        for (Index i = 0; i < raw.size(); ++i) where[order[i].second] = i;
        for (const auto& [unused, number] : order) {
            const auto& r = raw[number];
            places.push_back({static_cast<std::int32_t>(r.x), static_cast<std::int32_t>(r.y), static_cast<Index>(edges.size()), number, is_land(r.definition), (read<std::uint16_t>(r.definition, 4) & 0x200) != 0});
            provinces.push_back({read<std::uint16_t>(r.node, 6), read<std::uint16_t>(r.definition, 0xe)});
            nodes.push_back(r.node);
            const Node node{r.node};
            for (std::int32_t i = 0; i < node.degree(); ++i) {
                const void* connection = node.connection(i);
                const auto far = find(path_reach::other_end(connection, node).at);
                if (far == kNone) return false;
                edges.push_back({far, path_reach::type_of(connection), 0});
                connections.push_back(connection);
                if (!price(edges.back(), connection)) return false;
            }
        }
        places.push_back({0, 0, static_cast<Index>(edges.size()), 0, 0, 0});
        by_connection_.clear();
        for (Index i = 0; i < edges.size(); ++i) by_connection_.push_back({connections[i], i});
        std::sort(by_connection_.begin(), by_connection_.end());
        return true;
    }

    // Takes over what a connection costs now. False: it does not fit.
    bool refresh(const void* connection, bool& changed) {
        auto it = std::lower_bound(by_connection_.begin(), by_connection_.end(), std::pair{connection, Index{0}});
        bool good = true;
        for (; it != by_connection_.end() && it->first == connection; ++it) {
            auto& edge = edges[it->second];
            const auto before = edge.cost;
            good &= price(edge, connection);
            changed |= edge.cost != before;
        }
        return good;
    }

    // Edges whose cost is not the game's; for checks.
    std::size_t outdated() const {
        std::size_t count = 0;
        for (Index i = 0; i < edges.size(); ++i) {
            auto edge = edges[i];
            count += !price(edge, connections[i]) || edge.cost != edges[i].cost;
        }
        return count;
    }

    Index find(const void* node) const {
        const auto within = [&](const void* list, std::int32_t count) {
            const auto offset = reinterpret_cast<std::uintptr_t>(node) - reinterpret_cast<std::uintptr_t>(list);
            return offset < 0x30 * static_cast<std::uintptr_t>(count) && offset % 0x30 == 0 ? static_cast<Index>(offset / 0x30) : kNone;
        };
        if (const auto land = within(from.land, from.lands); land != kNone) return where[land];
        const auto sea = within(from.sea, from.seas);
        return sea == kNone ? kNone : where[sea + static_cast<Index>(from.lands)];
    }

private:
    std::vector<std::pair<const void*, Index>> by_connection_;

    bool price(Edge& edge, const void* connection) const {
        const auto own = read<std::int64_t>(connection, 0x20);
        if (own >> 32) return false;  // also if negative
        const auto cost = over_land(edge.type) ? own : fixed::mul(from.at_sea, own);
        if (cost >> 32) return false;
        edge.cost = static_cast<std::uint32_t>(cost);
        return true;
    }
};

struct Rules {
    std::int64_t most;         // what the way may cost
    std::int64_t half, whole;  // width of the map; 0: it does not wrap around
};

enum class Answer { found, none, unable };  // unable: the numbers got too big, the game has to search

class Search {
    // Smallest first: ways that have not left a land network, then the estimate, then the game's number
    // of the node. No two entries are alike, so every correct queue hands them out in the same order.
    using Entry = std::uint64_t;
    static constexpr int kNumberBits = Network::kNumberBits, kEstimateBits = 63 - kNumberBits;
    static Entry entry(bool changed, std::int64_t estimate, Index number) {
        return Entry{changed} << 63 | static_cast<Entry>(estimate) << kNumberBits | number;
    }
    static Index number(Entry e) { return static_cast<Index>(e & ((Entry{1} << kNumberBits) - 1)); }
    static std::int64_t estimate(Entry e) { return static_cast<std::int64_t>(e << 1 >> (kNumberBits + 1)); }

    static constexpr auto kClosed = std::numeric_limits<std::int64_t>::min(), kUnknown = std::numeric_limits<std::int64_t>::max();
    struct Mark {
        std::int64_t cost;            // of the best way there so far; closed: nothing can be better
        std::uint32_t round;
        std::uint32_t rest;           // the least it can cost from there to the goal
        Index via;                    // edge
        std::uint8_t asked, allowed;  // per kind of connection
    };
    std::vector<Mark> marks_;
    std::vector<Entry> queue_;  // heap, four children each
    std::uint32_t round_ = 0;

    void push(Entry added) {
        auto at = queue_.size();
        queue_.push_back(added);
        auto* const q = queue_.data();
        while (at) {
            const auto parent = (at - 1) / 4;
            if (q[parent] < added) break;
            q[at] = q[parent];
            at = parent;
        }
        q[at] = added;
    }
    Entry pop() {
        auto* const q = queue_.data();
        const Entry top = q[0], last = queue_.back();
        queue_.pop_back();
        const auto size = queue_.size();
        if (!size) return top;
        // The last one nearly always belongs far down: let the gap sink all the way, then rise.
        std::size_t at = 0, child = 1;
        for (; child + 4 <= size; child = at * 4 + 1) {
            const auto a = child + (q[child + 1] < q[child]), b = child + 2 + (q[child + 3] < q[child + 2]);
            const auto least = q[b] < q[a] ? b : a;
            q[at] = q[least];
            at = least;
        }
        if (child < size) {
            auto least = child;
            for (auto other = child + 1; other < size; ++other) least = q[other] < q[least] ? other : least;
            q[at] = q[least];
            at = least;
        }
        while (at) {
            const auto parent = (at - 1) / 4;
            if (q[parent] < last) break;
            q[at] = q[parent];
            at = parent;
        }
        q[at] = last;
        return top;
    }

public:
    // Whether a connection may be used depends, for each of these kinds, only on the node it leads to.
    enum Kind : std::uint8_t { kEach = 0, kLand = 1, kSea = 2, kShore = 4 };
    static constexpr Kind kind(std::uint8_t type) {
        constexpr Kind kinds[] = {kEach, kLand, kLand, kSea, kEach, kSea, kShore, kSea};
        return type < sizeof(kinds) ? kinds[type] : kEach;
    }
    std::uint64_t visited = 0;

    // valid(edge, place it leads to, kind)
    template<class Valid>
    Answer run(const Network& net, Index start, Index goal, const Rules& rules, Valid&& valid) {
        if (marks_.size() < net.places.size() || ++round_ == 0) marks_.assign(net.places.size(), Mark{}), round_ = 1;
        queue_.clear();
        auto* const marks = marks_.data();
        const auto* const places = net.places.data();
        const auto* const edges = net.edges.data();
        const auto* const where = net.where.data();
        const std::int64_t to_x = places[goal].x, to_y = places[goal].y;
        const auto rest = [&](Index place) {
            auto x = places[place].x - to_x;
            if (rules.whole) x = x > rules.half ? rules.whole - x : x < -rules.half ? x + rules.whole : x;
            return static_cast<std::uint32_t>(length(x, places[place].y - to_y));
        };
        const auto area = [&](Index place) { return Node{net.nodes[place]}.area(); };
        const auto from_area = area(start), to_area = area(goal);
        const bool both_land = places[start].land && places[goal].land;
        marks[start] = {0, round_, rest(start), Network::kNone, 0, 0};
        push(entry(false, marks[start].rest, places[start].number));
        while (!queue_.empty()) {
            const Entry next = pop();
            const auto here = where[number(next)];
            auto& m = marks[here];
            const auto cost = estimate(next) - m.rest;
            if (cost > rules.most) return Answer::none;
            if (m.cost == kClosed) continue;
            if (here == goal) return Answer::found;
            m.cost = kClosed;
            ++visited;
            if (!queue_.empty()) __builtin_prefetch(&edges[places[where[number(queue_[0])]].first]);
            const bool changed = next >> 63, leaving = to_area == -1 || area(here) == from_area;
            for (auto i = places[here].first, end = places[here + 1].first; i < end; ++i) {
                const auto edge = edges[i];
                auto& far = marks[edge.far];
                const auto total = cost + edge.cost;
                if (total >= (far.round == round_ ? far.cost : kUnknown)) continue;
                if (!leaving && over_land(edge.type) && !read<std::int32_t>(net.connections[i], 0x34) && area(edge.far) != to_area) continue;
                if (far.round != round_) far = {kUnknown, round_, rest(edge.far), Network::kNone, 0, 0};
                const auto kind = Search::kind(edge.type);
                if (kind == kEach) {
                    if (!valid(i, edge.far, kind)) continue;
                } else {
                    if (!(far.asked & kind)) {
                        far.asked |= kind;
                        if (valid(i, edge.far, kind)) far.allowed |= kind;
                    }
                    if (!(far.allowed & kind)) continue;
                }
                const auto least = total + far.rest;
                if (least >> kEstimateBits) return Answer::unable;
                far.cost = total;
                far.via = i;
                __builtin_prefetch(&edges[places[edge.far].first]);
                push(entry(both_land && (changed || edge.type == 6), least, places[edge.far].number));
            }
        }
        return Answer::none;
    }

    // After success, from the goal back to the start: step(edge, place before, place after).
    template<class Step>
    void walk(const Network& net, Index goal, Step&& step) const {
        for (Index at = goal; marks_[at].via != Network::kNone;) {
            const auto via = marks_[at].via;
            const auto before = net.find(path_reach::other_end(net.connections[via], Node{net.nodes[at]}).at);
            step(via, before, at);
            at = before;
        }
    }
};

// Whether the country may pass, as CFormationPathfinder::IsConnectionValid says. Except at straits that
// depends only on the state on the far side, or on the one that controls the passage there, and on
// whether the way is over land: then the game may be asking for no country in particular.
class Access {
    struct Known { std::uint64_t key; std::uint32_t round; bool allowed; };
    std::vector<Known> known_ = std::vector<Known>(2048);
    std::uint32_t round_ = 0;

public:
    std::vector<std::uint16_t> provinces;  // whose states mattered

    void begin() {
        provinces.clear();
        if (++round_ == 0) known_.assign(known_.size(), Known{}), round_ = 1;
    }
    template<class Ask>
    bool operator()(const Network& net, const std::vector<std::int32_t>& states, Index place, Search::Kind kind, Ask&& ask) {
        const bool gate = net.places[place].gate && kind != Search::kLand;
        if (kind == Search::kSea && !gate) return true;
        const auto province = gate ? net.provinces[place].gate : net.provinces[place].own;
        if (kind == Search::kEach || province >= states.size()) return ask();
        provinces.push_back(province);
        const auto key = std::uint64_t{static_cast<std::uint32_t>(states[province])} << 1 | (kind == Search::kLand);
        auto& known = known_[key % known_.size()];
        if (known.round != round_ || known.key != key) known = {key, round_, ask()};
        return known.allowed;
    }
};

// When something that a search reads was last changed, counted in changes: the state that a province is
// in, or anything else.
class Changes {
    std::mutex mutex_;
    std::atomic<std::uint64_t> now_{1}, all_{1};
    std::vector<std::atomic<std::uint64_t>> provinces_ = std::vector<std::atomic<std::uint64_t>>(1 << 16);

    void set(std::atomic<std::uint64_t>& place) {
        std::lock_guard guard(mutex_);
        const auto next = now_.load(std::memory_order_relaxed) + 1;
        place.store(next, std::memory_order_relaxed);
        now_.store(next, std::memory_order_release);
    }

public:
    void province(std::uint16_t id) { set(provinces_[id]); }
    void anything() { set(all_); }
    std::uint64_t now() const { return now_.load(std::memory_order_acquire); }
    std::uint64_t last_of_all() const { return all_.load(std::memory_order_acquire); }
    // Whether these provinces, and all that is no province's, are as they were.
    bool spared(std::uint64_t since, const std::vector<std::uint16_t>& provinces) const {
        if (last_of_all() > since) return false;
        std::uint64_t latest = 0;
        for (const auto id : provinces) latest = std::max(latest, provinces_[id].load(std::memory_order_relaxed));
        return latest <= since;
    }
};

// Finished searches. One goes the same way again if the network has not changed and every question it
// asked (may this country pass here?) has the same answer now, whatever has happened in between. A
// question is asked once per state, so the provinces it came past have to be in the same states.
class Memory {
public:
    struct Question { Index edge, place : 31, allowed : 1; };
    struct Key {
        std::uint64_t country, options;  // only to keep the searches of different countries apart
        Index start, goal;
        Rules rules;
        bool operator==(const Key& o) const {
            return country == o.country && options == o.options && start == o.start && goal == o.goal && rules.most == o.rules.most && rules.half == o.rules.half && rules.whole == o.rules.whole;
        }
        std::size_t hash() const {
            std::uint64_t h = country ^ options << 17;
            for (const auto part : {std::uint64_t{start} << 32 | goal, static_cast<std::uint64_t>(rules.most)}) h = (h ^ part) * 0x9e3779b97f4a7c15, h ^= h >> 29;
            return h;
        }
    };

    explicit Memory(std::size_t sets) : entries_(sets * kWays) {}

    // same(question): whether its answer still holds. The steps are edges, from the goal back.
    template<class Same>
    bool recall(const Key& key, const Changes& changes, bool& found, std::vector<Index>& steps, Same&& same) {
        auto* const set = set_of(key);
        for (std::size_t i = 0; i < kWays; ++i) {
            auto& e = set[i];
            const Turn turn(e);
            if (!turn.mine || !e.used || !(e.key == key)) continue;
            const auto now = changes.now();
            if (e.version != now && !changes.spared(e.version, e.provinces)) return false;
            for (const auto& question : e.questions)
                if (!same(question)) return false;
            e.used = clock_.fetch_add(1, std::memory_order_relaxed) + 1;
            e.version = now;
            found = e.found;
            steps = e.steps;
            return true;
        }
        return false;
    }
    // Takes the place of an older answer to the same, or else of the one not used for longest.
    void keep(const Key& key, std::uint64_t version, bool found, const std::vector<Index>& steps, const std::vector<Question>& questions, const std::vector<std::uint16_t>& provinces) {
        if (questions.size() > kMost || steps.size() > kMost || provinces.size() > 16 * kMost) return;
        auto* const set = set_of(key);
        Entry* oldest = nullptr;
        std::uint64_t used = ~std::uint64_t{0};
        for (std::size_t i = 0; i < kWays; ++i) {
            const Turn turn(set[i]);
            if (!turn.mine) continue;
            const auto rank = set[i].used && set[i].key == key ? 0 : set[i].used + 1;
            if (rank < used) used = rank, oldest = set + i;
        }
        if (!oldest) return;
        const Turn turn(*oldest);
        if (!turn.mine) return;
        auto& e = *oldest;
        e.used = clock_.fetch_add(1, std::memory_order_relaxed) + 1, e.found = found, e.version = version, e.key = key, e.steps = steps, e.questions = questions, e.provinces = provinces;
    }

private:
    static constexpr std::size_t kMost = 1024, kWays = 4;
    struct Entry {
        std::atomic_flag busy;
        bool found = false;
        std::uint64_t used = 0, version = 0;  // used: when; 0: never
        Key key{};
        std::vector<Index> steps;
        std::vector<Question> questions;
        std::vector<std::uint16_t> provinces;
    };
    struct Turn {  // nobody waits: a thread that comes second searches
        Entry& entry;
        const bool mine;
        explicit Turn(Entry& e) : entry(e), mine(!e.busy.test_and_set(std::memory_order_acquire)) {}
        ~Turn() { if (mine) entry.busy.clear(std::memory_order_release); }
    };
    Entry* set_of(const Key& key) { return &entries_[key.hash() % (entries_.size() / kWays) * kWays]; }
    std::vector<Entry> entries_;
    std::atomic<std::uint64_t> clock_{0};
};

} // namespace v3mac::supply_path
