#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

// Scripts ask for `any_neighbouring_state` of a country or a state all the time (is this movement strong
// next door?). The game walks over every province behind the border each time and looks up its state.
// The list only changes when a province changes hands or a border is worked out anew, so it is kept.
namespace v3mac::neighbours {
namespace {

struct Object { std::uint16_t type, unused; std::uint32_t padding; std::uint64_t id; };  // CScopeObjectReference
struct List { Object* items; std::int32_t capacity, count; };                            // CPdxArray
using Build = void (*)(const void* builder, List& list, const void* const* scopes);
using OnState = void (*)(void* state);
using OnProvince = void (*)(void* province, void* state);
using OnNetwork = void (*)(void* manager);
using Country = const void* (*)(const Object& object);
using GameState = const void* (*)();
void *build_at, *border_at, *province_at, *network_at, *country_at, *game_state_at;
Build native;
OnState native_border;
OnProvince native_province;
OnNetwork native_network;
constexpr std::uint16_t kCountry = 5;

std::atomic<std::uint64_t> serial{1};  // of all that the lists depend on
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, repeats, no_room, busy, borders, provinces, checked, mismatched;
Split split;

struct alignas(64) Kept {
    std::atomic<std::int32_t> readers{0};  // far below 0: being written
    std::uint64_t key = 0, serial = 0;
    const void* game = nullptr;
    std::vector<std::int32_t> states;  // that the country had
    std::vector<Object> found;
};
constexpr std::int32_t kWriting = -(1 << 20);
constexpr std::size_t kKept = std::size_t{1} << 13;
std::unique_ptr<Kept[]> kept;

// The states of a country. A state list is all that matters of it besides provinces and borders.
struct States {
    const std::int32_t* items = nullptr;
    std::size_t count = 0;
    explicit States(const Object& scope) {
        if (scope.type != kCountry) return;
        const void* country = reinterpret_cast<Country>(country_at)(scope);
        items = read<const std::int32_t*>(country, 0xd10);
        count = static_cast<std::size_t>(std::max(read<std::int32_t>(country, 0xd1c), 0));
    }
    bool same(const std::vector<std::int32_t>& before) const {
        return count == before.size() && (!count || !std::memcmp(items, before.data(), count * sizeof *items));
    }
};

void count_one(std::atomic<std::uint64_t>& counter) {
    if (counting()) counter.fetch_add(1, std::memory_order_relaxed);
}

bool ours(const void* builder, List& list, const void* const* scopes) {
    const auto scope = read<Object>(scopes[0], 0);
    if (list.count) return native(builder, list, scopes), false;
    const auto key = std::uint64_t{scope.type} << 48 ^ scope.id;
    const auto now = serial.load(std::memory_order_acquire);
    const auto* game = reinterpret_cast<GameState>(game_state_at)();
    const States states(scope);
    auto& place = kept[(key * 0x9e3779b97f4a7c15) >> 51];
    if (place.readers.fetch_add(1, std::memory_order_acquire) >= 0) {
        if (place.key == key && place.serial == now && place.game == game && states.same(place.states)) {
            const auto count = static_cast<std::int32_t>(place.found.size());
            const bool room = count <= list.capacity;
            if (room && count) std::memcpy(static_cast<void*>(list.items), place.found.data(), place.found.size() * sizeof(Object)), list.count = count;
            place.readers.fetch_sub(1, std::memory_order_release);
            if (room) return count_one(repeats), true;
            count_one(no_room);
            return native(builder, list, scopes), false;
        }
    } else {
        count_one(busy);
    }
    place.readers.fetch_sub(1, std::memory_order_release);
    native(builder, list, scopes);
    if (std::int32_t none = 0; place.readers.compare_exchange_strong(none, kWriting, std::memory_order_acquire)) {
        place.key = key, place.serial = now, place.game = game;
        place.states.assign(states.items, states.items + states.count);
        place.found.assign(list.items, list.items + list.count);
        place.readers.fetch_sub(kWriting, std::memory_order_release);
    }
    return false;
}

void on_build(const void* builder, List& list, const void* const* scopes) {
    if (Split::on()) return split.run(1, [&] { native(builder, list, scopes); }, [&] { ours(builder, list, scopes); });
    const bool remembered = ours(builder, list, scopes);
    if (!counting()) return;
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!remembered || !shadow || turn % shadow) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    const std::vector<Object> mine(list.items, list.items + list.count);
    list.count = 0;
    native(builder, list, scopes);
    const auto same = [](const Object& a, const Object& b) { return a.type == b.type && a.unused == b.unused && a.id == b.id; };
    if (!std::equal(mine.begin(), mine.end(), list.items, list.items + list.count, same) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("neighbours MISMATCH: scope %u %llu: %zu states, native %d", read<std::uint16_t>(scopes[0], 0), read<std::uint64_t>(scopes[0], 8), mine.size(), list.count);
}

void on_border(void* state) {
    native_border(state);
    serial.fetch_add(1, std::memory_order_release);
    count_one(borders);
}

void on_province(void* province, void* state) {
    native_province(province, state);
    serial.fetch_add(1, std::memory_order_release);
    count_one(provinces);
}

void on_network(void* manager) {  // once a game has been loaded
    native_network(manager);
    serial.fetch_add(1, std::memory_order_release);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    kept = std::make_unique<Kept[]>(kKept);
    symbols.push_back({"__ZNK29CNeighbouringStateListBuilder12BuildIDArrayER9CPdxArrayI21CScopeObjectReferenceiERK19SJominiScriptScopes", &build_at});
    symbols.push_back({"__ZN6CState17RecalcAdjacenciesEv", &border_at});
    symbols.push_back({"__ZN9CProvince8SetStateEP6CState", &province_at});
    symbols.push_back({"__ZN14NTravelNetwork8CManager11RecalcCacheEv", &network_at});
    symbols.push_back({"__ZN12NJominiScope9GetObjectI8CCountryEERKT_RK21CScopeObjectReference", &country_at});
    symbols.push_back({"__Z24LogicGetCurrentGameStatev", &game_state_at});
    hooks.push_back({&build_at, reinterpret_cast<void*>(on_build), reinterpret_cast<void**>(&native)});
    hooks.push_back({&border_at, reinterpret_cast<void*>(on_border), reinterpret_cast<void**>(&native_border)});
    hooks.push_back({&province_at, reinterpret_cast<void*>(on_province), reinterpret_cast<void**>(&native_province)});
    hooks.push_back({&network_at, reinterpret_cast<void*>(on_network), reinterpret_cast<void**>(&native_network)});
}

void report() {
    log("neighbours calls=%llu repeats=%llu, no room %llu, busy %llu, borders redone %llu, provinces moved %llu, checked=%llu mismatched=%llu", calls.load(), repeats.load(), no_room.load(), busy.load(), borders.load(), provinces.load(), checked.load(), mismatched.load());
    split.report("neighbours");
}

} // namespace v3mac::neighbours
