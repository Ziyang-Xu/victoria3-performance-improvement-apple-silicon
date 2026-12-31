#include "../src/need_pack.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>
#include <thread>
#include <vector>

using namespace v3mac;
using namespace v3mac::need_pack;

namespace v3mac::need_pack {
Slab* slab;
Allocator *heap, *ours;
}

namespace {
std::atomic<int> failures = 0, live = 0;
void expect(bool ok, const char* what) {
    if (!ok && ++failures < 20) std::printf("FAILED: %s\n", what);
}

struct Heap {  // laid out like the game's: two destructors, allocate, release
    static void none(void*) {}
    static void* allocate(void*, std::size_t bytes, std::size_t) { return ++live, std::malloc(bytes); }
    static void release(void*, void* p) { expect(!slab->has(p), "the heap gets back only what is its own"), live -= p != nullptr, std::free(p); }
    static void release_any(void*, void* p) { slab->has(p) ? slab->release(p) : heap->release(p); }
};
void* const heap_table[] = {reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::allocate),
                            reinterpret_cast<void*>(Heap::release)};
void* const our_table[] = {reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::none), reinterpret_cast<void*>(Heap::allocate),
                           reinterpret_cast<void*>(Heap::release_any)};
struct { void* const* table = heap_table; } heap_object;
struct { void* const* table = our_table; } our_object;

constexpr int kGoods = 54;
struct Model {  // a pool, and what must be in it
    Pool pool;
    std::vector<std::int64_t> amounts, kinds;

    static Pool fresh() {
        Pool like;
        std::memset(static_cast<void*>(&like), 0, sizeof like);
        like.allocator = like.prestige_allocator = heap;
        return Pool::empty_like(like);
    }
    Model() : pool(fresh()) {}
    void fill(std::mt19937& random) {
        if (!pool.amounts) pool.amounts = static_cast<std::int64_t*>(pool.allocator->allocate(kGoods * 8, 8)), pool.capacity = kGoods;
        pool.count = kGoods;
        amounts.resize(kGoods);
        for (int i = 0; i < kGoods; ++i) pool.amounts[i] = amounts[i] = static_cast<std::int64_t>(random());
        const int n = random() % 12;
        if (n > pool.prestige_capacity) {  // as arrays of the game grow
            void* const more = pool.prestige_allocator->allocate(n * sizeof(goods_pool::Prestige), 8);
            pool.prestige_allocator->release(pool.prestige);
            pool.prestige = static_cast<goods_pool::Prestige*>(more);
            pool.prestige_capacity = n;
        }
        pool.prestige_count = n;
        kinds.resize(n);
        for (int i = 0; i < n; ++i) pool.prestige[i].good = static_cast<std::int16_t>(i), pool.prestige[i].amounts[2] = kinds[i] = static_cast<std::int64_t>(random());
    }
    bool right() const {
        for (std::size_t i = 0; i < amounts.size(); ++i)
            if (pool.amounts[i] != amounts[i]) return false;
        for (std::size_t i = 0; i < kinds.size(); ++i)
            if (pool.prestige[i].good != static_cast<std::int16_t>(i) || pool.prestige[i].amounts[2] != kinds[i]) return false;
        return pool.prestige_count == static_cast<std::int32_t>(kinds.size()) && pool.prestige_count <= pool.prestige_capacity;
    }
};
}

int main() {
    heap = reinterpret_cast<Allocator*>(&heap_object);
    ours = reinterpret_cast<Allocator*>(&our_object);
    Slab all(20000);
    slab = &all;

    // Every thread has its own caches, and frees those of another one in the end.
    constexpr int kThreads = 6, kCaches = 60, kLevels = 99;
    std::vector<std::vector<std::vector<Model>>> world(kThreads);
    std::atomic<int> packed = 0, moved_back = 0;
    const auto run = [&](auto&& work) {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) threads.emplace_back([&, t] { work(t); });
        for (auto& thread : threads) thread.join();
    };
    run([&](int t) {
        std::mt19937 random(t);
        Slab::Cursor cursor;
        auto& caches = world[t];
        caches.resize(kCaches);
        for (auto& cache : caches) {
            cache = std::vector<Model>(kLevels);
            for (auto& level : cache) level.fill(random);  // as when a game is loaded
        }
        std::vector<std::set<int>> last(kCaches);
        for (int week = 0; week < 40; ++week)
            for (int c = 0; c < kCaches; ++c) {
                if (random() % 40 == 0) caches[c] = std::vector<Model>(kLevels), last[c].clear();  // a culture went away
                std::set<int> now;
                for (int l = 0; l < kLevels; ++l)
                    if (l % 9 == c % 9 ? random() % 10 != 0 : random() % 60 == 0) now.insert(l);
                for (int l : last[c])
                    if (!now.contains(l)) moved_back += unpack(caches[c][l].pool);
                for (int l : now) {
                    caches[c][l].fill(random);
                    packed += pack(caches[c][l].pool, cursor);
                    expect(slab->has(caches[c][l].pool.amounts), "the amounts of a used level are packed");
                }
                last[c] = now;
                for (const auto& level : caches[c]) expect(level.amounts.empty() || level.right(), "a pool keeps what it has");
            }
    });
    expect(packed > 10000 && moved_back > 1000, "arrays moved both ways");
    std::size_t bytes = 0;
    std::set<std::uintptr_t> used;
    for (auto& caches : world)
        for (auto& cache : caches)
            for (auto& level : cache) {
                if (slab->has(level.pool.amounts)) bytes += level.pool.capacity * 8, used.insert(reinterpret_cast<std::uintptr_t>(level.pool.amounts) / Slab::kPage);
                if (slab->has(level.pool.prestige)) bytes += level.pool.prestige_capacity * 32, used.insert(reinterpret_cast<std::uintptr_t>(level.pool.prestige) / Slab::kPage);
            }
    expect(used.size() * Slab::kPage < bytes * 2 + kThreads * 2 * Slab::kPage, "pages stay at least half full");
    expect(slab->pages() < used.size() * 3 + kThreads * 4, "pages are used again");
    const auto pages = slab->pages();
    run([&](int t) { world[(t + 1) % kThreads].clear(); });
    expect(live == 0, "all memory of the heap was returned");
    expect(slab->pages() == pages && slab->free_pages() + kThreads >= pages, "all pages are free, but those that a thread was filling");
    Slab tiny(1);
    Slab::Cursor cursor;
    expect(tiny.allocate(Slab::kLargest, cursor) && !tiny.allocate(8, cursor) && !tiny.allocate(Slab::kLargest + 8, cursor), "no room gives null");
    if (failures) return std::printf("need_pack: %d failures\n", failures.load()), 1;
    std::printf("need_pack: ok, %d arrays packed, %zu pages for %zu KB\n", packed.load(), used.size(), bytes >> 10);
}
