#pragma once
#include "goods_pool.hpp"
#include "slab.hpp"
#include <algorithm>
#include <cstring>

// Puts the arrays of the goods pools that are used every week close together.
namespace v3mac::need_pack {

using goods_pool::Allocator;
using goods_pool::Pool;

extern Slab* slab;       // null while this is off
extern Allocator* heap;  // of the game
extern Allocator* ours;  // gives memory from the game's heap, but also takes back pieces of the slab

// For `count` things, moved to a new place with room for `room`.
template<class T>
void move(T*& data, std::int32_t& capacity, std::int32_t count, std::int32_t room, Allocator*& allocator, void* to, Allocator* owner) {
    std::memcpy(to, static_cast<const void*>(data), count * sizeof(T));
    allocator->release(data);
    data = static_cast<T*>(to);
    capacity = room;
    allocator = owner;
}

template<class T>
int pack(T*& data, std::int32_t& capacity, std::int32_t count, std::int32_t room, Allocator*& allocator, Slab::Cursor& cursor) {
    if (!data || count <= 0 || count > room || (allocator != heap && allocator != ours)) return 0;
    if (slab->has(data) && !slab->sparse(data, cursor)) return 0;
    void* const to = slab->allocate(room * sizeof(T), cursor);
    if (!to) return 0;
    move(data, capacity, count, room, allocator, to, ours);
    return 1;
}

template<class T>
int unpack(T*& data, std::int32_t& capacity, std::int32_t count, Allocator*& allocator) {
    if (!data || !slab->has(data)) return 0;
    move(data, capacity, std::clamp(count, 0, capacity), capacity, allocator, heap->allocate(capacity * sizeof(T), 8), heap);
    return 1;
}

// For a pool that has just been filled. Returns how many of its arrays moved.
inline int pack(Pool& pool, Slab::Cursor& cursor) {
    const auto kinds = std::min(pool.prestige_capacity, (pool.prestige_count + 1) & ~1);
    return pack(pool.amounts, pool.capacity, pool.count, pool.capacity, pool.allocator, cursor) +
           pack(pool.prestige, pool.prestige_capacity, pool.prestige_count, kinds, pool.prestige_allocator, cursor);
}
// For one that is no longer filled.
inline int unpack(Pool& pool) {
    return unpack(pool.amounts, pool.capacity, pool.count, pool.allocator) +
           unpack(pool.prestige, pool.prestige_capacity, pool.prestige_count, pool.prestige_allocator);
}

void filled(Pool& pool);
void idle(Pool& pool);

} // namespace v3mac::need_pack
