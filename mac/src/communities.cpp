#include "communities.hpp"
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

// A state keeps a list of the communities its cultures have formed. To find the one of a culture, the
// game looks up community after community, and it does so for every culture of every state in every tick
// and again for the acceptance of people. Here a small table tells the culture of each community, and
// only the one found is looked up. The task that removes old communities asks for each of them whether
// the state is a homeland before it asks whether the community has its turn today, which is so for one
// in 28; here the game is only given those. And every tick each community is told that its culture
// still lives there; for that the communities found are kept until one of the state's lists changes.
namespace v3mac::communities {
namespace {

using Find = const void* (*)(const void* state, std::uint32_t culture);
using Purge = void (*)(const void* task, const void* context);
using Create = void* (*)(void* state);
Find find_target, find_const_target, native_find, native_find_const;
Purge purge_target, native_purge, refresh_target, native_refresh;
Create create_target, native_create;
const void* (*access)(const std::uint32_t* id);
const void* (*lookup_culture)(const std::uint32_t* id);
const void* (*culture_manager)(const void* game);
const void* (*game_state)();

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, steps, unknown, checked, mismatched, communities_seen, given, states_known, states_learnt;
Split split, split_purge, split_refresh;
Cultures* cultures;

std::uint32_t culture_of(const void* community) { return read<std::uint32_t>(community, 0x10); }

const void* find(const void* state, std::uint32_t culture, Find native) {
    const auto* const ids = read<const std::uint32_t*>(state, 0xc30);
    const auto count = read<std::int32_t>(state, 0xc3c);
    const void* result = *at<const void* const*>(0x106c5f118);  // nobody
    std::uint64_t missed = 0;
    std::int32_t i = 0;
    for (; i < count; ++i) {
        std::uint32_t known;
        if (!Cultures::fits(ids[i])) return native(state, culture);
        if (cultures->get(ids[i], known) && known != culture) continue;
        const auto* const community = access(ids + i);
        known = culture_of(community);
        cultures->set(ids[i], known);
        ++missed;
        if (known != culture) continue;
        result = community;
        break;
    }
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed), steps.fetch_add(static_cast<std::uint64_t>(i), std::memory_order_relaxed), unknown.fetch_add(missed, std::memory_order_relaxed);
    return result;
}

const void* look(const void* state, std::uint32_t culture, Find native) {
    if (culture == kNobody || multiplayer()) return native(state, culture);
    if (Split::on()) {
        const void* result = nullptr;
        split.run(1, [&] { result = native(state, culture); }, [&] { result = find(state, culture, native); });
        return result;
    }
    const auto* const result = find(state, culture, native);
    if (shadow && counting() && !(calls.load(std::memory_order_relaxed) % shadow)) {
        const auto* const expected = native(state, culture);
        checked.fetch_add(1, std::memory_order_relaxed);
        if (expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("communities MISMATCH culture=%u native=%u ours=%u", culture, read<std::uint32_t>(expected, 8), read<std::uint32_t>(result, 8));
        return expected;
    }
    return result;
}

const void* on_find(const void* state, std::uint32_t culture) { return look(state, culture, native_find); }
const void* on_find_const(const void* state, std::uint32_t culture) { return look(state, culture, native_find_const); }

struct Task { const void* unused[2]; const void* const* begin; const void* const* end; };  // the captured list

void purge(const void* task, const void* context) {
    static thread_local std::vector<const void*> chosen;
    const auto hours = read<std::int32_t>(read<const void*>(context, 8), 8);
    const auto *const *community = read<const void* const*>(task, 0x10), *const *const end = read<const void* const*>(task, 0x18);
    if (counting()) communities_seen.fetch_add(static_cast<std::uint64_t>(end - community), std::memory_order_relaxed);
    chosen.clear();
    for (; community != end; ++community)
        if (due(hours, read<std::uint32_t>(*community, 8))) chosen.push_back(*community);
    if (counting()) given.fetch_add(chosen.size(), std::memory_order_relaxed);
    if (chosen.empty()) return;
    const Task less{{nullptr, nullptr}, chosen.data(), chosen.data() + chosen.size()};
    native_purge(&less, context);
}

void on_purge(const void* task, const void* context) {
    if (multiplayer()) return native_purge(task, context);
    if (Split::on()) return split_purge.run(1, [&] { native_purge(task, context); }, [&] { purge(task, context); });
    purge(task, context);
}

// Every culture that lives in a state is seen there today, and its community remembers the day.
struct Seen {
    const void* state = nullptr;
    std::vector<const void*> cultures;      // as in the state's own lists
    std::vector<std::uint32_t> communities;
    std::vector<char*> found;               // the communities of these cultures
};
std::vector<Seen> seen;

void learn(Seen& s, const void* state, const void* const* cultures, std::int32_t culture_count, const std::uint32_t* ids, std::int32_t count, const void* manager) {
    s.state = state;
    s.cultures.assign(cultures, cultures + culture_count);
    s.communities.assign(ids, ids + count);
    s.found.clear();
    for (const auto* type : s.cultures) {
        const auto index = read<std::int32_t>(type, 8);
        if (!read<bool (*)(const void*)>(read<const void*>(type, 0), 0x38)(type) || index >= read<std::int32_t>(manager, 0x84)) continue;
        const auto* culture = lookup_culture(read<const std::uint32_t*>(manager, 0x78) + index);
        if (read<std::uint32_t>(culture, 8) == kNobody) continue;
        const auto* community = look(state, read<std::uint32_t>(culture, 8), native_find);
        if (read<std::uint32_t>(community, 8) != kNobody) s.found.push_back(static_cast<char*>(const_cast<void*>(community)));
    }
}

void refresh(const void* task, const void* context) {
    const auto* const* states = read<const void* const*>(task, 0x10);
    const auto count = static_cast<std::size_t>(read<const void* const*>(task, 0x18) - states);
    const auto* const manager = culture_manager(read<const void*>(context, 8));
    const auto today = read<std::int64_t>(game_state(), 8);
    if (seen.size() < count) seen.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto* const state = states[i];
        auto& s = seen[i];
        const auto* cultures = read<const void* const*>(state, 0x1440);
        const auto* ids = read<const std::uint32_t*>(state, 0xc30);
        const auto culture_count = read<std::int32_t>(state, 0x144c), id_count = read<std::int32_t>(state, 0xc3c);
        const bool same = s.state == state && s.cultures.size() == static_cast<std::size_t>(culture_count) && s.communities.size() == static_cast<std::size_t>(id_count) &&
                          std::equal(s.cultures.begin(), s.cultures.end(), cultures) && std::equal(s.communities.begin(), s.communities.end(), ids);
        if (!same) learn(s, state, cultures, culture_count, ids, id_count, manager);
        for (auto* community : s.found) std::memcpy(community + 0x18, &today, sizeof today);
        if (!counting()) continue;
        (same ? states_known : states_learnt).fetch_add(1, std::memory_order_relaxed);
        if (!same || !shadow) continue;
        Seen now;
        learn(now, state, cultures, culture_count, ids, id_count, manager);
        checked.fetch_add(1, std::memory_order_relaxed);
        if (now.found != s.found && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("communities MISMATCH: %zu seen, now %zu", s.found.size(), now.found.size());
    }
}

void on_refresh(const void* task, const void* context) {
    if (multiplayer()) return native_refresh(task, context);
    if (Split::on()) return split_refresh.run(1, [&] { native_refresh(task, context); }, [&] { refresh(task, context); });
    refresh(task, context);
}

void* on_create(void* state) {  // another game may use the same numbers for other communities
    cultures->clear();
    seen.clear();
    return native_create(state);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    cultures = new Cultures;
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZN6CState21FindCulturalCommunityE7TPdxRefI8CCultureE", find_target);
    want("__ZNK6CState21FindCulturalCommunityE7TPdxRefI8CCultureE", find_const_target);
    want("__ZNK7TPdxRefI18CCulturalCommunityE6AccessEv", access);
    want("__ZNSt3__110__function6__funcIZN19CSimplifiedTickTaskIN12_GLOBAL__N_137CTickTask_PurgeOldCulturalCommunitiesEvL26ESimplifiedTickTaskLocking0EE7PrepareER31CJominiTickTaskExecutionContextEUlS8_E_NS_9allocatorIS9_EEFvS8_EEclES8_", purge_target);
    want("__ZNSt3__110__function6__funcIZN19CSimplifiedTickTaskIN12_GLOBAL__N_136CTickTask_RefreshCulturalCommunitiesEvL26ESimplifiedTickTaskLocking0EE7PrepareER31CJominiTickTaskExecutionContextEUlS8_E_NS_9allocatorIS9_EEFvS8_EEclES8_", refresh_target);
    want("__ZNK7TPdxRefI8CCultureE6LookupEv", lookup_culture);
    want("__ZNK10CGameState17GetCultureManagerEv", culture_manager);
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZN10CGameStateC2Ev", create_target);
    hooks.push_back({&find_target, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native_find)});
    hooks.push_back({&find_const_target, reinterpret_cast<void*>(on_find_const), reinterpret_cast<void**>(&native_find_const)});
    hooks.push_back({&purge_target, reinterpret_cast<void*>(on_purge), reinterpret_cast<void**>(&native_purge)});
    hooks.push_back({&refresh_target, reinterpret_cast<void*>(on_refresh), reinterpret_cast<void**>(&native_refresh)});
    hooks.push_back({&create_target, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
}

void report() {
    log("communities searches=%llu passed over=%llu looked up=%llu checked=%llu mismatched=%llu, old ones asked=%llu given to the game=%llu, states as before=%llu changed=%llu", calls.load(), steps.load(), unknown.load(), checked.load(), mismatched.load(), communities_seen.load(), given.load(), states_known.load(), states_learnt.load());
    split.report("communities");
    split_purge.report("communities purge");
    split_refresh.report("communities refresh");
}

} // namespace v3mac::communities
