#include "features.hpp"
#include "fixed.hpp"
#include "frozen_memo.hpp"
#include "goods_view.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Every state that may trade tries all goods in both directions and keeps the best. For each of them
// the game walks through all treaties of the country to see whether one forbids it, and to predict the
// revenue it copies eight tables of goods in order to change one number in two of them.
namespace v3mac::state_trades {
namespace {

using Update = void (*)(void* states);
using Prohibits = bool (*)(const void* country, const void* good);
using Revenue = void (*)(void* trade, const void* changes);
using Predict = std::int64_t (*)(const void* state, const void* good, std::uint8_t direction, const void* changes);

Update native_update;
Prohibits native_prohibits;
Revenue native_revenue;
Predict predict;
const void* (*lookup_state)(const void* ref);
void (*allocate)(void* pool);

std::uint64_t shadow = 0;
bool count = false;
thread_local std::uint64_t turn = 0;
Freeze freeze;  // treaties do not change while states choose their trades
FrozenMemo<15> memo;
std::atomic<std::uint64_t> hits, misses, viewed, copied, checked, mismatched;

Split split;  // whole updates in turn
std::atomic<bool> plain;  // this one is left to the game

bool check() { return shadow && !(++turn % shadow); }
void add(std::atomic<std::uint64_t>& counter) { if (count) counter.fetch_add(1, std::memory_order_relaxed); }

void on_update(void* states) {
    const auto ours = [&] {
        freeze.enter();
        native_update(states);
        freeze.leave();
    };
    if (!Split::on()) return ours();
    split.run(1, [&] { plain = true; native_update(states); plain = false; }, ours);
}

bool on_prohibits(const void* country, const void* good) {
    const auto period = freeze.period();
    if (!period || multiplayer()) return native_prohibits(country, good);
    bool hit;
    const bool result = memo.get(period, reinterpret_cast<std::uintptr_t>(country), reinterpret_cast<std::uintptr_t>(good), hit,
                                 [&] { return std::uint64_t{native_prohibits(country, good)}; }) != 0;
    add(hit ? hits : misses);
    if (!hit || !check()) return result;
    checked.fetch_add(1, std::memory_order_relaxed);
    const bool fresh = native_prohibits(country, good);
    if (fresh != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("state_trades MISMATCH good %u forbidden: native=%d ours=%d", read<std::uint32_t>(good, 8), fresh, result);
    return fresh;
}

// The number of goods, learnt by letting the game allocate a pool.
std::int32_t goods() {
    thread_local std::int32_t number = 0;
    if (!number) {
        alignas(16) std::uint8_t pool[goods_view::kPool] = {};
        const void* allocator = at<const void*>(0x106c96b60);
        std::memcpy(pool + 0x18, &allocator, 8);
        allocate(pool);
        number = read<std::int32_t>(pool, 0x14);
    }
    return number;
}

void on_revenue(void* trade, const void* changes) {
    const auto direction = read<std::uint8_t>(trade, 8);
    // Only a trade that does not exist yet needs changed tables.
    if (read<std::int32_t>(trade, 0x2c) != 1 || direction > 1 || plain.load(std::memory_order_relaxed) || multiplayer()) return native_revenue(trade, changes);
    const auto* good = read<const void*>(trade, 0);
    const auto index = read<std::uint32_t>(good, 8);
    const auto quantity = read<std::int64_t>(trade, 0x38);
    goods_view::View<8, 2> view(changes);
    if (!view.add(direction ? 0x50 : 0, index, quantity, goods()) || !view.add(direction ? 0x190 : 0x140, index, quantity, goods())) {
        add(copied);
        return native_revenue(trade, changes);
    }
    add(viewed);
    const std::int64_t unit = predict(lookup_state(static_cast<const std::uint8_t*>(trade) + 0x28), good, direction, view.data());
    const std::int64_t values[2] = {fixed::mul(quantity, unit), unit};  // +0x10, +0x18
    if (check()) {
        native_revenue(trade, changes);
        checked.fetch_add(1, std::memory_order_relaxed);
        if (std::memcmp(static_cast<const std::uint8_t*>(trade) + 0x10, values, sizeof(values)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("state_trades MISMATCH good %u direction %d revenue: native=%lld ours=%lld", index, direction,
                read<std::int64_t>(trade, 0x10), values[0]);
        return;
    }
    std::memcpy(static_cast<std::uint8_t*>(trade) + 0x10, values, sizeof(values));
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    static void* targets[3];
    if (const char* every = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(every, nullptr, 10);
    count = counting();
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__ZNK7TPdxRefI6CStateE6LookupEv", lookup_state);
    want("__ZN10CGoodsPool15EnsureAllocatedEv", allocate);
    want("__ZN11NPrediction52PredictTradeRevenuePerUnitAfterTariffsAndSubventionsERK6CStateRK6CGoods15ETradeDirectionRK32SProductionAndConsumptionChanges", predict);
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    hook("__ZN13CStateManager17UpdateStateTradesEv", on_update, native_update);
    hook("__ZNK8CCountry33ProhibitsGoodTradeWithWorldMarketERK6CGoods", on_prohibits, native_prohibits);
    hook("__ZN11SStateTrade17CalcAndSetRevenueERK32SProductionAndConsumptionChanges", on_revenue, native_revenue);
}

void report() {
    split.report("state_trades");
    log("state_trades forbidden hits=%llu misses=%llu revenue viewed=%llu copied=%llu checked=%llu mismatched=%llu",
        hits.load(), misses.load(), viewed.load(), copied.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::state_trades
