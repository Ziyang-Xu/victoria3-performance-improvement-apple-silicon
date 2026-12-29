#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <utility>

// The top bar shows how much ship construction is in use. For every convoy in the queue the game
// asks how many points the country has left for convoys, which goes through all ships of the
// country again. The answer is the same for the whole queue: the interface holds the world lock,
// and the function that fills in the figures writes to its own object only.
namespace v3mac::ship_usage {
namespace {

using Update = void (*)(const void* queue);
using Points = std::int64_t (*)(const void* country);
void *update_at, *points_at;
Update native_update;
Points native_points;

struct Memo { const void* country; std::int64_t points; };
thread_local Memo* memo = nullptr;  // set while one queue is being filled in
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> updates, computed, reused, checked, mismatched;
Split split;

void remembered(const void* queue) {
    Memo own{};
    auto* outer = std::exchange(memo, &own);
    native_update(queue);
    memo = outer;
}

void on_update(const void* queue) {
    if (multiplayer()) return native_update(queue);
    if (!counting()) return remembered(queue);
    updates.fetch_add(1, std::memory_order_relaxed);
    if (Split::on()) return split.run(1, [&] { native_update(queue); }, [&] { remembered(queue); });
    remembered(queue);
}

std::int64_t on_points(const void* country) {
    auto* known = memo;
    if (!known) return native_points(country);
    if (known->country != country) {
        known->points = native_points(country);
        known->country = country;
        if (counting()) computed.fetch_add(1, std::memory_order_relaxed);
        return known->points;
    }
    if (counting()) {
        const auto turn = reused.fetch_add(1, std::memory_order_relaxed);
        if (shadow && turn % shadow == 0) {
            checked.fetch_add(1, std::memory_order_relaxed);
            const auto expected = native_points(country);
            if (expected != known->points && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("ship_usage MISMATCH %lld instead of %lld", known->points, expected);
        }
    }
    return known->points;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK26CDataShipConstructionQueue27UpdateConstructionsProgressEv", &update_at});
    symbols.push_back({"__ZN6NShips48CalcConstructionPointsAvailableForNewSupplyShipsERK8CCountry", &points_at});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native_update)});
    hooks.push_back({&points_at, reinterpret_cast<void*>(on_points), reinterpret_cast<void**>(&native_points)});
}

void report() {
    log("ship_usage updates=%llu computed=%llu reused=%llu checked=%llu mismatched=%llu", updates.load(), computed.load(),
        reused.load(), checked.load(), mismatched.load());
    split.report("ship_usage");
}

} // namespace v3mac::ship_usage
