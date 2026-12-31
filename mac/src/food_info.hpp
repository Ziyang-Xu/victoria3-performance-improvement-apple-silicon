#pragma once
#include "buy_package.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <span>

// What a pop of each wealth level pays for basic food: a few goods with their amounts, and the cost of
// all it buys. The game keeps this for each culture of each state, in a hash table with 264 bytes for a
// level. Here it is a block with one short record for each level.
namespace v3mac::food_info {

using buy_package::Array;
using buy_package::Bought;
using goods_pool::Allocator;
using goods_pool::Item;

struct Table {  // the game's robin-hood table
    void* entries;
    std::int32_t count, mask;
    std::uint8_t longest;
    float load;
    Allocator* allocator;
};
static_assert(sizeof(Table) == 0x20);

// The block is where the table has its slots. A table that says it is empty is moved and freed without a
// look at the slots, and if the game ever adds an entry, it finds a free slot first.
struct Block {
    std::uint32_t free_slot[2];
    std::uint64_t known[2];   // a bit for each level
    std::uint64_t before[2];  // the levels that were known the last time
    std::int16_t levels, width, room, count;

    static constexpr std::int32_t kLevels = 128, kGoods = 256;
    // After the header comes the number of its record for each level, then the records: the total cost,
    // `width` amounts, `width` numbers of goods, and how many there are.
    static std::size_t size(std::int32_t width) { return (std::size_t{8} + width * std::size_t{9} + 1 + 7) & ~std::size_t{7}; }
    static std::size_t start(std::int32_t levels) { return (sizeof(Block) + levels + 7) & ~std::size_t{7}; }
    static std::size_t bytes(std::int32_t levels, std::int32_t width, std::int32_t room) { return start(levels) + room * size(width); }
    std::uint8_t* places() { return reinterpret_cast<std::uint8_t*>(this + 1); }
    std::uint8_t* at(std::int32_t record) { return reinterpret_cast<std::uint8_t*>(this) + start(levels) + record * size(width); }
    bool knows(std::int32_t level) const { return known[level >> 6] >> (level & 63) & 1; }
};
static_assert(sizeof(Block) == 0x30);

inline Block* block_of(const Table& table, const void* no_entries) {
    return table.entries == no_entries || !table.entries || table.count || table.mask ? nullptr : static_cast<Block*>(table.entries);
}

// Moves what the table has to a block of another shape. The table may have none yet.
inline Block* reshape(Table& table, Block* old, std::int32_t levels, std::int32_t width, std::int32_t room) {
    const auto bytes = Block::bytes(levels, width, room);
    auto* fresh = static_cast<Block*>(table.allocator->allocate(bytes, 8));
    std::memset(fresh, 0, bytes);
    fresh->levels = static_cast<std::int16_t>(levels);
    fresh->width = static_cast<std::int16_t>(width);
    fresh->room = static_cast<std::int16_t>(room);
    if (old) {
        std::memcpy(fresh->known, old->known, sizeof old->known);
        std::memcpy(fresh->before, old->before, sizeof old->before);
        std::memcpy(fresh->places(), old->places(), std::min(levels, std::int32_t{old->levels}));
        fresh->count = old->count;
        for (std::int32_t i = 0; i < old->count; ++i) {
            const auto *from = old->at(i), *goods = from + 8 + old->width * 8;
            auto* to = fresh->at(i);
            std::memcpy(to, from, 8 + old->width * 8);
            std::memcpy(to + 8 + width * 8, goods, old->width);
            to[8 + width * 9] = goods[old->width];
        }
        table.allocator->release(old);
    }
    table.entries = fresh;
    table.longest = 0;
    return fresh;
}

// Before the levels of a new week. Calls idle(level) for those that were in use, but not the last time.
template<class Idle>
void forget(Table& table, const void* no_entries, Idle&& idle) {
    auto* block = block_of(table, no_entries);
    if (!block) return;
    const std::int32_t count = block->count;
    for (int half = 0; half < 2; ++half) {
        for (auto bits = block->before[half] & ~block->known[half]; bits; bits &= bits - 1) idle(half * 64 + std::countr_zero(bits));
        block->before[half] = block->known[half];
        block->known[half] = 0;
    }
    block->count = 0;
    // When a game is loaded, every level is worked out once, and later only those that have pops.
    if (count && count * 3 + 8 < block->room) reshape(table, block, block->levels, block->width, count + count / 4 + 2);
}

inline void store(Table& table, const void* no_entries, std::int32_t level, std::int32_t levels, std::int32_t width, std::span<const Item> items, std::int64_t total) {
    auto* block = block_of(table, no_entries);
    width = std::max(width, static_cast<std::int32_t>(items.size()));
    if (!block) [[unlikely]] block = reshape(table, nullptr, levels, width, 12);
    const bool again = level < block->levels && block->knows(level);
    if (block->levels != levels || block->width < width || (!again && block->count == block->room)) [[unlikely]]
        block = reshape(table, block, levels, std::max(width, std::int32_t{block->width}), again ? block->room : std::min(levels, std::max(std::int32_t{block->room}, block->count * 3 / 2)));
    if (!again) block->places()[level] = static_cast<std::uint8_t>(block->count++);
    auto* record = block->at(block->places()[level]);
    auto* goods = record + 8 + block->width * std::size_t{8};
    std::memcpy(record, &total, 8);
    for (std::size_t i = 0; i < items.size(); ++i) {
        std::memcpy(record + 8 + i * 8, &items[i].amount, 8);
        goods[i] = static_cast<std::uint8_t>(read<std::int32_t>(items[i].good, 8));
    }
    goods[block->width] = static_cast<std::uint8_t>(items.size());
    block->known[level >> 6] |= std::uint64_t{1} << (level & 63);
}

// Calls add(number of the good, amount) for each and returns the total, or -1 if the level is not known.
template<class Add>
std::int64_t load(const Table& table, const void* no_entries, std::int32_t level, Add&& add) {
    auto* block = block_of(table, no_entries);
    if (!block || level < 0 || level >= block->levels || !block->knows(level)) return -1;
    const auto* record = block->at(block->places()[level]);
    const auto* goods = record + 8 + block->width * std::size_t{8};
    for (int i = 0; i < goods[block->width]; ++i) add(goods[i], read<std::int64_t>(record, 8 + i * std::size_t{8}));
    return read<std::int64_t>(record, 0);
}

} // namespace v3mac::food_info
