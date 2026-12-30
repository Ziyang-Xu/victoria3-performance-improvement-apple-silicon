#include "supply_path.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>

// Every army on the move looks for the way its supplies take, each day, one army after the other; the
// AI does the same for the places it might send them to. A search walks through a thousand nodes. The
// game keeps nodes, connections, their definitions, and five arrays about the state of the search
// apart, clears those arrays each time, and asks for every connection whether the country may pass.
// Here the network is copied once into a few dense lists, sorted so that neighbours on the map are
// neighbours in memory, and the country is asked about each state once.
//
// Two things in the copy change while the game runs, and each is written in one place only: what a
// connection costs (when the development at one of its ends does) and which state a province is in.
//
// Most searches have been made before, a day or a month ago. A search depends on the network and on what
// it is told about passing. So the questions are kept with the way found, and if all answers are still
// the same, the way is too.
namespace v3mac::supply_path {
namespace {

struct Allocator {
    virtual ~Allocator();  // two slots
    virtual void* allocate(std::size_t bytes, std::size_t alignment) = 0;
    virtual void release(void* pointer) = 0;
};
struct End {
    std::int64_t position[2];
    bool given;
    const void* node;
};
struct Move {  // NTravelNetwork::SPathMove
    std::int64_t from[2], to[2];
    std::uint16_t from_province, to_province;
    std::int64_t distance, cost;
    const void *from_node, *to_node, *connection;
};
struct Path {  // NTravelNetwork::SPath
    End from, to;
    Move* moves;
    std::int32_t capacity, count;
    Allocator* allocator;
    std::int64_t cost, distance;
};
static_assert(sizeof(Path) == 0x68 && sizeof(Move) == 0x50 && offsetof(Move, distance) == 0x28);

using Find = bool (*)(void* finder, Path& path);
using Valid = bool (*)(const void* finder, const void* connection, const void* node);
using Recalculate = void (*)(void* manager);
using Develop = void (*)(const void* region, const void* manager, std::uint64_t authorize);
using Areas = void (*)(void* manager, const void* region, std::uint64_t authorize);
using SetState = void (*)(void* province, const void* state);
using Connections = const void* (*)(const void* manager, const void* region, std::uint64_t authorize);
using GameState = const void* (*)();
void *find_at, *recalculate_at, *develop_at, *set_state_at, *areas_at, *connections_at, *game_state_at;
Find native;
Recalculate native_recalculate;
Develop native_develop;
SetState native_set_state;
Areas native_areas;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, found_count, visited, checked, mismatched, asked, developed, moved, outdated, repeats, changes;
Split split;

struct Scratch : Path {
    explicit Scratch(const Path& p) : Path{p.from, p.to, nullptr, 0, 0, p.allocator, 0, 0} {}
    ~Scratch() { if (moves) allocator->release(moves); }
};

struct Copy {
    Network net;
    const void* game;                  // state of the game
    std::vector<std::int32_t> states;  // of the provinces
    std::uint64_t age;
    bool usable;

    const void* province(std::size_t id) const { return read<const void* const*>(game, 0x98)[id]; }
};
std::atomic<Copy*> current;
std::atomic<std::uint64_t> age;  // the game has worked out the whole network anew this many times

std::atomic<std::uint64_t> version;  // of all that a search reads from the network
void change() { version.fetch_add(1, std::memory_order_relaxed); if (counting()) changes.fetch_add(1, std::memory_order_relaxed); }

const Copy* copy(const void* manager) {
    const auto source = Network::source(manager, *at<const std::int64_t*>(0x106dde600));
    const auto* game = reinterpret_cast<GameState>(game_state_at)();
    const auto fits = [&](const Copy* c) { return c && c->net.from == source && c->game == game && c->age == age.load(std::memory_order_relaxed); };
    const auto* c = current.load(std::memory_order_acquire);
    if (!fits(c)) {
        static std::mutex mutex;
        static std::unique_ptr<Copy> latest, former;  // the former one, in case a worker still searches it
        std::lock_guard guard(mutex);
        c = current.load(std::memory_order_acquire);
        if (!fits(c)) {
            former = std::move(latest);
            latest = std::make_unique<Copy>();
            latest->game = game;
            latest->age = age.load(std::memory_order_relaxed);
            latest->usable = game && latest->net.build(source);
            if (latest->usable) {
                latest->states.resize(static_cast<std::size_t>(std::max(read<std::int32_t>(game, 0xa4), 0)));
                for (std::size_t i = 0; i < latest->states.size(); ++i) latest->states[i] = read<std::int32_t>(latest->province(i), 0x14);
            }
            log("supply_path network: %d places on land, %d at sea, %zu connection ends, %zu provinces%s", source.lands, source.seas, latest->net.edges.size(), latest->states.size(), latest->usable ? "" : ", not usable");
            change();
            current.store(latest.get(), std::memory_order_release);
            c = latest.get();
        }
    }
    return c->usable ? c : nullptr;
}

void on_recalculate(void* manager) {
    native_recalculate(manager);
    age.fetch_add(1, std::memory_order_relaxed);
}

void on_areas(void* manager, const void* region, std::uint64_t authorize) {
    native_areas(manager, region, authorize);
    change();
}

void on_develop(const void* region, const void* manager, std::uint64_t authorize) {
    native_develop(region, manager, authorize);
    auto* const c = current.load(std::memory_order_acquire);
    if (!c || !c->usable || c->net.from.manager != manager) return;
    const auto* list = reinterpret_cast<Connections>(connections_at)(manager, region, authorize);
    const auto* const* connections = read<const void* const*>(list, 0);
    const auto count = read<std::int32_t>(list, 0xc);
    bool changed = false;
    for (std::int32_t i = 0; i < count; ++i)
        if (!c->net.refresh(connections[i], changed)) c->usable = false;
    if (changed) change();
    if (counting()) developed.fetch_add(1, std::memory_order_relaxed);
}

void on_set_state(void* province, const void* state) {
    native_set_state(province, state);
    auto* const c = current.load(std::memory_order_acquire);
    if (!c || !c->usable || c->game != reinterpret_cast<GameState>(game_state_at)()) return;
    const auto id = read<std::uint32_t>(province, 0x10);
    if (const auto now = read<std::int32_t>(province, 0x14); id < c->states.size() && c->province(id) == province && c->states[id] != now) {
        c->states[id] = now;
        change();
    }
    if (counting()) moved.fetch_add(1, std::memory_order_relaxed);
}

// Whether the country may pass, as CFormationPathfinder::IsConnectionValid says. Except at straits that
// depends only on the state on the far side, or on the one that controls the passage there, and on
// whether the way is over land: then the game may be asking for no country in particular.
class Access {
    struct Known { std::uint64_t key; std::uint32_t round; bool allowed; };
    std::vector<Known> known_ = std::vector<Known>(2048);
    std::uint32_t round_ = 0;

public:
    void begin() {
        if (++round_ == 0) known_.assign(known_.size(), Known{}), round_ = 1;
    }
    template<class Ask>
    bool operator()(const Copy& c, Index place, Search::Kind kind, Ask&& ask) {
        const bool gate = c.net.places[place].gate && kind != Search::kLand;
        if (kind == Search::kSea && !gate) return true;
        const auto province = gate ? c.net.provinces[place].gate : c.net.provinces[place].own;
        if (kind == Search::kEach || province >= c.states.size()) return ask();
        const auto key = std::uint64_t{static_cast<std::uint32_t>(c.states[province])} << 1 | (kind == Search::kLand);
        auto& known = known_[key % known_.size()];
        if (known.round != round_ || known.key != key) known = {key, round_, ask()};
        return known.allowed;
    }
};

End end_at(const Network& net, Index place) { return {{net.places[place].x, net.places[place].y}, true, net.nodes[place]}; }

// nullopt: not a search this copy was made for.
std::optional<bool> ours(const void* finder, Path& path) {
    if (!path.from.node || !path.to.node || path.from.node == path.to.node || path.moves || path.cost || path.distance ||
        read<const void*>(finder, 0) != at<const void*>(0x1067315d8)) return {};
    const auto* c = copy(read<const void*>(finder, 0x10));
    if (!c) return {};
    const auto& net = c->net;
    const auto start = net.find(path.from.node), goal = net.find(path.to.node);
    if (start == Network::kNone || goal == Network::kNone) return {};
    const bool wraps = read<std::uint8_t>(read<const void*>(finder, 8), 0x10) == 1;
    const Rules rules{read<std::int64_t>(finder, 0x30), wraps ? read<std::int32_t>(finder, 0x20) * fixed::kOne : 0, wraps ? read<std::int32_t>(finder, 0x18) * fixed::kOne : 0};
    const auto valid = read<Valid>(read<const void*>(finder, 0), 0x18);
    static thread_local std::vector<Index> steps;  // edges, from the goal back
    static thread_local std::vector<Memory::Question> questions;
    static Memory memory(1024);
    const Memory::Key key{read<std::uint64_t>(finder, 0xb8), read<std::uint32_t>(finder, 0xa0) * 256ull + read<std::uint8_t>(finder, 0xcc), start, goal, rules};
    const auto now = version.load(std::memory_order_relaxed);
    bool found = false;
    if (memory.recall(key, now, found, steps, [&](const Memory::Question& q) { return valid(finder, net.connections[q.edge], net.nodes[q.place]) == static_cast<bool>(q.allowed); })) {
        if (counting()) repeats.fetch_add(1, std::memory_order_relaxed);
    } else {
        static thread_local Search search;
        static thread_local Access access;
        search.visited = 0;
        access.begin();
        questions.clear();
        steps.clear();
        const auto answer = search.run(net, start, goal, rules, [&](Index edge, Index place, Search::Kind kind) {
            return access(*c, place, kind, [&] {
                const bool allowed = valid(finder, net.connections[edge], net.nodes[place]);
                questions.push_back({edge, place, allowed});
                return allowed;
            });
        });
        if (answer == Answer::unable) return {};
        found = answer == Answer::found;
        if (found) search.walk(net, goal, [&](Index edge, Index, Index) { steps.push_back(edge); });
        memory.keep(key, now, found, steps, questions);
        if (counting()) visited.fetch_add(search.visited, std::memory_order_relaxed), asked.fetch_add(questions.size(), std::memory_order_relaxed);
    }
    if (counting()) found_count.fetch_add(found, std::memory_order_relaxed);
    if (!found) return false;
    auto count = static_cast<std::int32_t>(steps.size());
    path.moves = static_cast<Move*>(path.allocator->allocate(sizeof(Move) * steps.size(), 8));
    path.capacity = path.count = count;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto before = i + 1 < steps.size() ? net.edges[steps[i + 1]].far : start, after = net.edges[steps[i]].far;
        const auto &a = net.places[before], &b = net.places[after];
        const auto* connection = net.connections[steps[i]];
        const auto distance = read<std::int64_t>(read<const void*>(connection, 8), 0x18), cost = read<std::int64_t>(connection, 0x20);
        path.moves[--count] = {{a.x, a.y}, {b.x, b.y}, net.provinces[before].own, net.provinces[after].own, distance, cost, net.nodes[before], net.nodes[after], connection};
        path.cost += cost;
        path.distance += distance;
    }
    path.from = end_at(net, start);
    path.to = end_at(net, goal);
    return true;
}

bool same(const Path& a, const Path& b) {
    const auto alike = [](const End& x, const End& y) { return x.position[0] == y.position[0] && x.position[1] == y.position[1] && x.given == y.given && x.node == y.node; };
    if (!alike(a.from, b.from) || !alike(a.to, b.to) || a.count != b.count || a.cost != b.cost || a.distance != b.distance) return false;
    for (std::int32_t i = 0; i < a.count; ++i)  // 0x24 to 0x28 is padding
        if (std::memcmp(&a.moves[i], &b.moves[i], 0x24) || std::memcmp(&a.moves[i].distance, &b.moves[i].distance, sizeof(Move) - 0x28)) return false;
    return true;
}

bool on_find(void* finder, Path& path) {
    if (multiplayer()) return native(finder, path);
    if (Split::on()) {
        bool result;
        split.both(1, [&] { Scratch unused(path); native(finder, unused); }, [&] { const auto r = ours(finder, path); result = r ? *r : native(finder, path); });
        return result;
    }
    const auto result = ours(finder, path);
    if (!result) return native(finder, path);
    if (counting()) {
        const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
        if (shadow && turn % shadow == 0) {
            checked.fetch_add(1, std::memory_order_relaxed);
            Scratch second(path);
            const bool found = native(finder, second);
            if ((found != *result || (found && !same(path, second))) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("supply_path MISMATCH: %d cost %lld moves %d, native %d %lld %d", *result, path.cost, path.count, found, second.cost, second.count);
            if (const auto* c = turn / shadow % 32 == 0 ? copy(read<const void*>(finder, 0x10)) : nullptr) {
                auto wrong = c->net.outdated();
                for (std::size_t i = 0; i < c->states.size(); ++i) wrong += c->states[i] != read<std::int32_t>(c->province(i), 0x14);
                outdated.fetch_add(wrong, std::memory_order_relaxed);
            }
        }
    }
    return *result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN14NTravelNetwork11CPathfinder20FindPathLandAndNavalERNS_5SPathE", &find_at});
    symbols.push_back({"__ZN14NTravelNetwork8CManager11RecalcCacheEv", &recalculate_at});
    symbols.push_back({"__ZN12_GLOBAL__N_140UpdateConnectionDevelopmentInStateRegionERK20CStateRegionTemplateRKN14NTravelNetwork8CManagerE10TAuthorizeINS3_5SAuthEE", &develop_at});
    symbols.push_back({"__ZN9CProvince8SetStateEP6CState", &set_state_at});
    symbols.push_back({"__ZN14NTravelNetwork8CManager31RecalcNodeAreasAndAdjacenciesInERK20CStateRegionTemplate10TAuthorizeINS_5SAuthEE", &areas_at});
    symbols.push_back({"__ZNK14NTravelNetwork8CManager28AccessStateRegionConnectionsERK20CStateRegionTemplate10TAuthorizeINS_5SAuthEE", &connections_at});
    symbols.push_back({"__Z24LogicGetCurrentGameStatev", &game_state_at});
    hooks.push_back({&find_at, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native)});
    hooks.push_back({&recalculate_at, reinterpret_cast<void*>(on_recalculate), reinterpret_cast<void**>(&native_recalculate)});
    hooks.push_back({&develop_at, reinterpret_cast<void*>(on_develop), reinterpret_cast<void**>(&native_develop)});
    hooks.push_back({&set_state_at, reinterpret_cast<void*>(on_set_state), reinterpret_cast<void**>(&native_set_state)});
    hooks.push_back({&areas_at, reinterpret_cast<void*>(on_areas), reinterpret_cast<void**>(&native_areas)});
}

void report() {
    const auto each = [](const auto& sum) { return calls > repeats ? double(sum) / double(calls - repeats) : 0; };
    log("supply_path calls=%llu repeats=%llu network changes=%llu found=%llu, each search visited=%.0f asked=%.0f, regions developed %llu, provinces moved %llu, checked=%llu mismatched=%llu outdated=%llu", calls.load(), repeats.load(), changes.load(), found_count.load(),
        each(visited), each(asked), developed.load(), moved.load(), checked.load(), mismatched.load(), outdated.load());
    split.report("supply_path");
}

} // namespace v3mac::supply_path
