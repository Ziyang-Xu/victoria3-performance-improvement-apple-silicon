#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>

// While the interface is brought up to date for a picture, it holds the world lock and the simulation
// waits. Two answers it asks for again and again in that time are only numbers:
//  - The armies on the map are sorted by their active units, and every comparison goes through all
//    units of both armies. The world stands still, so one count per army and picture is enough.
//  - To show how many ships a fleet has, the game builds the list that the fleet window shows, sorted
//    by type, armour and name. Here the ships are counted.
namespace v3mac::gui_counts {
namespace {

using Update = void (*)(void* handler);
using Count = int (*)(const void* formation, const void* filter);
using Ships = int (*)(const void* data);
Update native_update;
Count native_count;
Ships native_ships;
const void* (*lookup_formation)(const void* ref);
const void* (*lookup_ship)(const void* ref);
const void* (*type_of)(const void* ship);

struct Known {
    std::uint64_t picture;
    const void* formation;
    const void* unit_type;
    std::uint64_t rest;
    int kind, count;
};
constexpr std::size_t kKnown = 1024;  // direct mapped; a collision only counts again
Known known[kKnown];                  // interface thread only
std::uint64_t picture = 0;
thread_local bool open = false;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> hits, misses, fleets, checked, mismatched;

void compare(const char* what, int expected, int ours) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (expected != ours && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("gui_counts MISMATCH %s native=%d ours=%d", what, expected, ours);
}

void on_update(void* handler) {
    if (open) return native_update(handler);
    ++picture;
    open = true;
    native_update(handler);
    open = false;
}

int on_count(const void* formation, const void* filter) {
    if (!open) return native_count(formation, filter);
    const Known ask{picture, formation, read<const void*>(filter, 8), read<std::uint64_t>(filter, 0x10), read<int>(filter, 0), 0};
    const auto hash = (reinterpret_cast<std::uintptr_t>(formation) ^ static_cast<unsigned>(ask.kind) ^ reinterpret_cast<std::uintptr_t>(ask.unit_type) << 7 ^ ask.rest << 1) * 0x9e3779b97f4a7c15u;
    auto& k = known[hash >> 54];
    if (k.picture == ask.picture && k.formation == ask.formation && k.unit_type == ask.unit_type && k.rest == ask.rest && k.kind == ask.kind) {
        if (counting()) hits.fetch_add(1, std::memory_order_relaxed);
        if (shadow) compare("units", native_count(formation, filter), k.count);
        return k.count;
    }
    if (counting()) misses.fetch_add(1, std::memory_order_relaxed);
    k = ask;
    return k.count = native_count(formation, filter);
}

int on_ships(const void* data) {
    const void* formation = lookup_formation(static_cast<const char*>(data) + 0xc);
    if (!read<bool (*)(const void*)>(read<const void*>(formation, 0), 0x10)(formation)) return native_ships(data);
    const auto* ids = read<const std::uint32_t*>(formation, 0x68);
    int count = 0;
    for (std::int32_t i = 0, n = read<std::int32_t>(formation, 0x74); i < n; ++i)
        count += read<std::uint8_t>(read<const void*>(type_of(lookup_ship(ids + i)), 0x50), 0x7c) != 0;
    if (counting()) fleets.fetch_add(1, std::memory_order_relaxed);
    if (shadow) compare("ships", native_ships(data), count);
    return count;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* targets[3];
    auto hook = [&, i = 0](const char* name, auto* replacement, auto& native) mutable {
        symbols.push_back({name, &targets[i]});
        hooks.push_back({&targets[i++], reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    symbols.push_back({"__ZNK7TPdxRefI18CMilitaryFormationE6LookupEv", reinterpret_cast<void**>(&lookup_formation)});
    symbols.push_back({"__ZNK7TPdxRefI5CShipE6LookupEv", reinterpret_cast<void**>(&lookup_ship)});
    symbols.push_back({"__ZNK5CShip7GetTypeEv", reinterpret_cast<void**>(&type_of)});
    hook("__ZN23CIngameInterfaceHandler6UpdateEv", on_update, native_update);
    hook("__ZNK18CMilitaryFormation16CountActiveUnitsERK16SUnitCountFilter", on_count, native_count);
    hook("__ZNK22CDataMilitaryFormation11GetNumShipsEv", on_ships, native_ships);
}

void report() {
    log("gui_counts units known=%llu counted=%llu fleets=%llu checked=%llu mismatched=%llu", hits.load(), misses.load(), fleets.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::gui_counts
