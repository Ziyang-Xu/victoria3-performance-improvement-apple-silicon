#pragma once
#include "buy_package.hpp"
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
    std::uint64_t known[2];  // a bit for each level
    std::int32_t levels, width;

    static constexpr std::int32_t kLevels = 128, kGoods = 256;
    // Each record: the total cost, `width` amounts, `width` numbers of goods, and how many there are.
    static std::size_t record(std::int32_t width) { return (std::size_t{8} + width * std::size_t{9} + 1 + 7) & ~std::size_t{7}; }
    std::uint8_t* at(std::int32_t level) { return reinterpret_cast<std::uint8_t*>(this + 1) + level * record(width); }
};
static_assert(sizeof(Block) == 0x20);

inline Block* block_of(const Table& table, const void* no_entries) {
    return table.entries == no_entries || !table.entries || table.count || table.mask ? nullptr : static_cast<Block*>(table.entries);
}

inline void forget(const Table& table, const void* no_entries) {
    if (auto* block = block_of(table, no_entries)) block->known[0] = block->known[1] = 0;
}

inline void store(Table& table, const void* no_entries, std::int32_t level, std::int32_t levels, std::int32_t width, std::span<const Item> items, std::int64_t total) {
    auto* block = block_of(table, no_entries);
    width = std::max(width, static_cast<std::int32_t>(items.size()));
    if (!block || block->levels != levels || block->width < width) [[unlikely]] {
        const auto bytes = sizeof(Block) + levels * Block::record(width);
        auto* fresh = static_cast<Block*>(table.allocator->allocate(bytes, 8));
        std::memset(fresh, 0, bytes);
        fresh->levels = levels;
        fresh->width = width;
        if (block) {
            std::memcpy(fresh->known, block->known, sizeof block->known);
            for (std::int32_t l = 0; l < std::min(levels, block->levels); ++l) {
                const auto *from = block->at(l), *goods = from + 8 + block->width * 8;
                auto* to = fresh->at(l);
                std::memcpy(to, from, 8 + block->width * 8);
                std::memcpy(to + 8 + width * 8, goods, block->width);
                to[8 + width * 9] = goods[block->width];
            }
            table.allocator->release(block);
        }
        table.entries = block = fresh;
        table.longest = 0;
    }
    auto* record = block->at(level);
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
    if (!block || level < 0 || level >= block->levels || !(block->known[level >> 6] >> (level & 63) & 1)) return -1;
    const auto* record = block->at(level);
    const auto* goods = record + 8 + block->width * std::size_t{8};
    for (int i = 0; i < goods[block->width]; ++i) add(goods[i], read<std::int64_t>(record, 8 + i * std::size_t{8}));
    return read<std::int64_t>(record, 0);
}

} // namespace v3mac::food_info
