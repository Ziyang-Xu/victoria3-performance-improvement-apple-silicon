#pragma once
#include "db_access.hpp"
#include "fixed.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

// CGoodsPool: an amount for every good, a bit for each good that is in the pool, and what part of a
// good is of which prestige kind.
namespace v3mac::goods_pool {

struct Allocator {
    virtual ~Allocator();  // two slots
    virtual void* allocate(std::size_t bytes, std::size_t alignment) = 0;
    virtual void release(void* pointer) = 0;
};
struct Prestige {
    std::int16_t good;
    std::int64_t amounts[3];
};
static_assert(sizeof(Prestige) == 0x20);

struct Pool {
    const void* table;
    std::int64_t* amounts;
    std::int32_t capacity, count;
    Allocator* allocator;
    std::uint64_t bits[2];
    Prestige* prestige;  // sorted by good
    std::int32_t prestige_capacity, prestige_count;
    Allocator* prestige_allocator;
    std::int32_t keeps_zero;  // a good whose amount becomes zero leaves the pool, unless this is set
    std::int32_t prestige_share;  // unused by the game, zero in a new pool: see buy_package::share

    Pool() = default;
    Pool(Pool&& other) : Pool(other, 0) { other.forget(); }
    Pool& operator=(Pool&&) = delete;
    ~Pool() { drop(); }
    // As the game creates it, with the same table and allocators.
    static Pool empty_like(const Pool& other) {
        Pool result(other, 0);
        result.forget();
        result.keeps_zero = 0;
        return result;
    }
    void drop() {
        if (prestige) prestige_allocator->release(prestige);
        if (amounts) allocator->release(amounts);
        prestige = nullptr;
        amounts = nullptr;
    }

private:
    Pool(const Pool& o, int)
        : table(o.table), amounts(o.amounts), capacity(o.capacity), count(o.count), allocator(o.allocator), bits{o.bits[0], o.bits[1]},
          prestige(o.prestige), prestige_capacity(o.prestige_capacity), prestige_count(o.prestige_count),
          prestige_allocator(o.prestige_allocator), keeps_zero(o.keeps_zero), prestige_share(0) {}
    void forget() {
        amounts = nullptr;
        prestige = nullptr;
        capacity = count = prestige_capacity = prestige_count = 0;
        bits[0] = bits[1] = 0;
    }
};
static_assert(sizeof(Pool) == 0x50 && offsetof(Pool, prestige_share) == 0x4c);

// Whether both hold the same amounts.
inline bool same(const Pool& a, const Pool& b) {
    if (a.bits[0] != b.bits[0] || a.bits[1] != b.bits[1] || a.prestige_count != b.prestige_count) return false;
    for (int word = 0; word < 2; ++word)
        for (auto left = a.bits[word]; left; left &= left - 1) {
            const int good = word * 64 + std::countr_zero(left);
            if (a.amounts[good] != b.amounts[good]) return false;
        }
    for (std::int32_t i = 0; i < a.prestige_count; ++i)
        if (a.prestige[i].good != b.prestige[i].good || std::memcmp(a.prestige[i].amounts, b.prestige[i].amounts, sizeof a.prestige[i].amounts)) return false;
    return true;
}

// The game's own steps for what is rare or changes memory.
struct Native {
    void (*allocate)(Pool& pool);                                               // room for every good
    void (*remove_prestige)(Pool& pool, int good);
    void (*merge_prestige)(Pool& pool, const Prestige& entry, std::int64_t factor);
};

// Whether every good in the pool exists.
inline bool all_exist(const Pool& pool, std::int32_t goods) {
    if (goods >= 128) return true;
    if (goods >= 64) return !(pool.bits[1] >> (goods - 64));
    return !pool.bits[1] && !(pool.bits[0] >> std::max(goods, 0));
}

inline void change(Pool& pool, int good, std::int64_t by, const Native& native) {
    auto& word = pool.bits[good >> 6];
    const auto bit = std::uint64_t{1} << (good & 63);
    if (word & bit) {
        by = fixed::wrap_add(by, pool.amounts[good]);
        if (!by && !pool.keeps_zero) {
            pool.amounts[good] = 0;
            word &= ~bit;
            if (pool.prestige_count > 0) native.remove_prestige(pool, good);
            return;
        }
    } else if (!by && !pool.keeps_zero) {
        return;
    }
    if (!pool.count) [[unlikely]] native.allocate(pool);
    pool.amounts[good] = by;
    word |= bit;
}

// pool += scale(more), where `factor` is the same scale for the prestige kinds. False, and nothing
// done, if only the game can do it.
template<class Scale>
bool add(Pool& pool, const Pool& more, std::int64_t factor, Scale scale, std::int32_t goods, const Native& native) {
    if (&pool == &more || !all_exist(more, goods)) return false;
    for (int word = 0; word < 2; ++word)
        for (auto left = more.bits[word]; left; left &= left - 1) {
            const int good = word * 64 + std::countr_zero(left);
            if (const auto by = scale(more.amounts[good])) change(pool, good, by, native);
        }
    for (std::int32_t i = 0; i < more.prestige_count; ++i) native.merge_prestige(pool, more.prestige[i], factor);
    return true;
}

// What the pool costs at these prices when only a share of every good is wanted.
inline std::int64_t price(const Pool& pool, const Pool& prices, std::int64_t share) {
    std::int64_t sum = 0;
    for (int word = 0; word < 2; ++word)
        for (auto left = pool.bits[word] & prices.bits[word]; left; left &= left - 1) {
            const int good = word * 64 + std::countr_zero(left);
            sum = fixed::wrap_add(sum, fixed::mul(fixed::mul(pool.amounts[good], share), prices.amounts[good]));
        }
    return sum;
}

// CGoods::GetCost
inline std::int64_t base_price(const void* good) {
    const std::int64_t cost = read<std::int16_t>(good, 0x34);
    return cost < 1 ? fixed::kOne : cost * fixed::kOne;
}
// What the pool costs at base prices.
inline std::int64_t total_cost(const Pool& pool, const void* const* goods) {
    std::int64_t sum = 0;
    for (int word = 0; word < 2; ++word)
        for (auto left = pool.bits[word]; left; left &= left - 1) {
            const int good = word * 64 + std::countr_zero(left);
            sum = fixed::wrap_add(sum, fixed::mul(pool.amounts[good], base_price(goods[good])));
        }
    return sum;
}

// Every amount and price that the calling thread asks about goes on this list too, until it is null.
struct Priced { std::int64_t amount, price; };
void note_prices(std::vector<Priced>* list);

struct Item {  // SGoodsData
    const void* good;
    std::int64_t amount;
    void* list;
    std::int32_t list_capacity, list_count;
    void* list_allocator;
};
static_assert(sizeof(Item) == 0x28);
struct Items {  // CPdxArray<SGoodsData, int>
    Item* data;
    std::int32_t capacity, count;
    Allocator* allocator;
};

// Appends every good in the pool. False, and nothing done, if only the game can do it.
inline bool list(const Pool& pool, Items& items, const db_access::Goods& goods, void* item_allocator) {
    if (!all_exist(pool, goods.count())) return false;
    const auto wanted = items.count + std::popcount(pool.bits[0]) + std::popcount(pool.bits[1]);
    if (items.capacity < wanted) {
        if (items.count) return false;
        auto* data = static_cast<Item*>(items.allocator->allocate(static_cast<std::size_t>(wanted) * sizeof(Item), 8));
        items.allocator->release(items.data);
        items.data = data;
        items.capacity = wanted;
    }
    const auto* all = read<const void* const*>(goods.self, 0xb0);
    Item* next = items.data + items.count;
    for (int word = 0; word < 2; ++word)
        for (auto left = pool.bits[word]; left; left &= left - 1) {
            const int good = word * 64 + std::countr_zero(left);
            *next++ = {all[good], pool.amounts[good], nullptr, 0, 0, item_allocator};
        }
    items.count = wanted;
    return true;
}

} // namespace v3mac::goods_pool
