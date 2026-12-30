#include "features.hpp"
#include "goods_pool.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

// What the pops of a state buy: for every pop the game copies its shopping list into a new array,
// multiplies it, adds it up for the state and for the type of pop, and throws it away. The prices are
// refreshed several times a day, and they need the sum for the state only.
namespace v3mac::pop_orders {
namespace {

using goods_pool::Allocator;
using goods_pool::Pool;

template<class T>
struct Array {  // CPdxArray<T, int>
    T* data;
    std::int32_t capacity, count;
    Allocator* allocator;
};
struct Orders {  // SStatePopConsumptionData
    Array<std::int64_t> total;
    // then the same for each type of pop, and a bit for each type there is
};

using Update = void (*)(Orders& orders, const void* state);
using Pops = Array<Array<const void*>>;
void* update_at;
Update native_update;
const void* (*game_state)();
const void* (*pop_manager)(const void* game);
const Pops& (*pops_by_type)(const void* manager, const void* state);
std::int64_t (*factor)(const void* pop, void* explanation);
const void* (*culture)(const std::uint32_t* reference);
const Pool& (*package)(const void* state, const void* culture_type, int wealth);

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, pops_seen, declined, checked, mismatched;
Split split;

constexpr int kGoods = 128;

// Pops, their numbers and their shopping lists lie all over memory. A batch of them is fetched in
// three steps before anything is calculated, so that the waits for memory overlap.
constexpr int kBatch = 32;

void fetch(const void* p, std::size_t bytes = 1) {
    constexpr std::size_t kLine = 64;
    for (auto at = reinterpret_cast<std::uintptr_t>(p) & ~(kLine - 1); at < reinterpret_cast<std::uintptr_t>(p) + bytes; at += kLine)
        __builtin_prefetch(reinterpret_cast<const void*>(at));
}

class Numbers {  // how many people a pop has: 16 bytes by its number, in blocks of 1024
    const void* const* blocks_ = nullptr;

public:
    Numbers() {
        if (const void* all = read<const void*>(at<const void*>(0x106c66d90), 0)) blocks_ = read<const void* const*>(all, 0xd8);
    }
    void fetch_of(const void* pop) const {
        const auto id = read<std::uint32_t>(pop, 8);
        if (blocks_) __builtin_prefetch(static_cast<const char*>(blocks_[id >> 10 & 0x3fff]) + (id & 0x3ff) * 16);
    }
};

// False if only the game can do it.
bool sum(const void* state, std::int64_t (&total)[kGoods], int goods, std::uint64_t& seen) {
    const Numbers numbers;
    std::uint32_t known = 0xffffffff;
    const void* type = nullptr;
    const auto& kinds = pops_by_type(pop_manager(game_state()), state);
    const Pool* wanted[kBatch];
    for (int kind = 0; kind < kinds.count; ++kind) {
        const auto& all = kinds.data[kind];
        seen += static_cast<std::uint64_t>(all.count);
        for (int first = 0; first < all.count; first += kBatch) {
            const void* const* pops = all.data + first;
            const int count = std::min(kBatch, all.count - first);
            for (int i = 0; i < count; ++i) fetch(pops[i], 0x54);
            for (int i = 0; i < count; ++i) {
                numbers.fetch_of(pops[i]);
                if (const auto reference = read<std::uint32_t>(pops[i], 0x48); reference != known || !type)
                    known = reference, type = read<const void*>(culture(&reference), 0x38);
                wanted[i] = &package(state, type, read<std::int32_t>(pops[i], 0x50));
                fetch(wanted[i], sizeof(Pool));
            }
            for (int i = 0; i < count; ++i) {
                if (!goods_pool::all_exist(*wanted[i], goods)) return false;
                fetch(wanted[i]->amounts, static_cast<std::size_t>(wanted[i]->count) * sizeof(std::int64_t));
            }
            for (int i = 0; i < count; ++i) {
                const auto by = factor(pops[i], nullptr);
                const auto* amounts = wanted[i]->amounts;
                for (int word = 0; word < 2; ++word)
                    for (auto left = wanted[i]->bits[word]; left; left &= left - 1) {
                        const int good = word * 64 + std::countr_zero(left);
                        total[good] = fixed::wrap_add(total[good], fixed::mul(amounts[good], by));
                    }
            }
        }
    }
    return true;
}

bool update(Orders& orders, const void* state) {
    const auto database = db_access::goods();
    if (!database.usable() || orders.total.count || database.count() <= 0 || database.count() > kGoods) return false;
    const int goods = database.count();
    std::int64_t total[kGoods] = {};
    std::uint64_t seen = 0;
    if (!sum(state, total, goods, seen)) return false;
    if (counting()) pops_seen.fetch_add(seen, std::memory_order_relaxed);
    const auto bytes = static_cast<std::size_t>(goods) * sizeof(std::int64_t);
    if (orders.total.capacity < goods) {
        auto* data = static_cast<std::int64_t*>(orders.total.allocator->allocate(bytes, 8));
        if (orders.total.data) orders.total.allocator->release(orders.total.data);
        orders.total.data = data;
        orders.total.capacity = goods;
    }
    std::memcpy(orders.total.data, total, bytes);
    orders.total.count = goods;
    return true;
}

void on_update(Orders& orders, const void* state) {
    // The other caller, for the statistics, wants the sums by type as well.
    if (__builtin_return_address(0) != at<const void*>(0x10081c7fc) || multiplayer()) return native_update(orders, state);
    if (counting()) [[unlikely]] {
        const auto n = calls.fetch_add(1, std::memory_order_relaxed);
        if (Split::on()) return split.run(1, [&] { native_update(orders, state); }, [&] { if (!update(orders, state)) native_update(orders, state); });
        if (shadow && n % shadow == 0 && update(orders, state)) {
            std::int64_t ours[kGoods];
            const int goods = orders.total.count;
            std::copy_n(orders.total.data, goods, ours);
            std::fill_n(orders.total.data, goods, 0);
            native_update(orders, state);
            checked.fetch_add(1, std::memory_order_relaxed);
            if ((orders.total.count != goods || std::memcmp(orders.total.data, ours, static_cast<std::size_t>(goods) * 8)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("pop_orders MISMATCH: %d goods, then %d", goods, orders.total.count);
            return;
        }
    }
    if (update(orders, state)) return;
    if (counting()) declined.fetch_add(1, std::memory_order_relaxed);
    native_update(orders, state);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    db_access::want_goods(symbols);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZNK10CGameState13GetPopManagerEv", pop_manager);
    want("__ZNK11CPopManager18GetStatePopsByTypeERK6CState", pops_by_type);
    want("__ZNK4CPop42ComputeScaledConsumptionFactorForBuyOrdersEP7CString", factor);
    want("__ZNK7TPdxRefI8CCultureE6LookupEv", culture);
    want("__ZNK6CState21GetBuyPackageContentsERK12CCultureTypei", package);
    symbols.push_back({"__ZN12_GLOBAL__N_124SStatePopConsumptionData6UpdateERK6CState", &update_at});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native_update)});
}

void report() {
    log("pop_orders states=%llu pops=%llu declined=%llu checked=%llu mismatched=%llu", calls.load(), pops_seen.load(), declined.load(), checked.load(), mismatched.load());
    split.report("pop_orders");
}

} // namespace v3mac::pop_orders
