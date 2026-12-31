#include "sea_distance.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include "supply_path.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <memory>

// Again and again each country works out how far every coast is from its ports and from each of its
// headquarters: a search over all the seas of the world for each of them. Where ports and headquarters
// are hardly ever changes, what a way at sea costs never does, and whether the country may pass is only
// a question at straits, canals and the like. So the results are kept, together with the answers to
// those questions; as long as these are the same, so are the results.
namespace v3mac::sea_distance {
namespace {

struct Nodes { const void* const* items; std::int32_t capacity, count; };  // CPdxArray
struct Allocator {
    virtual ~Allocator();  // two slots
    virtual void* allocate(std::size_t bytes, std::size_t alignment) = 0;
    virtual void release(void* pointer) = 0;
};
using Calculate = void (*)(void* finder, const void* manager, const Nodes& sources, Table& out);
using Rehash = void (*)(Table* table, std::int32_t bits);
using Valid = bool (*)(const void* finder, const void* connection, const void* node);
using Most = std::int64_t (*)(const void* finder);
void *calculate_at, *rehash_at;
Calculate native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, repeats, asked, gates, checked, mismatched, bytes;
Split split;

constexpr std::uintptr_t kFinder = 0x1067315d8;  // methods of CFormationPathfinder
constexpr std::size_t kMost = 2, kValid = 3;     // of these

struct Question { const void *connection, *node; bool allowed; };
// Some places at sea are controlled from the shore, by the state that a certain province there is in.
// One of the ways into such a place, by province; it does not matter which.
struct Gate { std::atomic<const void*> connection, node; };
Gate gate_of[1 << 16];

// Stands in for the finder's methods while the game searches, and writes the questions down.
struct Notes {
    std::vector<Question> questions;
    std::vector<std::uint16_t> gates[2];  // provinces, by what was said
    std::vector<std::uint32_t> seen = std::vector<std::uint32_t>(1 << 16);  // by province: twice the round, and what was said
    std::uint32_t round = 0;
    bool good;

    void begin() {
        questions.clear(), gates[0].clear(), gates[1].clear();
        good = true;
        if (++round == 0x7fffffff) seen.assign(seen.size(), 0), round = 1;
    }
    void gate(const void* connection, const void* node, std::uint16_t province, bool allowed) {
        const auto now = round * 2 + allowed;
        if (seen[province] >> 1 == round) return void(good &= seen[province] == now);
        seen[province] = now;
        gates[allowed].push_back(province);
        gate_of[province].connection.store(connection, std::memory_order_relaxed);
        gate_of[province].node.store(node, std::memory_order_relaxed);
    }
};
thread_local Notes notes;
Valid valid;

// Asks once per state.
class Asked {
    struct Known { std::int32_t state; std::uint32_t round; bool allowed; };
    std::vector<Known> known_ = std::vector<Known>(2048);
    std::uint32_t round_ = 0;

public:
    std::uint64_t count = 0;
    void begin() {
        count = 0;
        if (++round_ == 0) known_.assign(known_.size(), Known{}), round_ = 1;
    }
    template<class Ask>
    bool operator()(std::int32_t state, Ask&& ask) {
        auto& known = known_[static_cast<std::uint32_t>(state) % known_.size()];
        if (known.round != round_ || known.state != state) known = {state, round_, ask()}, ++count;
        return known.allowed;
    }
};

bool on_valid(const void* finder, const void* connection, const void* node) {
    const bool allowed = valid(finder, connection, node);
    const auto type = read<std::uint8_t>(read<const void*>(connection, 8), 4);
    const auto* place = read<const void*>(node, 8);
    if (type != 3 && type != 5 && type != 7) notes.questions.push_back({connection, node, allowed});
    else if (read<std::uint16_t>(place, 4) & 0x200) notes.gate(connection, node, read<std::uint16_t>(place, 0xe), allowed);
    else notes.good &= allowed;  // open sea: always
    return allowed;
}

const void* methods() {  // the copy with on_valid in it
    static const auto copy = [] {
        static const void* table[8];
        const auto* from = at<const void* const*>(kFinder) - 2;  // the object's offset and its type come first
        std::copy(from, from + 2 + 6, table);
        valid = reinterpret_cast<Valid>(const_cast<void*>(table[2 + kValid]));
        table[2 + kValid] = reinterpret_cast<const void*>(on_valid);
        return table + 2;
    }();
    return copy;
}

struct Key {
    std::uint64_t country, options;
    std::int64_t most;  // what a way may cost
    bool operator==(const Key&) const = default;
};
struct Entry {
    std::atomic_flag busy;
    std::uint64_t used = 0, network = 0;
    Key key{};
    std::vector<const void*> sources;
    std::vector<Question> questions;
    std::vector<std::uint16_t> gates[2];
    Result result;
};
constexpr std::size_t kSets = 512, kWays = 4;
Entry entries[kSets * kWays];
std::atomic<std::uint64_t> clock_{0};

struct Turn {  // nobody waits: a thread that comes second searches
    Entry& entry;
    const bool mine;
    explicit Turn(Entry& e) : entry(e), mine(!e.busy.test_and_set(std::memory_order_acquire)) {}
    ~Turn() { if (mine) entry.busy.clear(std::memory_order_release); }
};

Entry* set_of(const Key& key, const Nodes& sources) {
    auto h = key.country ^ key.options << 17;
    for (std::int32_t i = 0; i < sources.count; ++i) h = (h ^ reinterpret_cast<std::uintptr_t>(sources.items[i])) * 0x9e3779b97f4a7c15, h ^= h >> 29;
    return &entries[h % kSets * kWays];
}

bool recall(const Entry& e, const void* finder, const supply_path::Seas& seas, const Nodes& sources, Table& out) {
    if (!std::equal(e.sources.begin(), e.sources.end(), sources.items, sources.items + sources.count)) return false;
    const auto ask = reinterpret_cast<Valid>(const_cast<void*>(read<const void*>(at<const void*>(kFinder), kValid * 8)));
    static thread_local Asked states;
    states.begin();
    for (const auto& q : e.questions)
        if (ask(finder, q.connection, q.node) != q.allowed) return false;
    for (const bool allowed : {false, true})
        for (const auto province : e.gates[allowed]) {
            if (province >= seas.provinces) return false;
            const auto& gate = gate_of[province];
            if (states(seas.states[province], [&] { return ask(finder, gate.connection.load(std::memory_order_relaxed), gate.node.load(std::memory_order_relaxed)); }) != allowed) return false;
        }
    if (counting()) asked.fetch_add(e.questions.size() + states.count, std::memory_order_relaxed), gates.fetch_add(e.gates[0].size() + e.gates[1].size(), std::memory_order_relaxed);
    return e.result.put(out, [](Table& t, std::int32_t bits) { reinterpret_cast<Rehash>(rehash_at)(&t, bits); });
}

// False: the game has to do it, and nothing has been touched.
bool ours(void* finder, const void* manager, const Nodes& sources, Table& out) {
    if (out.count || !sources.count || read<const void*>(finder, 0) != at<const void*>(kFinder)) return false;
    const auto seas = supply_path::seas(manager);
    if (!seas.serial) return false;
    const auto most = reinterpret_cast<Most>(const_cast<void*>(read<const void*>(at<const void*>(kFinder), kMost * 8)))(finder);
    const Key key{read<std::uint64_t>(finder, 0xb8), read<std::uint32_t>(finder, 0xa0) * 65536ull + read<std::uint8_t>(finder, 0x2c) * 256ull + read<std::uint8_t>(finder, 0xcc), most};
    auto* const set = set_of(key, sources);
    for (std::size_t i = 0; i < kWays; ++i) {
        auto& e = set[i];
        const Turn turn(e);
        if (!turn.mine || !e.used || e.network != seas.serial || !(e.key == key) || !recall(e, finder, seas, sources, out)) continue;
        e.used = clock_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (counting()) repeats.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (out.count) return false;
    notes.begin();
    const auto* replaced = methods();
    std::memcpy(finder, &replaced, sizeof replaced);
    native(finder, manager, sources, out);
    const auto* own = at<const void*>(kFinder);
    std::memcpy(finder, &own, sizeof own);
    if (!notes.good) return true;
    Entry* oldest = nullptr;
    std::uint64_t used = ~std::uint64_t{0};
    for (std::size_t i = 0; i < kWays; ++i) {
        const Turn turn(set[i]);
        if (turn.mine && set[i].used < used) used = set[i].used, oldest = &set[i];
    }
    if (!oldest) return true;
    const Turn turn(*oldest);
    if (!turn.mine) return true;
    auto& e = *oldest;
    const auto size = [&] { return e.result.size() * 24 + e.questions.size() * sizeof(Question) + (e.gates[0].size() + e.gates[1].size()) * 2 + e.sources.size() * 8; };
    if (counting()) bytes.fetch_sub(size(), std::memory_order_relaxed);
    e.used = 0;
    if (e.result.take(out)) {
        e.used = clock_.fetch_add(1, std::memory_order_relaxed) + 1, e.network = seas.serial, e.key = key;
        e.sources.assign(sources.items, sources.items + sources.count);
        e.questions = notes.questions;
        for (const auto i : {0, 1}) e.gates[i] = notes.gates[i], e.gates[i].shrink_to_fit();
    }
    if (counting()) bytes.fetch_add(size(), std::memory_order_relaxed);
    return true;
}

struct Scratch : Table {  // empty
    explicit Scratch(const Table& like) : Table{at<Slot*>(0x106c65380), 0, 0, 0, like.load, like.allocator} {}
    ~Scratch() { if (slots != at<Slot*>(0x106c65380)) static_cast<Allocator*>(allocator)->release(slots); }
};

void on_calculate(void* finder, const void* manager, const Nodes& sources, Table& out) {
    const auto go = [&] { if (!ours(finder, manager, sources, out)) native(finder, manager, sources, out); };
    if (multiplayer()) return native(finder, manager, sources, out);
    if (Split::on()) return split.both(1, [&] { Scratch unused(out); native(finder, manager, sources, unused); }, go);
    go();
    if (!counting()) return;
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!shadow || turn % shadow) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    Scratch second(out);
    native(finder, manager, sources, second);
    if (!same(out, second) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("sea_distance MISMATCH: %d sources, %d places, native %d", sources.count, out.count, second.count);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN14NTravelNetwork35CalcSeaProvinceDistancesFromSourcesERNS_11CPathfinderERKNS_8CManagerERK9CPdxArrayIPKNS_5CNodeEiER16CPdxUnorderedMapI18CProvinceReferenceNS_17SMultiSourceEntryE8SPdxHashISD_vENSt3__18equal_toISD_EEE", &calculate_at});
    symbols.push_back({"__ZN22CPdxRobinHoodTableBaseI18CPdxRobinHoodTableIN12NPdxMapEntry9SMapEntryI18CProvinceReferenceN14NTravelNetwork17SMultiSourceEntryEEENS1_12SEntryHasherI8SPdxHashIS3_vES6_EENS1_12SEntryEqualsINSt3__18equal_toIS3_EES6_EEEN18NPdxRobinHoodTable6SEntryES6_SA_SF_E6RehashEi", &rehash_at});
    hooks.push_back({&calculate_at, reinterpret_cast<void*>(on_calculate), reinterpret_cast<void**>(&native)});
}

void report() {
    log("sea_distance calls=%llu repeats=%llu, asked=%llu for %llu gates, %.1f MB kept, checked=%llu mismatched=%llu", calls.load(), repeats.load(), asked.load(), gates.load(), double(bytes.load()) / 1e6, checked.load(), mismatched.load());
    split.report("sea_distance");
}

} // namespace v3mac::sea_distance
