#pragma once
#include "fixed.hpp"
#include "goods_pool.hpp"
#include "read.hpp"
#include <array>
#include <cstring>
#include <span>
#include <vector>

// What a pop of one culture and one wealth level buys, and what each of its needs costs.
namespace v3mac::buy_package {

using goods_pool::Allocator;
using goods_pool::Item;
using goods_pool::Pool;

struct Wanted {  // of a CBuyPackage
    const void* need;
    std::int64_t amount;
};
struct Cost {  // SPopNeedCosts holds an array of these
    const void* need;
    std::int64_t cost;
};
struct Bought {  // SPopNeedGoodsAmounts holds an array of these
    const void* need;
    Item* items;
    std::int32_t capacity, count;
    Allocator* allocator;
};
static_assert(sizeof(Bought) == 0x20);
template<class T>
struct Array {  // CPdxArray
    T* data;
    std::int32_t capacity, count;
    Allocator* allocator;
};
inline std::span<const Wanted> wanted(const void* package) {
    return {read<const Wanted*>(package, 0x40), static_cast<std::size_t>(std::max(read<std::int32_t>(package, 0x4c), 0))};
}

// The weight of a good in one need: a robin-hood table of 0x18 bytes for each entry.
inline const std::int64_t* find(const std::uint8_t* table, const void* good) {
    const auto* entries = read<const std::uint8_t*>(table, 0);
    const auto mask = read<std::uint32_t>(table, 0xc);
    const auto* end = entries + (mask + read<std::uint8_t>(table, 0x10)) * std::size_t{0x18} + 0x18;
    const auto* entry = entries + (mask & read<std::uint32_t>(good, 0xc)) * std::size_t{0x18};
    for (int distance = 1; entry != end && entry[4] >= distance; ++distance, entry += 0x18)
        if (read<const void*>(entry, 8) == good) return reinterpret_cast<const std::int64_t*>(entry + 0x10);
    return nullptr;
}

struct Kind {  // a prestige kind of a good, and how much of the good is of this kind in the state
    const void* type;
    std::int64_t share;
};
struct Part {  // a good that is bought for a need
    const void* good;
    std::int64_t share, per_cost, cost;
    std::int32_t number;
    std::uint32_t kinds, first_kind;
};
struct Need {
    enum State : std::uint8_t { kUnknown, kReady, kStrange } state = kUnknown;  // strange: only the game can do it
    const void* self = nullptr;
    std::int32_t goods = 0;
    std::int64_t extra = 0;  // how much more or less of it this culture wants
    std::uint32_t first = 0, count = 0;  // parts
};

// What the game has at hand for one culture in one state.
struct Place {
    const std::uint8_t* weights;  // for each need a table from goods to their share
    const Pool& extra;            // how much more or less this culture wants
    const Pool& state;            // with the prestige kinds
};

// Everything about the needs that does not depend on the wealth level. `Game` answers what only the
// game knows: valid(good), and kinds(good), the prestige kinds of a good.
class Book {
public:
    void clear() {
        for (auto& need : needs_) need.state = Need::kUnknown;
        parts_.clear();
        kinds_.clear();
    }
    template<class Game>
    const Need* need(const void* self, const Place& place, Game&& game) {
        const auto index = read<std::int32_t>(self, 8);
        if (index < 0 || index >= static_cast<std::int32_t>(needs_.size())) return nullptr;
        auto& need = needs_[index];
        if (need.state == Need::kUnknown || need.self != self) [[unlikely]] fill(need, self, place.weights + index * std::size_t{0x20}, place, game);
        return need.state == Need::kReady ? &need : nullptr;
    }
    std::span<const Part> parts(const Need& need) const { return {parts_.data() + need.first, need.count}; }
    std::span<const Kind> kinds(const Part& part) const { return {kinds_.data() + part.first_kind, part.kinds}; }

private:
    template<class Game>
    void fill(Need& need, const void* self, const std::uint8_t* table, const Place& place, Game&& game) {
        need = {Need::kStrange, self, read<std::int32_t>(self, 0x3c), 0, static_cast<std::uint32_t>(parts_.size()), 0};
        if (need.goods < 1) return;
        const auto* goods = read<const std::uint8_t*>(self, 0x30) + 0x20;
        const auto good_at = [&](std::int32_t i) { return read<const void*>(goods, i * std::size_t{0x28}); };
        std::int64_t sum = 0, more = 0;
        weights_.clear();
        for (std::int32_t i = 0; i < need.goods; ++i) {
            const auto* weight = find(table, good_at(i));
            const auto number = read<std::int32_t>(good_at(i), 8);
            if (!weight || number < 0 || number >= 128) return;
            weights_.push_back(*weight);
            sum = fixed::wrap_add(sum, *weight);
            if (place.extra.bits[number >> 6] >> (number & 63) & 1) more = fixed::wrap_add(more, place.extra.amounts[number]);
        }
        need.extra = fixed::div(more, need.goods * fixed::kOne);
        if (sum <= 0) {
            const auto* usual = read<const void*>(self, 0x48);
            if (game.valid(usual)) {
                for (std::int32_t i = 0; i < need.goods; ++i)
                    if (good_at(i) == usual) weights_[i] = fixed::kOne, sum += fixed::kOne;
                if (sum < 1) return;
            } else {
                weights_[0] = sum = fixed::kOne;
            }
        }
        const auto scale = 100000 * fixed::kOne / sum;
        for (std::int32_t i = 0; i < need.goods; ++i) {
            const auto share = fixed::mul(weights_[i], scale);
            if (share < 1) continue;
            const auto* good = good_at(i);
            const std::int64_t cost = read<std::int16_t>(good, 0x34);
            Part part{good, share, cost ? fixed::kOne / cost : -1, goods_pool::base_price(good), read<std::int32_t>(good, 8), 0,
                      static_cast<std::uint32_t>(kinds_.size())};
            if (!add_kinds(part, place.state, game)) return;
            parts_.push_back(part);
        }
        need.count = static_cast<std::uint32_t>(parts_.size()) - need.first;
        need.state = Need::kReady;
    }
    template<class Game>
    bool add_kinds(Part& part, const Pool& state, Game&& game) {
        const auto* all = state.prestige;
        const auto* end = all + std::max(state.prestige_count, 0);
        const auto* entry = std::lower_bound(all, end, part.number, [](const goods_pool::Prestige& e, std::int32_t number) { return e.good < number; });
        if (entry == end || entry->good != part.number) return true;
        const std::int64_t total = state.bits[part.number >> 6] >> (part.number & 63) & 1 ? state.amounts[part.number] : 0;
        if (total < 0) return false;
        const std::span<const void* const> types = game.kinds(part.good);
        for (std::size_t i = 0; i < std::min<std::size_t>(types.size(), 3); ++i)
            if (entry->amounts[i] >= 1) kinds_.push_back({types[i], total ? fixed::div(entry->amounts[i], total) : -1});
        part.kinds = static_cast<std::uint32_t>(kinds_.size()) - part.first_kind;
        return true;
    }

    std::array<Need, 64> needs_;
    std::vector<Part> parts_;
    std::vector<Kind> kinds_;
    std::vector<std::int64_t> weights_;
};

inline void empty(Bought& bought) {
    for (std::int32_t i = 0; i < bought.count; ++i) {
        auto& item = bought.items[i];
        if (!item.list) continue;
        item.list_count = 0;
        static_cast<Allocator*>(item.list_allocator)->release(item.list);
        item.list = nullptr;
        item.list_capacity = 0;
    }
    bought.count = 0;
}
inline void drop(Bought& bought) {
    if (!bought.items) return;
    empty(bought);
    bought.allocator->release(bought.items);
    bought.items = nullptr;
    bought.capacity = 0;
}

template<class T, class Drop>
void resize(Array<T>& array, std::int32_t count, std::int32_t room, const T& fresh, Drop&& drop) {
    for (std::int32_t i = count; i < array.count; ++i) drop(array.data[i]);
    if (array.capacity < count) {
        room = std::max(count, room);
        auto* data = static_cast<T*>(array.allocator->allocate(room * sizeof(T), 8));
        if (array.count) std::memcpy(static_cast<void*>(data), array.data, array.count * sizeof(T));
        array.allocator->release(array.data);
        array.data = data;
        array.capacity = room;
    }
    for (std::int32_t i = array.count; i < count; ++i) array.data[i] = fresh;
    array.count = count;
}

// What the game keeps where it has nothing better.
struct Defaults {
    const void* need;
    Allocator* allocator;
};

// How much of each need of the wealth level this culture wants. False if only the game can do it.
struct Amounts {
    static constexpr std::size_t kMost = 64;
    std::span<const Wanted> list;
    const Need* needs[kMost];
    std::int64_t of[kMost];

    template<class Game>
    bool find(Book& book, const void* package, const Place& place, Game&& game) {
        list = wanted(package);
        if (list.empty() || list.size() > kMost) return false;
        std::int64_t total = 0;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (!(needs[i] = book.need(list[i].need, place, game))) return false;
            of[i] = list[i].amount;
            total = fixed::wrap_add(total, of[i]);
        }
        const auto add = [&](std::size_t i, std::int64_t by) { of[i] = std::max<std::int64_t>(fixed::wrap_add(of[i], by), 0); };
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (!needs[i]->extra) continue;
            const auto amount = list[i].amount;
            const auto raw = fixed::mul(amount, needs[i]->extra);
            const auto by = raw >= -amount ? std::min(raw, amount) : -amount;
            if (!by) continue;
            add(i, by);
            const auto rest = total - amount;  // the others make up for it
            if (rest < 1) continue;
            for (std::size_t j = 0; j < list.size(); ++j)
                if (list[j].need != list[i].need) add(j, -fixed::mul(fixed::div(list[j].amount, rest), by));
        }
        return true;
    }
};

// Puts all that is bought into the pool, and what each need costs into `costs`. Of the lists of goods
// the game makes on the way, it uses only the one of the need `listed`: `amounts` gets just that one.
// `add_kind(pool, type, amount)` adds a prestige kind.
template<class AddKind>
void buy(const Book& book, const Amounts& wanted, Array<Cost>& costs, Array<Bought>& amounts, Pool& pool, const void* listed, std::int32_t goods,
         const Defaults& defaults, const goods_pool::Native& native, AddKind&& add_kind) {
    const auto count = static_cast<std::int32_t>(wanted.list.size());
    resize(costs, count, 0, Cost{defaults.need, 0}, [](Cost&) {});
    resize(amounts, 1, 24, Bought{defaults.need, nullptr, 0, 0, defaults.allocator}, [](Bought& b) { drop(b); });
    auto& bought = amounts.data[0];
    empty(bought);
    bought.need = defaults.need;
    pool.count = pool.prestige_count = 0;
    pool.bits[0] = pool.bits[1] = 0;
    for (std::int32_t i = 0; i < count; ++i) {
        const auto& need = *wanted.needs[i];
        Item* list = nullptr;
        if (need.self == listed && bought.need != listed) {
            if (bought.capacity < need.goods) {
                auto* items = static_cast<Item*>(bought.allocator->allocate(need.goods * sizeof(Item), 8));
                bought.allocator->release(bought.items);
                bought.items = items;
                bought.capacity = need.goods;
            }
            bought.need = listed;
            bought.count = static_cast<std::int32_t>(need.count);
            list = bought.items;
        }
        std::int64_t sum = 0;
        for (const auto& part : book.parts(need)) {
            const auto amount = fixed::mul(part.per_cost, fixed::mul(part.share, wanted.of[i]));
            sum = fixed::wrap_add(sum, fixed::mul(amount, part.cost));
            if (list) *list++ = {part.good, amount, nullptr, 0, 0, defaults.allocator};
            if (amount) {
                if (!pool.count && pool.capacity >= goods) {
                    std::memset(pool.amounts, 0, goods * sizeof(std::int64_t));
                    pool.count = goods;
                }
                goods_pool::change(pool, part.number, amount, native);
            }
            if (part.kinds) [[unlikely]]
                for (const auto& kind : book.kinds(part)) add_kind(pool, kind.type, fixed::mul(kind.share, amount));
        }
        costs.data[i] = {need.self, sum};
    }
}

// How much of the cost of what is bought is paid for prestige goods, as `work_out(pool)` says. All pops of
// one culture and wealth in a state ask for it. Only UpdatePopNeeds changes these pools, and it forgets
// the answer. Two threads may both work it out, and store the same.
inline void forget_share(Pool& pool) { __atomic_store_n(&pool.prestige_share, 0, __ATOMIC_RELAXED); }

template<class Work>
std::int64_t share(Pool& pool, Work&& work_out) {
    if (pool.prestige_count < 1) return 0;
    if (const auto known = __atomic_load_n(&pool.prestige_share, __ATOMIC_RELAXED)) return known - 1;
    const std::int64_t result = work_out(&pool);
    if (result >= 0 && result < INT32_MAX) __atomic_store_n(&pool.prestige_share, static_cast<std::int32_t>(result + 1), __ATOMIC_RELAXED);
    return result;
}

extern bool keeps_shares;  // the feature is on, so that changed pools forget

} // namespace v3mac::buy_package
