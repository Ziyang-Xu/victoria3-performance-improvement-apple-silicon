#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

// For every fleet and every stretch of sea it might be sent to, the naval AI asks whether that sea lies
// off the coast of the fleet's home headquarters. Each time the game puts together all provinces that
// headquarters controls and then all seas next to them. Nobody moves while a country thinks about its
// fleets, so here both are put together once for each headquarters.
namespace v3mac::home_seas {
namespace {

using Range = std::uint32_t;  // SProvinceRange: the first province and how many follow it
struct Set { Range* data; std::int32_t capacity, count; void* allocator; };  // CProvinceSet
using Controlled = Set (*)(const void* headquarters);
using Seas = Set (*)(const Set* provinces);
using Think = void (*)(void* ai, const void* state);
void *controlled_at, *seas_at, *think_at;
Controlled native_controlled;
Seas native_seas;
Think native_think;
void (*insert)(Set* set, std::int32_t at, const Range* ranges, std::int32_t count);

struct Coast { std::vector<Range> provinces, seas; bool seas_known = false; };
struct Round {
    int depth = 0;
    std::unordered_map<const void*, Coast> coasts;  // by headquarters
    Coast* last = nullptr;                          // the one asked for last
};
thread_local Round round_now;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> asked, known, checked, mismatched;
Split split;

bool same(const Set& set, const std::vector<Range>& ranges) {
    return static_cast<std::size_t>(set.count) == ranges.size() && (ranges.empty() || !std::memcmp(set.data, ranges.data(), ranges.size() * sizeof(Range)));
}
Set copy(const std::vector<Range>& ranges) {
    Set set{nullptr, 0, 0, at<void*>(0x106c96b60)};
    if (!ranges.empty()) insert(&set, 0, ranges.data(), static_cast<std::int32_t>(ranges.size()));
    return set;
}
template<class Native> Set answer(const std::vector<Range>& ranges, Native native) {
    if (counting()) known.fetch_add(1, std::memory_order_relaxed);
    if (!shadow || checked.fetch_add(1, std::memory_order_relaxed) % shadow) return copy(ranges);
    const auto set = native();
    if (!same(set, ranges) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("home_seas MISMATCH native=%d ranges ours=%zu", set.count, ranges.size());
    return set;
}

Set ours_controlled(const void* headquarters) {
    const auto [place, fresh] = round_now.coasts.try_emplace(headquarters);
    auto& coast = place->second;
    round_now.last = &coast;
    if (!fresh) return answer(coast.provinces, [&] { return native_controlled(headquarters); });
    const auto set = native_controlled(headquarters);
    coast.provinces.assign(set.data, set.data + set.count);
    return set;
}
Set ours_seas(const Set* provinces) {
    auto& coast = *round_now.last;
    if (coast.seas_known) return answer(coast.seas, [&] { return native_seas(provinces); });
    const auto set = native_seas(provinces);
    coast.seas.assign(set.data, set.data + set.count), coast.seas_known = true;
    return set;
}

Set on_controlled(const void* headquarters) {
    if (!round_now.depth) return native_controlled(headquarters);
    if (counting()) asked.fetch_add(1, std::memory_order_relaxed);
    if (!Split::on()) return ours_controlled(headquarters);
    Set result;
    split.run(1, [&] { round_now.last = nullptr, result = native_controlled(headquarters); }, [&] { result = ours_controlled(headquarters); });
    return result;
}
Set on_seas(const Set* provinces) {
    if (!round_now.depth || !round_now.last || !same(*provinces, round_now.last->provinces)) return native_seas(provinces);
    return ours_seas(provinces);
}
void on_think(void* ai, const void* state) {
    if (multiplayer()) return native_think(ai, state);
    if (!round_now.depth++) round_now.coasts.clear(), round_now.last = nullptr;
    native_think(ai, state);
    --round_now.depth;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK3CHQ22GetControlledProvincesEv", &controlled_at});
    symbols.push_back({"__ZNK12CProvinceSet15GetSeaProvincesEv", &seas_at});
    symbols.push_back({"__ZN7CNavyAI19UpdateFleetMissionsERK10CGameState", &think_at});
    symbols.push_back({"__ZN9CPdxArrayI14SProvinceRangeiE8InsertAtEiPKS0_i", reinterpret_cast<void**>(&insert)});
    hooks.push_back({&controlled_at, reinterpret_cast<void*>(on_controlled), reinterpret_cast<void**>(&native_controlled)});
    hooks.push_back({&seas_at, reinterpret_cast<void*>(on_seas), reinterpret_cast<void**>(&native_seas)});
    hooks.push_back({&think_at, reinterpret_cast<void*>(on_think), reinterpret_cast<void**>(&native_think)});
}

void report() {
    log("home_seas asked=%llu known=%llu checked=%llu mismatched=%llu", asked.load(), known.load(), checked.load(), mismatched.load());
    split.report("home_seas");
}

} // namespace v3mac::home_seas
