#include "features.hpp"
#include "fixed.hpp"
#include "goods_pool.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <optional>
#include <vector>

// Countries place their private investments one order at a time, and after every order the game works
// out everything about their construction again: how efficiently each state builds, what a point of
// construction costs, and whether every order in the queues is still valid.
//
// The first two follow from modifiers, prices and existing buildings, which stay as they are until all
// countries have placed their orders, unless an order adds the first building of its type to a state.
// Whether an order is valid also depends on what else is queued in its state region, and on nothing
// that is queued elsewhere.
namespace v3mac::order_memo {
namespace {

using Task = void (*)(void* self, std::uint64_t range);
using Efficiency = void (*)(void* country, const void* state);
using Privatize = std::uint64_t (*)(void* building, void* country, const void* identity);
using Create = void* (*)(void* manager, void* state, const void* type);
using Cost = std::int64_t (*)(const void* country, std::int64_t points, std::int64_t used);
using Validate = std::uint32_t (*)(const void* order, int valid_levels, int limit, void* errors);
using Append = void* (*)(void* orders, const void* owner, void* state, const void* type, int strategy);
struct Prediction { goods_pool::Pool used, made, in_use; };  // SPredictedConstructionGoods
using Predict = void (*)(const void* country, Prediction& result, std::int64_t share);
void *task_at, *efficiency_at, *privatize_at, *create_at, *cost_at, *validate_at, *append_at, *predict_at;
Task native_task;
Efficiency native_efficiency;
Privatize native_privatize;
Create native_create;
Cost native_cost;
Validate native_validate;
Append native_append;
Predict native_predict;
goods_pool::Pool& (*assign)(goods_pool::Pool& to, const goods_pool::Pool& from);
goods_pool::Pool (*times)(const goods_pool::Pool& pool, std::int64_t by);
const void* (*lookup_state)(const void* ref);

struct Seen { std::uint64_t round; const void *country, *state; };
struct Price { std::uint64_t round; const void* country; std::int64_t cost; std::vector<goods_pool::Priced> goods; bool complete; };
struct Goods { std::uint64_t round = 0; const void* country = nullptr; std::optional<Prediction> all; };
struct Verdict {
    std::uint64_t term = 0, change = 0;
    std::uint32_t state = 0;
    const void* type = nullptr;
    std::uint64_t owner = 0;        // a building or country, or the type of a building yet to be built
    std::uint32_t owner_state = 0;  // and the state for it
    std::int32_t owner_kind = 0, valid_levels = 0, limit = 0;
    bool valid = false, begun = false, progressing = false;
    bool operator==(const Verdict&) const = default;
};
constexpr std::size_t kSeen = 4096, kPrices = 64, kVerdicts = 32768;  // direct mapped; a collision only calculates again
struct Memo {
    std::uint64_t round = 0;  // of modifiers and prices
    std::uint64_t term = 0;   // of answers about orders, which a sale changes only in the same region
    std::uint64_t efficiencies = 0;  // calculated so far
    std::uint32_t task = 0;
    Seen seen[kSeen];
    Price* prices = new Price[kPrices]{};
    Goods* goods = new Goods[kPrices];  // never freed: its memory belongs to the game
    Verdict asked[kVerdicts];
    std::uint32_t answers[kVerdicts];
    std::uint64_t changes = 0, changed[kRegions];  // when something was last queued in a state region
};
Memo memo;
thread_local bool open = false;  // only on the thread that runs the task
std::atomic<bool> running;       // the same for all threads

std::uint64_t shadow = 0, turn = 0;
std::atomic<std::uint64_t> created, privatized, tasks, efficiency_hits, efficiency_misses, cost_hits, cost_misses, shares, goods_hits, goods_misses, verdict_hits, verdict_misses, refused, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& counter) { if (counting()) counter.fetch_add(1, std::memory_order_relaxed); }

std::size_t mix(const void* a, const void* b) {
    return (reinterpret_cast<std::uintptr_t>(a) * 0x9e3779b97f4a7c15u ^ reinterpret_cast<std::uintptr_t>(b) * 0xc2b2ae3d27d4eb4fu) >> 40;
}

// What the country remembers of the state's efficiency: a base and one value for each building group.
std::uint64_t remembered(const void* country, const void* state) {
    const auto id = read<std::uint32_t>(state, 8);
    const auto* slot = read<const std::uint8_t*>(country, 0x1e0);
    const auto* end = slot + (read<std::int32_t>(country, 0x1ec) + 1 + read<std::uint8_t>(country, 0x1f0)) * std::ptrdiff_t{0x38};
    for (; slot != end; slot += 0x38) {
        if (!slot[4] || read<std::uint32_t>(slot, 8) != id) continue;
        std::uint64_t sum = read<std::uint64_t>(slot, 0x30);
        const auto* group = read<const std::uint8_t*>(slot, 0x10);
        for (int i = read<std::int32_t>(slot, 0x1c) + 1 + slot[0x20]; i > 0; --i, group += 0x18)
            if (group[4]) sum += read<std::uint64_t>(group, 8) * 0x9e3779b97f4a7c15u ^ read<std::uint64_t>(group, 0x10) * 0xc2b2ae3d27d4eb4fu;
        return sum;
    }
    return 0;
}

bool sampled() { return shadow && counting() && !(++turn % shadow); }

void on_efficiency(void* country, const void* state) {
    if (!open) return native_efficiency(country, state);
    auto& seen = memo.seen[mix(country, state) % kSeen];
    if (seen.round != memo.round || seen.country != country || seen.state != state) {
        add(efficiency_misses);
        ++memo.efficiencies;
        native_efficiency(country, state);
        seen = {memo.round, country, state};
        return;
    }
    add(efficiency_hits);
    if (Split::on()) return split.run(1, [&] { native_efficiency(country, state); }, [] {});  // the same again
    if (!sampled()) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    const auto kept = remembered(country, state);
    native_efficiency(country, state);
    if (const auto fresh = remembered(country, state); (fresh != kept || !fresh) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("order_memo MISMATCH efficiency country=%u state=%u", read<std::uint32_t>(country, 0x18), read<std::uint32_t>(state, 8));
}

void compare(const char* what, std::int64_t expected, std::int64_t kept) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (expected != kept && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("order_memo MISMATCH %s native=%lld ours=%lld", what, expected, kept);
}

// The goods of all construction sectors at local prices, times the share in use, divided by the points.
// The share is limited to one. For less, every amount is rounded after taking the share, so the amounts
// and prices are kept as well.
std::int64_t on_cost(const void* country, std::int64_t points, std::int64_t used) {
    if (!open || used < 1 || points < 1) return native_cost(country, points, used);
    auto& known = memo.prices[mix(country, nullptr) % kPrices];
    const bool fresh = known.round != memo.round || known.country != country;
    if (fresh) {
        known.goods.clear();
        goods_pool::note_prices(&known.goods);
        known.cost = native_cost(country, fixed::kOne, fixed::kOne);
        goods_pool::note_prices(nullptr);
        std::int64_t sum = 0;
        for (const auto& good : known.goods) sum = fixed::wrap_add(sum, fixed::mul(good.amount, good.price));
        known.complete = sum == known.cost;
        known.round = memo.round;
        known.country = country;
    }
    add(fresh ? cost_misses : cost_hits);
    std::int64_t cost;
    if (points >= used) {
        cost = fixed::div(known.cost, used);
    } else {
        if (!known.complete) return native_cost(country, points, used);
        add(shares);
        const auto share = fixed::div(points, used);
        std::int64_t sum = 0;
        for (const auto& good : known.goods) sum = fixed::wrap_add(sum, fixed::mul(fixed::mul(good.amount, share), good.price));
        cost = fixed::div(sum, points);
    }
    if (sampled()) compare("cost", native_cost(country, points, used), cost);
    return cost;
}

bool unused(const goods_pool::Pool& pool) { return !pool.bits[0] && !pool.bits[1] && !pool.prestige_count; }

// The goods that all construction sectors use and make at full capacity, and the first times the share in use.
void on_predict(const void* country, Prediction& result, std::int64_t share) {
    if (!open || !unused(result.used) || !unused(result.made)) return native_predict(country, result, share);
    auto& known = memo.goods[mix(country, nullptr) % kPrices];
    if (known.round != memo.round || known.country != country) {
        add(goods_misses);
        native_predict(country, result, share);
        using goods_pool::Pool;
        if (!known.all) known.all.emplace(Pool::empty_like(result.used), Pool::empty_like(result.used), Pool::empty_like(result.used));
        assign(known.all->used, result.used);
        assign(known.all->made, result.made);
        known.round = memo.round;
        known.country = country;
        return;
    }
    add(goods_hits);
    const auto ours = [&](Prediction& to) {
        assign(to.used, known.all->used);
        assign(to.made, known.all->made);
        if (share > 0) assign(to.in_use, times(to.used, share));
    };
    if (!sampled()) return ours(result);
    using goods_pool::Pool;
    Prediction expected{Pool::empty_like(result.used), Pool::empty_like(result.used), Pool::empty_like(result.used)};
    native_predict(country, expected, share);
    ours(result);
    checked.fetch_add(1, std::memory_order_relaxed);
    const bool equal = same(expected.used, result.used) && same(expected.made, result.made) && (share < 1 || same(expected.in_use, result.in_use));
    if (!equal && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("order_memo MISMATCH goods country=%u", read<std::uint32_t>(country, 0x18));
}

std::uint64_t& change_in(const void* state) { return memo.changed[order_memo::region_of(state)]; }

std::uint32_t on_validate(const void* order, int valid_levels, int limit, void* errors) {
    if (!open || errors) return native_validate(order, valid_levels, limit, errors);
    auto& change = change_in(lookup_state(order));
    Verdict ask;
    ask.term = memo.term;
    ask.change = change;
    ask.state = read<std::uint32_t>(order, 0);
    ask.type = read<const void*>(order, 8);
    ask.owner_kind = read<std::int32_t>(order, 0x20);
    ask.owner = ask.owner_kind == 3 ? read<std::uint64_t>(order, 0x10) : read<std::uint32_t>(order, 0x10);
    ask.owner_state = ask.owner_kind == 3 ? read<std::uint32_t>(order, 0x18) : 0;
    ask.valid_levels = valid_levels;
    ask.limit = limit;
    ask.valid = read<std::uint8_t>(order, 0x40) == 1;
    ask.begun = read<std::int64_t>(order, 0x28) > 0;
    ask.progressing = read<std::int64_t>(order, 0x38) > 0;
    const auto slot = (mix(ask.type, reinterpret_cast<const void*>(std::uintptr_t{ask.state} << 20 ^ ask.owner)) ^ static_cast<unsigned>(valid_levels) * 31u) % kVerdicts;
    if (memo.asked[slot] == ask) {
        add(verdict_hits);
        if (sampled()) compare("verdict", native_validate(order, valid_levels, limit, errors), memo.answers[slot]);
        return memo.answers[slot];
    }
    add(verdict_misses);
    const auto answer = native_validate(order, valid_levels, limit, errors);
    if (ask.valid && (answer & 1)) {
        memo.asked[slot] = ask;
        memo.answers[slot] = answer;
    } else {  // the order is about to be dropped, or counts again: look at its neighbours again
        add(refused);
        change = ++memo.changes;
    }
    return answer;
}

void* on_append(void* orders, const void* owner, void* state, const void* type, int strategy) {
    if (open) change_in(state) = ++memo.changes;
    return native_append(orders, owner, state, type, strategy);
}

std::uint64_t on_privatize(void* building, void* country, const void* identity) {
    const auto done = native_privatize(building, country, identity);
    if (open) {  // a building changed hands
        ++memo.round, add(privatized);
        change_in(lookup_state(static_cast<const std::uint8_t*>(building) + 0xe4)) = ++memo.changes;
    }
    return done;
}

void* on_create(void* manager, void* state, const void* type) {
    void* building = native_create(manager, state, type);
    if (open) ++memo.round, ++memo.term, add(created);  // its modifiers count for the state at once
    return building;
}

void on_task(void* self, std::uint64_t range) {
    if (open) return native_task(self, range);
    add(tasks);
    ++memo.round, ++memo.term, ++memo.task;
    open = true;
    running.store(true, std::memory_order_release);
    native_task(self, range);
    running.store(false, std::memory_order_release);
    open = false;
}

} // namespace

std::uint64_t round() { return running.load(std::memory_order_acquire) ? memo.term : 0; }
std::uint64_t values() { return running.load(std::memory_order_acquire) ? memo.round : 0; }
std::size_t region_of(const void* state) { return mix(read<const void*>(state, 0xea0), nullptr) % kRegions; }
std::uint64_t changes_in(std::size_t region) { return memo.changed[region]; }
std::uint64_t change_near(const void* state) { return change_in(state); }
bool here() { return open; }
std::uint32_t task() { return memo.task; }
std::uint64_t efficiencies() { return memo.round + memo.efficiencies; }

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNSt3__110__function6__funcIZN19CSimplifiedTickTaskIN12_GLOBAL__N_136CTickTask_HandleAutonomousInvestmentEPK30SPotentialBuildingConstructionL26ESimplifiedTickTaskLocking1EE18RangeExecuteHelperI8CPdxSpanIKP8CCountryEEEvRS4_T_iR31CJominiTickTaskExecutionContextRK9CPdxRangeI20CPdxCountingIteratorSL_NS_26random_access_iterator_tagEEbEUlSJ_E_NS_9allocatorISQ_EEFvSJ_EEclESJ_", &task_at});
    symbols.push_back({"__ZN8CCountry41CacheConstructionEfficiencyFactorForStateERK6CState", &efficiency_at});
    symbols.push_back({"__ZN9CBuilding18PrivatizeBestLevelER8CCountry26CBuildingOwnershipIdentity", &privatize_at});
    hooks.push_back({&task_at, reinterpret_cast<void*>(on_task), reinterpret_cast<void**>(&native_task)});
    hooks.push_back({&efficiency_at, reinterpret_cast<void*>(on_efficiency), reinterpret_cast<void**>(&native_efficiency)});
    symbols.push_back({"__ZN16CBuildingManager21CreateBuildingInStateER6CStatePK13CBuildingType", &create_at});
    symbols.push_back({"__ZNK7TPdxRefI6CStateE6LookupEv", reinterpret_cast<void**>(&lookup_state)});
    symbols.push_back({"__ZNK8CCountry28CalcCostPerConstructionPointE11CFixedPointS0_", &cost_at});
    symbols.push_back({"__ZN12_GLOBAL__N_115ValidateElementERKN18CConstructionQueue8SElementEiiP11CErrorTable", &validate_at});
    symbols.push_back({"__ZN18NConstructionQueue6AppendER9CPdxArrayIN18CConstructionQueue8SElementEiERK26CBuildingOwnershipIdentityR6CStateRK13CBuildingType18EInsertionStrategy", &append_at});
    symbols.push_back({"__ZN22CPredictedConstruction27PredictConstructionGoodsUseERK8CCountryR27SPredictedConstructionGoods11CFixedPoint", &predict_at});
    symbols.push_back({"__ZN10CGoodsPoolaSERKS_", reinterpret_cast<void**>(&assign)});
    symbols.push_back({"__ZNK10CGoodsPoolmlE11CFixedPoint", reinterpret_cast<void**>(&times)});
    hooks.push_back({&predict_at, reinterpret_cast<void*>(on_predict), reinterpret_cast<void**>(&native_predict)});
    hooks.push_back({&create_at, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
    hooks.push_back({&cost_at, reinterpret_cast<void*>(on_cost), reinterpret_cast<void**>(&native_cost)});
    hooks.push_back({&validate_at, reinterpret_cast<void*>(on_validate), reinterpret_cast<void**>(&native_validate)});
    hooks.push_back({&append_at, reinterpret_cast<void*>(on_append), reinterpret_cast<void**>(&native_append)});
    hooks.push_back({&privatize_at, reinterpret_cast<void*>(on_privatize), reinterpret_cast<void**>(&native_privatize)});
}

void report() {
    log("order_memo tasks=%llu created=%llu privatized=%llu, efficiency known=%llu calculated=%llu, cost known=%llu calculated=%llu, of a share=%llu, goods known=%llu calculated=%llu, orders known=%llu checked again=%llu invalid=%llu, checked=%llu mismatched=%llu",
        tasks.load(), created.load(), privatized.load(), efficiency_hits.load(), efficiency_misses.load(), cost_hits.load(), cost_misses.load(), shares.load(), goods_hits.load(), goods_misses.load(), verdict_hits.load(),
        verdict_misses.load(), refused.load(), checked.load(), mismatched.load());
    split.report("order_memo");
}

} // namespace v3mac::order_memo
