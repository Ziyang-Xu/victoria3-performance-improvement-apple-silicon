#include "features.hpp"
#include "objects.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

// Who supports a political movement: the game goes through all of its pops twice, once for everybody
// and once for the people of its culture or religion, and looks up a dozen numbers for each. They lie
// all over memory, and nearly all of the time goes into waiting for them. Here both sums are made in
// one pass, and the numbers of a batch of pops are fetched before they are used.
namespace v3mac::movement_support {
namespace {

struct Support {  // SPoliticalMovementPopSupportData
    const void* vtable;
    std::int64_t people, radicals, loyalists, in_all, soldiers, soldiers_strength, strength, in_country[2];
};
static_assert(sizeof(Support) == 0x50);
using Calculate = Support (*)(const void* movement, int which);
void* target;
Calculate native;

const std::uint8_t* (*state_of)(const std::uint32_t* ref);
const std::uint8_t* (*building_of)(const std::uint32_t* ref);
bool (*is_conscription_center)(const void* building_type);
std::int64_t (*strength_of)(const void* pop, std::int64_t supporters);
const void* (*game_state)();
const void* (*culture_manager)(const void* state);
const std::uint8_t* (*culture_of)(const void* manager, const void* culture_type);
const std::uint8_t* const* (*buy_packages)(void* resource);

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, pops_seen, declined, checked, mismatched;
Split split;

struct Sums {
    std::int64_t people = 0, radicals = 0, loyalists = 0, strength = 0, soldiers = 0, soldiers_strength = 0;
    void operator+=(const Sums& pop) {
        people += pop.people, radicals += pop.radicals, loyalists += pop.loyalists, strength += pop.strength;
        soldiers += pop.soldiers, soldiers_strength += pop.soldiers_strength;
    }
};

bool is(const void* object, std::size_t virtual_function) {
    return read<bool (*const*)(const void*)>(object, 0)[virtual_function / 8](object);
}

struct Movement {
    const std::uint8_t* self;
    std::uint32_t id() const { return read<std::uint32_t>(self, 8); }
    const std::uint32_t* pops() const { return read<const std::uint32_t*>(self, 0x158); }
    std::int32_t count() const { return read<std::int32_t>(self, 0x164); }
    bool with_slaves() const { return read<std::uint8_t>(read<const void*>(self, 0x170), 0x908); }
    const void* culture_type() const { return read<const void*>(self, 0x178); }
    const void* religion() const { return read<const void*>(self, 0x180); }
    // The same movement without any pops: what the game makes of it are the numbers of the country.
    Support without_pops(int which) const {
        alignas(16) std::uint8_t copy[0x188];
        std::memcpy(copy, self, sizeof copy);
        std::memset(copy + 0x158, 0, 16);
        return native(copy, which);
    }
};

// How many people of a pop support each movement: CPdxRobinHoodTable<TPdxRef, int64>.
struct Table {
    const std::uint8_t* slots;
    std::uint32_t unused, mask;
    std::uint8_t longest;
    static std::uint32_t hash(std::uint32_t id) {
        std::uint32_t value = 0x811c9dc5;
        for (int shift = 0; shift < 32; shift += 8) value = (value ^ (id >> shift & 0xff)) * 0x1000193;
        return value;
    }
    const std::uint8_t* first(std::uint32_t hash) const { return slots + (hash & mask) * std::size_t{24}; }
    std::int64_t find(std::uint32_t hash, std::uint32_t id) const {
        const auto* slot = first(hash);
        for (unsigned distance = 1; slot[4] >= distance && slot[4] != 0xff; ++distance, slot += 24)
            if (read<std::uint32_t>(slot, 8) == id) return read<std::int64_t>(slot, 16);
        return 0;
    }
};

constexpr int kBatch = 32;

// `own` are the people of the culture or religion the movement is about. False if only the game can do it.
bool sum(const Movement& movement, Sums& all, Sums& own) {
    const auto* packages = *buy_packages(at<void*>(0x106c55180));
    if (!packages) return false;
    const auto* strengths = read<const std::int64_t*>(packages, 0xf68);
    const auto levels = read<std::int32_t>(packages, 0xbc);

    const void* type = movement.culture_type();
    const auto* culture = is(type, 0x38) ? culture_of(culture_manager(game_state()), type) : *at<const std::uint8_t* const*>(0x106c5f148);
    const bool any_culture = is(culture, 0x10);
    const auto culture_id = read<std::uint32_t>(culture, 8);
    const void* religion = movement.religion();
    const bool any_religion = is(religion, 0x38);
    const bool with_slaves = movement.with_slaves();
    const auto id = movement.id();
    const auto hash = Table::hash(id);

    struct { std::uint32_t reference; std::int64_t ratio; } states[64];
    for (auto& state : states) state = {0xffffffff, 0};
    const auto ratio_of = [&](std::uint32_t reference) {
        auto& state = states[reference & 63];
        if (state.reference != reference || reference == 0xffffffff) state = {reference, read<std::int64_t>(state_of(&reference), 0xc88)};
        return state.ratio;
    };

    const Objects every_pop(Objects::kPops);
    const auto columns = pops::Columns::current();
    const auto* ids = movement.pops();
    for (int first = 0, count = movement.count(); first < count; first += kBatch) {
        const std::uint32_t* batch = ids + first;
        const int n = std::min(kBatch, count - first);
        const std::uint8_t* pop[kBatch];
        const Table* tables[kBatch];
        for (int i = 0; i < n; ++i) every_pop.fetch(batch[i]);
        for (int i = 0; i < n; ++i) {
            pop[i] = every_pop.get(batch[i]);
            if (!pop[i]) continue;
            if (!columns.has(batch[i])) return false;
            __builtin_prefetch(pop[i]);
            __builtin_prefetch(pop[i] + 0x50);
            tables[i] = reinterpret_cast<const Table*>(columns.cell(0x90, 32, batch[i]));
            __builtin_prefetch(tables[i]);
            __builtin_prefetch(columns.cell(0xd8, 16, batch[i]));
        }
        for (int i = 0; i < n; ++i)
            if (pop[i]) __builtin_prefetch(tables[i]->first(hash));
        for (int i = 0; i < n; ++i) {
            if (!pop[i] || !pops::valid(pop[i])) continue;
            const auto flags = read<std::uint8_t>(read<const void*>(pop[i], 0x10), 0x30);
            const bool slave = flags & 2;
            if (slave && !with_slaves) continue;
            Sums one;
            one.people = tables[i]->find(hash, id);
            if (!one.people) continue;
            const auto size = columns.size(batch[i]);
            const auto people = fixed::wrap_add(size.workers, size.dependents);
            if (people < 0) return false;
            const auto scaled = fixed::wrap_mul(one.people, fixed::kOne);
            const auto part = [&](std::int64_t of) { return of > 0 && people ? fixed::rounded(fixed::mul(fixed::div(of, people), scaled)) : 0; };
            const auto loyalty = read<std::int64_t>(pop[i], 0x38);  // negative: radicals
            one.radicals = part(-loyalty);
            one.loyalists = part(loyalty);
            auto participants = size.workers;
            if (!slave) {
                const auto voting = fixed::rounded(fixed::mul(fixed::wrap_mul(size.dependents, fixed::kOne), ratio_of(read<std::uint32_t>(pop[i], 0x40))));
                participants += std::max<std::int64_t>(std::min(voting, size.dependents), 0);
            }
            const auto wealth = read<std::int32_t>(pop[i], 0x50);
            const auto weight = wealth >= 1 && wealth <= levels ? strengths[wealth - 1] : 0;
            const auto share = participants >= 1 ? fixed::div(one.people, participants) : 0;
            one.strength = fixed::rounded(fixed::mul(fixed::wrap_mul(people, share), weight));
            if (flags & 0x80) {
                const auto* building = building_of(reinterpret_cast<const std::uint32_t*>(pop[i] + 0x44));
                if (is(building + 8, 0x10) && !is_conscription_center(read<const void*>(building, 0xf0))) {
                    one.soldiers = one.people;
                    one.soldiers_strength = strength_of(pop[i], one.people);
                }
            }
            all += one;
            if ((any_culture && read<std::uint32_t>(pop[i], 0x48) == culture_id) || (any_religion && read<const void*>(pop[i], 0x18) == religion)) own += one;
        }
    }
    return true;
}

struct Pending {  // the second half is always asked for right after the first
    const void* movement = nullptr;
    Sums own;
    Support native_own;
};
thread_local Pending pending;

Support ours(const Movement& movement, int which) {
    const bool ready = which == 1 && pending.movement == movement.self;
    pending.movement = nullptr;
    if (movement.count() < 1 || which < 0 || which > 1) return native(movement.self, which);
    Sums all, own;
    if (ready) own = pending.own;
    else if (!sum(movement, all, own)) {
        if (counting()) declined.fetch_add(1, std::memory_order_relaxed);
        return native(movement.self, which);
    }
    if (which == 0) pending.own = own, pending.movement = movement.self;
    const auto& sums = which == 0 ? all : own;
    auto result = movement.without_pops(which);
    result.people = sums.people, result.radicals = sums.radicals, result.loyalists = sums.loyalists;
    result.strength = sums.strength, result.soldiers = sums.soldiers, result.soldiers_strength = sums.soldiers_strength;
    return result;
}

Support on_calculate(const void* self, int which) {
    const Movement movement{static_cast<const std::uint8_t*>(self)};
    if (!counting()) [[likely]] return ours(movement, which);
    calls.fetch_add(1, std::memory_order_relaxed);
    pops_seen.fetch_add(static_cast<std::uint64_t>(movement.count()), std::memory_order_relaxed);
    if (Split::on()) {
        if (which != 0) return pending.native_own;
        Support result;
        split.run(static_cast<std::uint64_t>(movement.count()), [&] { result = native(self, 0), pending.native_own = native(self, 1); },
                  [&] { result = ours(movement, 0), pending.native_own = ours(movement, 1); });
        return result;
    }
    const auto result = ours(movement, which);
    if (shadow) {
        const auto expected = native(self, which);
        checked.fetch_add(1, std::memory_order_relaxed);
        if (std::memcmp(&expected, &result, sizeof result) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("movement_support MISMATCH movement=%u which=%d pops=%d people=%lld/%lld radicals=%lld/%lld loyalists=%lld/%lld strength=%lld/%lld soldiers=%lld/%lld "
                "%lld/%lld", movement.id(), which, movement.count(), expected.people, result.people, expected.radicals, result.radicals, expected.loyalists,
                result.loyalists, expected.strength, result.strength, expected.soldiers, result.soldiers, expected.soldiers_strength, result.soldiers_strength);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI6CStateE6LookupEv", state_of);
    want("__ZNK7TPdxRefI9CBuildingE6LookupEv", building_of);
    want("__ZNK13CBuildingType20IsConscriptionCenterEv", is_conscription_center);
    want("__ZNK4CPop20GetPoliticalStrengthEx", strength_of);
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZNK10CGameState17GetCultureManagerEv", culture_manager);
    want("__ZNK15CCultureManager10GetCultureEPK12CCultureType", culture_of);
    want("__ZN16NPdxTransactions20CTransactionResourceINSt3__110unique_ptrI19CBuyPackageDatabaseNS1_14default_deleteIS3_EEEEE18AccessOrSetEmplaceIJEEERS6_DpOT_",
         buy_packages);
    symbols.push_back({"__ZNK18CPoliticalMovement18CalcPopSupportDataE19EPopSupportDataCalc", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_calculate), reinterpret_cast<void**>(&native)});
}

void report() {
    log("movement_support calls=%llu pops=%llu declined=%llu checked=%llu mismatched=%llu", calls.load(), pops_seen.load(), declined.load(), checked.load(),
        mismatched.load());
    split.report("movement_support");
}

} // namespace v3mac::movement_support
