#include "features.hpp"
#include "runtime.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sys/mman.h>

// Opt-in, for tests only: V3PERF_HEAP=FILE. The game's allocator (mimalloc) hands out blocks of one
// size from pages of 64 KB and more. This remembers the call stack that made it take each page and
// writes the pages still in use to FILE, which is a profile of the heap by origin: a page holds what
// that call allocated and later blocks of the same size and thread.
namespace v3mac::heap_census {
namespace {

using Take = void* (*)(void*, std::size_t, void*, void*, void*);
using Release = void (*)(void*, bool, void*);
Take take_at, native_take;
Release release_at, native_release;

constexpr std::size_t slots = 1 << 19, depth = 30;
struct Slot { void* page; std::uint64_t bytes, block; std::uintptr_t stack[depth]; };  // page: 1 after a release
Slot* table;  // open addressing, taken from the system so that this never allocates
std::size_t lost;
pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
void* const gone = reinterpret_cast<void*>(1);

std::size_t place(const void* page) { return (reinterpret_cast<std::uintptr_t>(page) >> 4) * 0x9e3779b97f4a7c15ull >> 45; }
static_assert(slots == std::size_t{1} << (64 - 45));

[[gnu::noinline]] void walk(std::uintptr_t (&stack)[depth]) {
    auto frame = static_cast<const std::uintptr_t*>(__builtin_frame_address(0));
    const auto top = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
    std::size_t n = 0;
    while (n < depth && reinterpret_cast<std::uintptr_t>(frame) + 16 < top) {
        const auto address = (frame[1] & 0x7fffffffffff) - at<std::uintptr_t>(0);
        if (address - 0x1055a0000 > 0x20000) stack[n++] = address;  // not the allocator itself
        const auto next = reinterpret_cast<const std::uintptr_t*>(frame[0]);
        if (next <= frame) break;
        frame = next;
    }
    while (n < depth) stack[n++] = 0;
}

void* on_take(void* heap, std::size_t block, void* a, void* b, void* c) {
    void* const page = native_take(heap, block, a, b, c);
    if (!page || !table) return page;
    std::uintptr_t stack[depth];
    walk(stack);
    pthread_mutex_lock(&mutex);
    std::size_t i = place(page), tries = 0;
    while (table[i].page > gone && table[i].page != page && ++tries < 4096) i = (i + 1) % slots;
    if (tries == 4096) ++lost;
    else {
        table[i] = {page, *static_cast<const std::uint32_t*>(page) * std::uint64_t{65536}, block, {}};
        std::memcpy(table[i].stack, stack, sizeof(stack));
    }
    pthread_mutex_unlock(&mutex);
    return page;
}

void on_release(void* page, bool force, void* a) {
    if (table) {
        pthread_mutex_lock(&mutex);
        for (std::size_t i = place(page), tries = 0; table[i].page && tries < 4096; i = (i + 1) % slots, ++tries)
            if (table[i].page == page) { table[i].page = gone; break; }
        pthread_mutex_unlock(&mutex);
    }
    native_release(page, force, a);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    symbols.push_back({"__mi_segment_page_alloc", reinterpret_cast<void**>(&take_at)});
    symbols.push_back({"__mi_segment_page_free", reinterpret_cast<void**>(&release_at)});
    hooks.push_back({&take_at, reinterpret_cast<void*>(on_take), reinterpret_cast<void**>(&native_take)});
    hooks.push_back({&release_at, reinterpret_cast<void*>(on_release), reinterpret_cast<void**>(&native_release)});
}

void start() {
    void* const memory = mmap(nullptr, slots * sizeof(Slot), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (memory != MAP_FAILED) table = static_cast<Slot*>(memory);
}

void report() {
    std::FILE* file = std::fopen(std::getenv("V3PERF_HEAP"), "w");
    if (!file) return log("heap_census: cannot write (%s)", std::strerror(errno));
    std::uint64_t bytes = 0, pages = 0;
    for (std::size_t i = 0; table && i < slots; ++i) {
        pthread_mutex_lock(&mutex);
        const Slot slot = table[i];
        pthread_mutex_unlock(&mutex);
        if (slot.page <= gone) continue;
        bytes += slot.bytes, ++pages;
        std::fprintf(file, "%llu %llu", slot.bytes, slot.block);
        for (const auto address : slot.stack)
            if (address) std::fprintf(file, " %lx", address);
        std::fputc('\n', file);
    }
    std::fclose(file);
    log("heap_census pages=%llu MB=%llu lost=%zu", pages, bytes >> 20, lost);
}

} // namespace v3mac::heap_census
