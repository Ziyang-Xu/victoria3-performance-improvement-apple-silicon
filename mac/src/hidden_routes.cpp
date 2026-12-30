#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>

// The map shows the way of an army or fleet only for formations of the player's own country. A new
// way of another country's formation is therefore not set up at all. But when a formation that is
// already on its way turns elsewhere, the game sets the new way up for everybody: ships, soldiers,
// arrows bent over the terrain, all of them hidden, in one task that the main thread waits for while
// it holds the world lock. Hidden ways stay empty here as well; the game sets a way up when it shows it.
namespace v3mac::hidden_routes {
namespace {

using Setup = void (*)(void* route);
Setup native_setup;
constexpr std::size_t kVisible = 0x28;  // CMilitaryFormationRoute

std::atomic<std::uint64_t> shown, skipped;
Split split;

void on_setup(void* route) {
    const bool hidden = !read<std::uint8_t>(route, kVisible);
    if (counting()) (hidden ? skipped : shown).fetch_add(1, std::memory_order_relaxed);
    if (!hidden) return native_setup(route);
    if (Split::on()) split.run(1, [&] { native_setup(route); }, [] {});
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    static void* target;
    symbols.push_back({"__ZN23CMilitaryFormationRoute5SetupEv", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_setup), reinterpret_cast<void**>(&native_setup)});
}

void report() {
    log("hidden_routes shown=%llu skipped=%llu", shown.load(), skipped.load());
    split.report("hidden_routes");
}

} // namespace v3mac::hidden_routes
