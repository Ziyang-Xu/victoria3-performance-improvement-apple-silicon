#include "communities.hpp"
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <cstdlib>
#include <vector>

// A state keeps a list of the communities its cultures have formed. To find the one of a culture, the
// game looks up community after community, and it does so for every culture of every state in every tick
// and again for the acceptance of people. Here a small table tells the culture of each community, and
// only the one found is looked up. The task that removes old communities asks for each of them whether
// the state is a homeland before it asks whether the community has its turn today, which is so for one
// in 28; here the game is only given those.
namespace v3mac::communities {
namespace {

using Find = const void* (*)(const void* state, std::uint32_t culture);
using Purge = void (*)(const void* task, const void* context);
using Create = void* (*)(void* state);
Find find_target, find_const_target, native_find, native_find_const;
Purge purge_target, native_purge;
Create create_target, native_create;
const void* (*access)(const std::uint32_t* id);

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, steps, unknown, checked, mismatched, communities_seen, given;
Split split, split_purge;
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

void* on_create(void* state) {  // another game may use the same numbers for other communities
    cultures->clear();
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
    want("__ZN10CGameStateC2Ev", create_target);
    hooks.push_back({&find_target, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native_find)});
    hooks.push_back({&find_const_target, reinterpret_cast<void*>(on_find_const), reinterpret_cast<void**>(&native_find_const)});
    hooks.push_back({&purge_target, reinterpret_cast<void*>(on_purge), reinterpret_cast<void**>(&native_purge)});
    hooks.push_back({&create_target, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
}

void report() {
    log("communities searches=%llu passed over=%llu looked up=%llu checked=%llu mismatched=%llu, old ones asked=%llu given to the game=%llu", calls.load(), steps.load(), unknown.load(), checked.load(), mismatched.load(), communities_seen.load(), given.load());
    split.report("communities");
    split_purge.report("communities purge");
}

} // namespace v3mac::communities
