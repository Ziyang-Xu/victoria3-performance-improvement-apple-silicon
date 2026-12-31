#include "need_pack.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include <atomic>

// For each culture of each state there are 99 pools with what a pop of that wealth buys. All are filled
// when a game is loaded, then every week those that have pops: about one in eight. Their arrays are
// spread over all the memory that was needed for the 99, and macOS, short of memory, compresses it from
// one week to the next. food_info calls this for each pool.
namespace v3mac::need_pack {

Slab* slab = nullptr;
Allocator *heap = nullptr, *ours = nullptr;

namespace {
std::atomic<std::uint64_t> packed, unpacked;

// Laid out like the allocators of the game: two destructors, allocate, release, and a question about
// its kind, to which the heap says no.
struct Methods {
    static void none(void*) {}
    static void* allocate(void*, std::size_t bytes, unsigned alignment) { return heap->allocate(bytes, alignment); }
    static void release(void*, void* pointer) { slab->has(pointer) ? slab->release(pointer) : heap->release(pointer); }
    static bool single_buffer(void*, void*) { return false; }
};
void* const methods[] = {reinterpret_cast<void*>(Methods::none), reinterpret_cast<void*>(Methods::none), reinterpret_cast<void*>(Methods::allocate),
                         reinterpret_cast<void*>(Methods::release), reinterpret_cast<void*>(Methods::single_buffer)};
struct { void* const* methods = need_pack::methods; } object;
} // namespace

void filled(Pool& pool) {
    static thread_local Slab::Cursor cursor;
    const auto moved = pack(pool, cursor);
    if (moved && counting()) packed.fetch_add(moved, std::memory_order_relaxed);
}

void idle(Pool& pool) {
    const auto moved = unpack(pool);
    if (moved && counting()) unpacked.fetch_add(moved, std::memory_order_relaxed);
}

void collect(std::vector<Symbol>&, std::vector<Hook>&) {
    heap = at<Allocator*>(0x106c96b60);
    ours = reinterpret_cast<Allocator*>(&object);
    static Slab all(std::size_t{4} << 30 >> 14);  // addresses for 4 GB
    slab = &all;
}

void report() {
    log("need_pack arrays packed=%llu unpacked=%llu pages=%zu free=%zu", packed.load(), unpacked.load(), slab->pages(), slab->free_pages());
}

} // namespace v3mac::need_pack
