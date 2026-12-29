#include "features.hpp"
#include "movement_predict.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

namespace v3mac::movement_predict {
namespace {

using Predict = I (*)(const void* const* identity, const void* country, int calc);
using Weight = I (*)(const void* type, const void* pop, const void* identity, std::uint32_t status, const void* modifier,
                     const void* characters, void* description);
using Find = const void* (*)(const void* object, const void* key);
using Lookup = const void* (*)(const std::uint32_t* id);
using Get = const void* (*)(const void*);
using Count = I (*)(const void*);
using Test = bool (*)(const void*);
Predict target, native;
Weight support_weight;
Find find_movement;
Lookup culture_by_id, building_by_id, movement_by_id;
const void* (*game_state)();
Get pop_manager;
Count participants;
Test is_conscription_center;

std::uint64_t shadow = 0;  // compare every Nth call with the native result; 0 = never
std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, unusual, candidates, own, others, reached, checked, mismatched;
Split split;

bool call_virtual(const void* object, std::size_t slot) {  // CPdxDatabaseObject / CPersistent validity
    return read<bool (*)(const void*)>(read<const void*>(object, 0), slot)(object);
}
bool exists(const void* object) { return call_virtual(object, 0x10); }
bool given(const void* type) { return call_virtual(type, 0x38); }

struct Movement {  // an existing one, or the empty one returned for an identity without a movement
    const void* self;
    std::uint32_t status() const { return read<std::uint32_t>(self, 0x188); }
    std::uint32_t id() const { return read<std::uint32_t>(self, 8); }
    I weight(const void* pop, const void* const* identity, std::uint32_t status) const {
        return support_weight(identity[0], pop, identity, status, address(0x2e0), address(0x140), nullptr);
    }
    const void* address(std::size_t offset) const { return static_cast<const char*>(self) + offset; }
};

// Empty when the pop list is not in the expected state; the game then handles or reports it.
struct Pops { const void* const* first; std::size_t count; };
std::optional<Pops> pops_of(const void* country) {
    const void* manager = pop_manager(game_state());
    const auto id = read<std::uint32_t>(country, 0x18);
    if ((id & 0xffffff) >= read<std::uint32_t>(manager, 0x114)) return {};
    const char* slot = read<const char*>(manager, 0x108) + 8 * std::size_t{id & 0xffffff};
    if (read<std::uint32_t>(slot, 0) != id) return {};
    const char* list = read<const char*>(manager, 0x120) + 32 * std::ptrdiff_t{read<std::int32_t>(slot, 4)};
    if (!(read<std::uint8_t>(list, 0x18) & 1) || read<std::int32_t>(list, 0xc) < 0) return {};
    return Pops{read<const void* const*>(list, 0), read<std::uint32_t>(list, 0xc)};
}

// The same reads as in the native loop, without the scripts.
bool measure(const void* pop, Measures& m) {
    const void* type = read<const void*>(pop, 0x10);
    const auto flags = read<std::uint64_t>(type, 0x30);
    bool counts = false;  // for political strength
    if (flags & 0x80) {
        const auto id = read<std::uint32_t>(pop, 0x44);
        const void* building = building_by_id(&id);
        counts = exists(static_cast<const char*>(building) + 8) && !is_conscription_center(read<const void*>(building, 0xf0));
    }
    m = {participants(pop), 0, 0};
    if (flags & 2) return true;
    if (!exists(pop)) return false;
    const auto id = read<std::uint32_t>(pop, 8);
    const void* store = *at<const void* const*>(0x106c66d90);
    const std::size_t page = id >> 10 & 0x3fff, index = id & 0x3ff;
    const char* wealth = read<const char* const*>(store, 0xd8)[page] + 16 * index;
    m.wealth = fixed::wrap_mul(fixed::wrap_add(read<I>(wealth, 0), read<I>(wealth, 8)), read<std::int32_t>(pop, 0x50));
    if (counts) m.strength = read<const I* const*>(store, 0xf0)[page][index];
    return true;
}

I threshold_of(const void* const* identity) { return read<I>(read<const void*>(identity[0], 0x40), 0x38); }

std::optional<bool> decide(const void* const* identity, const void* country, int calc) {
    const auto pops = pops_of(country);
    if (!pops) return {};
    const Movement present{find_movement(country, identity)};
    const std::uint32_t status = exists(present.self) ? present.status() : 0;
    const void *culture = identity[1], *religion = identity[2];
    const bool by_culture = given(culture), by_religion = given(religion);

    static std::vector<Row> rows;  // the task runs on the simulation thread only
    static std::vector<Movement> rivals;
    rows.clear();
    rivals.clear();
    Problem p{{}, {*at<const I*>(0x106dd4b60), *at<const I*>(0x106dd4b90), *at<const I*>(0x106dd4b78)},
              *at<const I*>(0x106dd4aa0), threshold_of(identity)};
    for (std::size_t i = 0; i < pops->count; ++i) {
        const void* pop = pops->first[i];
        if (calc) {
            const auto id = read<std::uint32_t>(pop, 0x48);
            if (!(by_culture && read<const void*>(culture_by_id(&id), 0x38) == culture) &&
                !(by_religion && read<const void*>(pop, 0x18) == religion)) continue;
        }
        Row row{const_cast<void*>(pop), {}, 0, 0, {}};
        if (!measure(pop, row.m)) return {};
        p.total.add(row.m);
        if (row.m.people > 0) rows.push_back(row);
    }
    const auto* ids = read<const std::uint32_t*>(country, 0x3f8);
    for (std::int32_t i = 0, count = read<std::int32_t>(country, 0x404); i < count; ++i)
        if (const Movement m{movement_by_id(ids + i)}; m.id() != present.id()) rivals.push_back(m);

    Work work;
    const auto size = rows.size();
    const auto answer = reaches(p, rows, [&](const void* pop) { return present.weight(pop, identity, status); },
        [&](const void* pop) {
            I sum = 0;
            for (const Movement& m : rivals) sum += m.weight(pop, static_cast<const void* const*>(m.address(0x170)), m.status());
            return sum;
        }, work);
    if (counting()) {
        candidates.fetch_add(size, std::memory_order_relaxed);
        own.fetch_add(work.self, std::memory_order_relaxed);
        others.fetch_add(work.others, std::memory_order_relaxed);
        if (answer && *answer) reached.fetch_add(1, std::memory_order_relaxed);
    }
    return answer;
}

I predict(const void* const* identity, const void* country, int calc) {
    // Only the task compares the result with the threshold; the interface shows the number itself.
    if (__builtin_return_address(0) != at(0x100a71d2c) || multiplayer()) return native(identity, country, calc);
    const auto ours = [&]() -> I {
        const auto answer = decide(identity, country, calc);
        if (answer) return *answer ? threshold_of(identity) : threshold_of(identity) - 1;
        if (counting()) unusual.fetch_add(1, std::memory_order_relaxed);
        return native(identity, country, calc);
    };
    if (!counting()) return ours();
    calls.fetch_add(1, std::memory_order_relaxed);
    if (shadow && ++turn % shadow == 0) {
        const I mine = ours(), expected = native(identity, country, calc), threshold = threshold_of(identity);
        checked.fetch_add(1, std::memory_order_relaxed);
        if ((mine >= threshold) != (expected >= threshold) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("movement_predict MISMATCH native=%lld ours=%lld threshold=%lld", expected, mine, threshold);
        return expected;
    }
    if (!Split::on()) return ours();
    I result = 0;
    split.both(1, [&] { result = native(identity, country, calc); }, [&] { static_cast<void>(ours()); });
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    const auto need = [&](const char* name, auto& function) { symbols.push_back({name, reinterpret_cast<void**>(&function)}); };
    need("__ZNK26SPoliticalMovementIdentity22PredictMovementSupportERK8CCountry19EPopSupportDataCalc", target);
    need("__ZNK22CPoliticalMovementType20CalcPopSupportWeightERK4CPopRK26SPoliticalMovementIdentity22EMovementManagedStatus"
         "RK7CPdxPtrIKN15NJominiModifier15CObjectModifierEERK9CPdxArrayI7TPdxRefI10CCharacterEiEP7CString", support_weight);
    need("__ZNK8CCountry20GetPoliticalMovementERK26SPoliticalMovementIdentity", find_movement);
    need("__ZNK7TPdxRefI8CCultureE6LookupEv", culture_by_id);
    need("__ZNK7TPdxRefI9CBuildingE6LookupEv", building_by_id);
    need("__ZNK7TPdxRefI18CPoliticalMovementE6LookupEv", movement_by_id);
    need("__Z24LogicGetCurrentGameStatev", game_state);
    need("__ZNK10CGameState13GetPopManagerEv", pop_manager);
    need("__ZNK4CPop28CalcNumPoliticalParticipantsEv", participants);
    need("__ZNK13CBuildingType20IsConscriptionCenterEv", is_conscription_center);
    hooks.push_back({&target, reinterpret_cast<void*>(predict), reinterpret_cast<void**>(&native)});
}

void report() {
    log("movement_predict calls=%llu unusual=%llu pops=%llu own=%llu others=%llu reached=%llu checked=%llu mismatched=%llu",
        calls.load(), unusual.load(), candidates.load(), own.load(), others.load(), reached.load(), checked.load(), mismatched.load());
    split.report("movement_predict");
}

} // namespace v3mac::movement_predict
