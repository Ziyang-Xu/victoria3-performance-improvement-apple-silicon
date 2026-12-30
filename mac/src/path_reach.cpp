#include "path_reach.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <utility>

// To rate invasions and deployments the AI looks for a supply route to each theatre, and for a march
// from each army to each front. Most of them lie in a country whose borders are closed to it, or
// overseas. The game finds that out by walking through every place the army can get to, over a
// thousand nodes each time. Seen from the destination it is plain after a few steps: no connection
// that leads there may be used.
namespace v3mac::path_reach {
namespace {

struct Allocator {
    virtual ~Allocator();  // two slots
    virtual void* allocate(std::size_t bytes, std::size_t alignment) = 0;
    virtual void release(void* pointer) = 0;
};
struct End {  // of a path: a position, whether there is one, and the node next to it
    std::int64_t position[2];
    bool given;
    const void* node;
};
struct Path {  // NTravelNetwork::SPath
    End from, to;
    void* moves;
    std::int32_t capacity, count;
    Allocator* allocator;
    std::int64_t cost, distance;
};
static_assert(sizeof(Path) == 0x68);

using Find = bool (*)(void* finder, Path& path);
using ProvinceAt = std::uint16_t (*)(const std::int64_t* position);
using IsSet = bool (*)(const std::uint16_t* province);
using Nearest = const void* (*)(const void* map, std::uint16_t province, const std::int64_t* position, const void* manager);
using Valid = bool (*)(const void* finder, const void* connection, const void* node);
using Search = bool (*)(void* finder, const void* start, const void* goal);
void *find_at, *search_at;
Find native;
Search native_search;
ProvinceAt province_at;
IsSet is_set;
Nearest nearest;

constexpr std::size_t kLimit = 64, kSingleLimit = 128;
std::uint64_t shadow = 0;
struct Count {
    std::atomic<std::uint64_t> calls, cut, nodes, found, missed, checked, mismatched;
    Split split;
    void report(const char* name) const {
        const auto count = cut.load();
        log("%s calls=%llu cut=%llu nodes=%.1f found=%llu missed=%llu checked=%llu mismatched=%llu", name, calls.load(),
            count, count ? double(nodes) / count : 0, found.load(), missed.load(), checked.load(), mismatched.load());
        split.report(name);
    }
} mixed, single;

struct Scratch : Path {  // for a second opinion
    Scratch(const Path& p) : Path{p.from, p.to, nullptr, 0, 0, p.allocator, 0, 0} {}
    ~Scratch() { if (moves) allocator->release(moves); }
};

Node node_of(const void* finder, const End& end) {  // as the native function begins
    if (end.node || !end.given) return {end.node};
    const auto province = province_at(end.position);
    if (!is_set(&province)) return {nullptr};
    return {nearest(read<const void*>(finder, 8), province, end.position, read<const void*>(finder, 0x10))};
}

// Every connection must be listed at both of its ends, or walking backwards could miss one. The
// network comes from the map definition and stays as it is, so one look at each is enough.
bool two_way(const void* manager) {
    static std::atomic<const void*> good, bad;
    if (good.load(std::memory_order_relaxed) == manager) return true;
    if (bad.load(std::memory_order_relaxed) == manager) return false;
    std::uint64_t ends = 0, alone = 0;
    for (const std::size_t list : {0x10, 0x40})
        for (std::int32_t i = 0, n = read<std::int32_t>(manager, list + 0xc); i < n; ++i) {
            const Node node{read<const char*>(manager, list) + 0x30 * std::ptrdiff_t{i}};
            ends += static_cast<std::uint64_t>(node.degree());
            alone += static_cast<std::uint64_t>(one_way(node));
        }
    log("path_reach network: %llu connection ends, %llu without the other one", ends, alone);
    (alone ? bad : good).store(manager, std::memory_order_relaxed);
    return !alone;
}

template<std::size_t Limit, class Rule, class Second>
bool fails(Count& count, const void* finder, const Rule& rule, Second&& second) {
    const auto valid = read<Valid>(read<const void*>(finder, 0), 0x18);
    const auto size = cut_off<Limit>(rule, [&](const void* connection, Node node) { return valid(finder, connection, node.at); });
    if (!size) return false;
    if (counting()) {
        count.nodes.fetch_add(static_cast<std::uint64_t>(*size), std::memory_order_relaxed);
        if (const auto turn = count.cut.fetch_add(1, std::memory_order_relaxed); shadow && turn % shadow == 0) {
            count.checked.fetch_add(1, std::memory_order_relaxed);
            if (second() && count.mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("path_reach MISMATCH: there is a way, cut off after %d nodes", *size);
        }
    }
    return true;
}

bool find(void* finder, Path& path) {
    const Node from = node_of(finder, path.from), to = node_of(finder, path.to);
    if (from.at && to.at && !(from == to) && two_way(read<const void*>(finder, 0x10))) {
        const bool failed = fails<kLimit>(mixed, finder, Mixed{from, to}, [&] {
            Scratch second(path);
            return native(finder, second);
        });
        if (failed) return false;
    }
    const auto *given_from = path.from.node, *given_to = path.to.node;
    path.from.node = from.at, path.to.node = to.at;  // supply_path needs them, and the game would look them up again
    const bool result = native(finder, path);
    if (!result) path.from.node = given_from, path.to.node = given_to;
    if (counting()) (result ? mixed.found : mixed.missed).fetch_add(1, std::memory_order_relaxed);
    return result;
}

bool on_find(void* finder, Path& path) {
    if (multiplayer()) return native(finder, path);
    if (counting()) mixed.calls.fetch_add(1, std::memory_order_relaxed);
    if (!Split::on()) return find(finder, path);
    bool result;
    mixed.split.both(1, [&] { Scratch unused(path); native(finder, unused); }, [&] { result = find(finder, path); });
    return result;
}

// The caller has looked up the two nodes, they differ, and it reads nothing from a finder that failed.
bool search(void* finder, const void* start, const void* goal) {
    if (two_way(read<const void*>(finder, 0x10))) {
        const Single rule{{start}, {goal}, !read<std::uint8_t>(finder, 0x2c)};
        if (fails<kSingleLimit>(single, finder, rule, [&] { return native_search(finder, start, goal); })) return false;
    }
    const bool result = native_search(finder, start, goal);
    if (counting()) (result ? single.found : single.missed).fetch_add(1, std::memory_order_relaxed);
    return result;
}

bool on_search(void* finder, const void* start, const void* goal) {
    if (multiplayer()) return native_search(finder, start, goal);
    if (counting()) single.calls.fetch_add(1, std::memory_order_relaxed);
    if (!Split::on()) return search(finder, start, goal);
    bool result;  // the finder keeps the way it found, which is the same one in either order
    single.split.both(1, [&] { native_search(finder, start, goal); }, [&] { result = search(finder, start, goal); });
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN14NTravelNetwork11CPathfinder20FindPathLandAndNavalERNS_5SPathE", &find_at});
    symbols.push_back({"__ZN14NTravelNetwork13GetProvinceAtERK7CVectorI11CFixedPointLi2EE", reinterpret_cast<void**>(&province_at)});
    symbols.push_back({"__ZNK18CProvinceReference5IsSetEv", reinterpret_cast<void**>(&is_set)});
    symbols.push_back({"__ZN12_GLOBAL__N_125FindNearestNodeInProvinceERK4CMap18CProvinceReferenceRK7CVectorI11CFixedPointLi2EERKN14NTravelNetwork8CManagerE", reinterpret_cast<void**>(&nearest)});
    symbols.push_back({"__ZN14NTravelNetwork11CPathfinder12FindPathImplERKNS_5CNodeES3_", &search_at});
    hooks.push_back({&search_at, reinterpret_cast<void*>(on_search), reinterpret_cast<void**>(&native_search)});
    hooks.push_back({&find_at, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native)});
}

void report() {
    mixed.report("path_reach supply");
    single.report("path_reach march");
}

} // namespace v3mac::path_reach
