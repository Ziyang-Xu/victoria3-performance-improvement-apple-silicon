#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

// To deploy its armies the AI rates every pair of army and front, and for each pair it looks for the
// way the supplies would take, and for the ways the army could march to several places at the front.
// A way depends on the country, on a few rules and on the two ends only, and armies share their ends,
// so most of these searches are repeats. While an AI goal is thinking nothing in the world changes
// (its commands are carried out later), so an answer holds until it ends.
namespace v3mac::route_memo {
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
struct Path {  // NTravelNetwork::SPath
    End from, to;
    void* moves;  // SPathMove, plain data
    std::int32_t capacity, count;
    Allocator* allocator;
    std::int64_t cost, distance;
};
static_assert(sizeof(Path) == 0x68);
constexpr std::size_t kMove = 0x50;

struct Key {
    const void* country;
    std::int64_t from[2], to[2];
    const void *from_node, *to_node;
    std::int64_t most;    // what the way may cost
    std::uint32_t rules;  // supplies: the province of the destination, which may be a port
    bool operator==(const Key&) const = default;
    std::size_t hash() const {
        std::uint64_t value = reinterpret_cast<std::uintptr_t>(country) + rules + static_cast<std::uint64_t>(most);
        for (const auto part : {from[0], from[1], to[0], to[1], reinterpret_cast<std::int64_t>(from_node), reinterpret_cast<std::int64_t>(to_node)})
            value = (value ^ static_cast<std::uint64_t>(part)) * 0x9e3779b97f4a7c15, value ^= value >> 29;
        return value;
    }
};
constexpr std::uint32_t kSupplies = 1u << 31;
struct Answer {
    Key key;
    bool found;
    End from, to;
    std::int64_t cost, distance;
    std::size_t first, bytes;  // of the moves
};
class Memo {
    static constexpr std::size_t kTable = 2048, kMost = kTable / 2, kMostBytes = 4 << 20;
    std::uint16_t table_[kTable] = {};
    std::vector<Answer> answers_;
    std::vector<std::uint8_t> moves_;

public:
    void clear() {
        if (answers_.empty()) return;
        std::memset(table_, 0, sizeof(table_));
        answers_.clear();
        moves_.clear();
    }
    const Answer* find(const Key& key) const {
        for (auto at = key.hash() % kTable; table_[at]; at = (at + 1) % kTable)
            if (const auto& answer = answers_[table_[at] - 1u]; answer.key == key) return &answer;
        return nullptr;
    }
    const std::uint8_t* moves(const Answer& answer) const { return moves_.data() + answer.first; }
    void keep(const Key& key, bool found, const Path& path) {
        if (answers_.size() == kMost || moves_.size() > kMostBytes) return;
        const auto* data = static_cast<const std::uint8_t*>(path.moves);
        const auto bytes = static_cast<std::size_t>(path.count) * kMove;
        answers_.push_back({key, found, path.from, path.to, path.cost, path.distance, moves_.size(), bytes});
        moves_.insert(moves_.end(), data, data + bytes);
        auto at = key.hash() % kTable;
        while (table_[at]) at = (at + 1) % kTable;
        table_[at] = static_cast<std::uint16_t>(answers_.size());
    }
};

using Find = bool (*)(const void* country, const void* from, const void* to, Path& path);
using March = bool (*)(const void* finder, Path& path);
using Goal = void (*)(const void* goal, const void* spending, void* commands, void* random);
void *find_at, *march_at, *goal_at;
Find native_find;
March native_march;
Goal native_goal;

thread_local Memo memo;
thread_local bool thinking = false;
thread_local std::uint64_t thoughts = 0;
std::uint64_t shadow = 0;
struct Count {
    std::atomic<std::uint64_t> calls, repeats, checked, mismatched;
    Split split;
    void report(const char* name) const {
        log("%s calls=%llu repeats=%llu checked=%llu mismatched=%llu", name, calls.load(), repeats.load(), checked.load(), mismatched.load());
        split.report(name);
    }
} supplies, marches;

struct Scratch : Path {
    explicit Scratch(const Path& p) : Path{p.from, p.to, nullptr, 0, 0, p.allocator, 0, 0} {}
    ~Scratch() { if (moves) allocator->release(moves); }
};

void answer(const Answer& known, Path& path) {
    path.from = known.from;
    path.to = known.to;
    path.cost = known.cost;
    path.distance = known.distance;
    if (!known.bytes) return;
    path.moves = path.allocator->allocate(known.bytes, 8);
    path.capacity = path.count = static_cast<std::int32_t>(known.bytes / kMove);
    std::memcpy(path.moves, memo.moves(known), known.bytes);
}

bool same_moves(const std::uint8_t* a, const void* moves, std::size_t bytes) {
    const auto* b = static_cast<const std::uint8_t*>(moves);
    for (std::size_t at = 0; at < bytes; at += kMove)  // 0x24 to 0x28 is padding that the game never writes
        if (std::memcmp(a + at, b + at, 0x24) || std::memcmp(a + at + 0x28, b + at + 0x28, kMove - 0x28)) return false;
    return true;
}

bool same(const Answer& known, const Path& path, bool found) {
    return known.found == found && known.cost == path.cost && known.distance == path.distance && known.from.node == path.from.node &&
           known.to.node == path.to.node && known.bytes == static_cast<std::size_t>(path.count) * kMove &&
           same_moves(memo.moves(known), path.moves, known.bytes);
}

template<class Native>
bool search(Count& count, const Key& key, Path& path, Native&& native) {
    if (counting()) count.calls.fetch_add(1, std::memory_order_relaxed);
    if (const auto* known = memo.find(key)) {
        if (counting()) {
            const auto turn = count.repeats.fetch_add(1, std::memory_order_relaxed);
            if (Split::on()) {
                count.split.both(1, [&] { Scratch unused(path); native(unused); }, [&] { Scratch unused(path); answer(*known, unused); });
            } else if (shadow && turn % shadow == 0) {
                count.checked.fetch_add(1, std::memory_order_relaxed);
                Scratch second(path);
                const bool found = native(second);
                if (!same(*known, second, found) && count.mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                    log("route_memo MISMATCH: found %d cost %lld bytes %zu, now %d %lld %zu", known->found, known->cost, known->bytes, found,
                        second.cost, static_cast<std::size_t>(second.count) * kMove);
            }
        }
        answer(*known, path);
        return known->found;
    }
    const bool found = native(path);
    memo.keep(key, found, path);
    return found;
}

bool on_find(const void* country, const void* from, const void* to, Path& path) {
    if (!thinking || path.moves || path.from.given || path.to.given) return native_find(country, from, to, path);
    const Key key{country, {read<std::int64_t>(from, 0), read<std::int64_t>(from, 8)}, {read<std::int64_t>(to, 0), read<std::int64_t>(to, 8)},
                  nullptr, nullptr, 0, kSupplies | read<std::uint16_t>(to, 0x10)};
    return search(supplies, key, path, [&](Path& into) { return native_find(country, from, to, into); });
}

bool on_march(const void* finder, Path& path) {
    if (!thinking || path.moves || path.cost || path.distance || read<const void*>(finder, 0) != at<const void*>(0x1067315d8)) return native_march(finder, path);
    const auto* army = read<const void*>(finder, 0x98);
    // Land or sea, twice, whether borders matter, and whether the army has lost its country.
    const auto rules = read<std::uint8_t>(finder, 0x2c) | (read<std::uint32_t>(finder, 0xa0) & 0xff) << 8 | std::uint32_t{read<std::uint8_t>(finder, 0xcc)} << 16 |
                       (read<std::uint8_t>(army, 0xf8) & 1u) << 24;
    const Key key{read<const void*>(finder, 0xb8), {path.from.position[0], path.from.position[1]}, {path.to.position[0], path.to.position[1]},
                  path.from.node, path.to.node, read<std::int64_t>(finder, 0x30), rules};
    return search(marches, key, path, [&](Path& into) { return native_march(finder, into); });
}

void on_goal(const void* goal, const void* spending, void* commands, void* random) {
    const bool outer = thinking;  // a worker that waits may take on another goal
    memo.clear();
    ++thoughts;
    thinking = !multiplayer();
    native_goal(goal, spending, commands, random);
    thinking = outer;
    ++thoughts;
    memo.clear();
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN14NTravelNetwork19FindSupplyRoutePathERK8CCountryRK15STravelPositionS5_RNS_5SPathE", &find_at});
    symbols.push_back({"__ZNK7CAIGoal22CheckForWantedCommandsERK20SAISpendingVariablesR9CPdxArrayI17CPdxScopedPtrImplI18CJominiCommandBaseLb0EEiER12CCrudeRandom", &goal_at});
    symbols.push_back({"__ZN14NTravelNetwork11CPathfinder8FindPathERNS_5SPathE", &march_at});
    hooks.push_back({&find_at, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native_find)});
    hooks.push_back({&march_at, reinterpret_cast<void*>(on_march), reinterpret_cast<void**>(&native_march)});
    hooks.push_back({&goal_at, reinterpret_cast<void*>(on_goal), reinterpret_cast<void**>(&native_goal)});
}

std::uint64_t thought() { return thinking ? thoughts : 0; }

void report() {
    supplies.report("route_memo supply");
    marches.report("route_memo march");
}

} // namespace v3mac::route_memo
