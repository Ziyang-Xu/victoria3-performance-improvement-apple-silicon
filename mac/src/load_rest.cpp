#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <unistd.h>

// While the game starts or loads a save, the main thread has no pictures to make. It goes round its loop
// millions of times, asking for the time and for work, and so keeps one of the four fast cores from the
// threads that load. Here it rests for a moment whenever a round had nothing to do.
namespace v3mac::load_rest {
namespace {

using Update = void (*)(const void* runner, double seconds);
void* update_at;
Update native_update;
std::atomic<std::uint64_t> rests;

void on_update(const void* runner, double seconds) {
    const auto* const stage = read<const void*>(runner, 0xc0);
    const auto* const transition = read<const void*>(runner, 0xc8);
    if (stage && (!transition || read<std::uint8_t>(transition, 0x110) == 1)) return native_update(runner, seconds);
    if (counting()) rests.fetch_add(1, std::memory_order_relaxed);
    usleep(200);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    symbols.push_back({"__ZN10CPdxRunner14RunUpdateGraphEd", &update_at});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native_update)});
}

void report() { log("load_rest rests=%llu", rests.load()); }

} // namespace v3mac::load_rest
