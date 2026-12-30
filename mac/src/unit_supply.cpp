#include "unit_supply.hpp"
#include "features.hpp"
#include "fixed.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <utility>

// CMilitaryFormation::CalcBaseSupplyGoods adds up what each unit of an army consumes, and it is asked
// all over: by the AI, for the supply of the front, for the shortages of the barracks. An army has
// dozens of units of two or three kinds, and all units of a kind at the same strength need the same.
// So each kind is calculated once, by the game, and added as many times as there are units.
namespace v3mac::unit_supply {
namespace {

struct Allocator {
    virtual ~Allocator();  // two slots
    virtual void* allocate(std::size_t bytes, std::size_t alignment) = 0;
    virtual void release(void* pointer) = 0;
};
struct Pool {  // CGoodsPool
    const void* table;
    std::int64_t* amounts;
    std::int32_t capacity, count;
    Allocator* allocator;
    std::uint64_t bits[2];
    void* prestige;  // sorted by good, 0x20 bytes each
    std::int32_t prestige_capacity, prestige_count;
    Allocator* prestige_allocator;
    std::int32_t behaviour;

    Pool() = default;
    Pool(Pool&& other) : Pool(other, 0) { other.forget(); }
    Pool& operator=(Pool&&) = delete;
    ~Pool() { drop(); }
    // As the game creates it, with the same table and allocators.
    static Pool empty_like(const Pool& other) {
        Pool result(other, 0);
        result.forget();
        result.behaviour = 0;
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
          prestige_allocator(o.prestige_allocator), behaviour(o.behaviour) {}
    void forget() {
        amounts = nullptr;
        prestige = nullptr;
        capacity = count = prestige_capacity = prestige_count = 0;
        bits[0] = bits[1] = 0;
    }
};
static_assert(sizeof(Pool) == 0x50);

using Base = Pool (*)(const void* formation, const void* options, std::int32_t assumption);
using OfUnit = Pool (*)(const void* formation, const void* unit, const void* options, const void* goods, std::int64_t strength);
using Multiplier = std::int64_t (*)(const void* unit, void* description);
using Add = void (*)(Pool& pool, const Pool& more, std::int64_t times);
void *base_at, *unit_at;
Base native_base;
OfUnit native_unit;
Multiplier multiplier;
Add add;

constexpr std::size_t kUnits = 512, kKinds = 128;
struct Memo {
    bool open = false;
    Index<kUnits, kKinds> index;
    alignas(Pool) unsigned char pools[kKinds][sizeof(Pool)];
    std::int64_t times[kKinds];
    Pool& pool(std::size_t slot) { return *reinterpret_cast<Pool*>(pools[slot]); }
};
thread_local Memo memo;
thread_local std::uint64_t turn = 0;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> armies, units, different, kinds, beyond, checked, mismatched;
Split split;

// A tooltip may be listening in on every single unit (CSidechannel<SCalcUnitSupplyGoodsSidechannel>).
bool overheard() {
    void* const variable = at<void*>(0x106d149d0);
    const auto address = read<void* (*)(void*)>(variable, 0);
    return read<std::int32_t>(address(variable), 8) > 0;
}

Pool on_unit(const void* formation, const void* unit, const void* options, const void* goods, std::int64_t strength) {
    if (!memo.open) return native_unit(formation, unit, options, goods, strength);
    const Unit known{read<const void*>(unit, 0x30), read<const void*>(unit, 0x40), read<std::int64_t>(unit, 0x18), read<std::uint32_t>(unit, 0x48),
                     read<std::uint32_t>(unit, 0x4c), read<std::uint32_t>(unit, 0x58), read<std::int64_t>(unit, 0x28) == fixed::kOne};
    bool fresh;
    const auto slot = memo.index.find(known, fresh, [&] { return multiplier(unit, nullptr); });
    if (slot == memo.index.kNone) {
        if (counting()) beyond.fetch_add(1, std::memory_order_relaxed);
        return native_unit(formation, unit, options, goods, strength);
    }
    if (fresh) {
        new (memo.pools[slot]) Pool(native_unit(formation, unit, options, goods, strength));
        memo.times[slot] = 0;
    }
    ++memo.times[slot];
    return Pool::empty_like(memo.pool(slot));  // added below, once per kind
}

Pool base(const void* formation, const void* options, std::int32_t assumption) {
    memo.index.clear();
    memo.open = true;
    Pool result = native_base(formation, options, assumption);
    memo.open = false;
    std::int64_t total = 0;
    for (std::size_t slot = 0; slot < memo.index.size(); ++slot) {  // in the order of their first units
        add(result, memo.pool(slot), memo.times[slot] * fixed::kOne);
        total += memo.times[slot];
        memo.pool(slot).~Pool();
    }
    if (counting()) {
        armies.fetch_add(1, std::memory_order_relaxed);
        units.fetch_add(static_cast<std::uint64_t>(total), std::memory_order_relaxed);
        different.fetch_add(memo.index.units(), std::memory_order_relaxed);
        kinds.fetch_add(memo.index.size(), std::memory_order_relaxed);
    }
    return result;
}

bool same(const Pool& a, const Pool& b) {
    if (a.bits[0] != b.bits[0] || a.bits[1] != b.bits[1] || a.prestige_count != b.prestige_count) return false;
    for (std::size_t i = 0; i < 128; ++i)
        if (a.bits[i / 64] >> (i % 64) & 1 && a.amounts[i] != b.amounts[i]) return false;
    for (std::size_t i = 0; i < static_cast<std::size_t>(a.prestige_count); ++i) {
        if (read<std::int16_t>(a.prestige, i * 0x20) != read<std::int16_t>(b.prestige, i * 0x20)) return false;
        for (std::size_t field = 8; field < 0x20; field += 8)
            if (read<std::int64_t>(a.prestige, i * 0x20 + field) != read<std::int64_t>(b.prestige, i * 0x20 + field)) return false;
    }
    return true;
}

Pool on_base(const void* formation, const void* options, std::int32_t assumption) {
    if (multiplayer() || memo.open || read<std::int32_t>(formation, 0x11c) == 1 || read<std::int32_t>(formation, 0x5c) < 2 || overheard())
        return native_base(formation, options, assumption);
    if (Split::on() && !shadow) {
        const auto size = static_cast<std::uint64_t>(read<std::int32_t>(formation, 0x5c));
        Pool result = Pool();
        split.run(size, [&] { new (&result) Pool(native_base(formation, options, assumption)); }, [&] { new (&result) Pool(base(formation, options, assumption)); });
        return result;
    }
    Pool result = base(formation, options, assumption);
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const Pool expected = native_base(formation, options, assumption); !same(result, expected) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("unit_supply MISMATCH: %d units, assumption %d", read<std::int32_t>(formation, 0x5c), assumption);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK18CMilitaryFormation19CalcBaseSupplyGoodsERK9CPdxArrayIPK19CMobilizationOptioniE23EMobilizationAssumption", &base_at});
    symbols.push_back({"__ZNK18CMilitaryFormation19CalcUnitSupplyGoodsERK11CCombatUnitRK9CPdxArrayIPK19CMobilizationOptioniERK10CGoodsPool11CFixedPoint", &unit_at});
    symbols.push_back({"__ZNK11CCombatUnit25CalcSupplyConsumptionMultEP7CString", reinterpret_cast<void**>(&multiplier)});
    symbols.push_back({"__ZN10CGoodsPool3AddERKS_11CFixedPoint", reinterpret_cast<void**>(&add)});
    hooks.push_back({&base_at, reinterpret_cast<void*>(on_base), reinterpret_cast<void**>(&native_base)});
    hooks.push_back({&unit_at, reinterpret_cast<void*>(on_unit), reinterpret_cast<void**>(&native_unit)});
}

void report() {
    log("unit_supply armies=%llu units=%llu different=%llu kinds=%llu beyond=%llu checked=%llu mismatched=%llu", armies.load(), units.load(),
        different.load(), kinds.load(), beyond.load(), checked.load(), mismatched.load());
    split.report("unit_supply");
}

} // namespace v3mac::unit_supply
