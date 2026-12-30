#include "features.hpp"
#include "objects.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <memory>

// "Does this country have that journal entry?" is one of the most common questions of the scripts,
// above all with mods. The game answers it by looking up every entry the country has, one after the
// other, all over memory. With large mods there are hundreds. Here each thread keeps a table of the
// kinds of entries of the countries it is asked about. The game adds new entries at the end of a list
// and keeps the order when it removes one, so a list with the same length and the same last entry is
// the same list.
namespace v3mac::journal_find {
namespace {

using Find = std::uint32_t (*)(const void* manager, const void* country, const void* type);
void* find_at;
void* create_at;
Find native_find;
void (*native_create)(void* manager);

constexpr std::uint32_t kNone = 0xffffffff;
constexpr std::size_t kLists = 128;

struct List {  // the entries of a country and where each kind of entry is among them
    struct Slot { std::uint32_t kind, place; };  // place 0: empty
    const void* manager = nullptr;
    std::uint32_t game = 0, owner = kNone, count = 0, last = kNone, mask = 0;
    std::unique_ptr<Slot[]> slots;

    Slot& slot(std::uint32_t kind) const {
        for (auto i = kind * 0x9e3779b1u >> 7;; ++i)
            if (auto& s = slots[i & mask]; !s.place || s.kind == kind) return s;
    }
    void clear(std::size_t entries) {
        const auto size = std::bit_ceil(entries * 2 + 1);
        if (mask + 1 < size || !slots) slots.reset(new Slot[size]()), mask = static_cast<std::uint32_t>(size - 1);
        else std::fill_n(slots.get(), mask + 1, Slot{});
    }
};
thread_local std::unique_ptr<List[]> lists;
std::atomic<std::uint32_t> game{1};  // another one is loaded: numbers mean other entries

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, built, declined, checked, mismatched;
Split split;

// Types live as long as the game runs; part of the address tells them apart, and an entry that seems
// to fit is looked at again.
std::uint32_t kind(const void* type) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(type) >> 4); }

struct Ids { const std::uint32_t* data; std::int32_t count; std::uint32_t owner = kNone; };

// CJournalEntryManager: the entries of the whole world, and a map from the country to its own.
Ids entries_of(const void* manager, const void* country, const void* type) {
    const auto context = read<std::uint8_t>(type, 0x51) == 1 ? read<std::uint8_t>(type, 0x50) : read<std::uint8_t>(read<const void*>(type, 0x48), 0x58);
    if (!context) return {read<const std::uint32_t*>(manager, 0x98), read<std::int32_t>(manager, 0xa4)};
    if (context != 1) return {nullptr, 0};
    const auto id = read<std::uint32_t>(country, 0x18);
    std::uint32_t hash = 0x811c9dc5;
    for (int shift = 0; shift < 32; shift += 8) hash = (hash ^ (id >> shift & 0xff)) * 0x1000193;
    constexpr std::size_t kSlot = 0x28;  // +4 distance, +8 country, +0x10 list
    const auto* slot = read<const std::uint8_t*>(manager, 0x78) + (hash & read<std::uint32_t>(manager, 0x84)) * kSlot;
    for (std::uint8_t distance = 1; slot[4] >= distance && distance; ++distance, slot += kSlot)
        if (read<std::uint32_t>(slot, 8) == id) return slot[4] == 0xff ? Ids{nullptr, 0} : Ids{read<const std::uint32_t*>(slot, 0x10), read<std::int32_t>(slot, 0x1c), id};
    return {nullptr, 0};
}

// False if only the game can do it.
bool find(const void* manager, const void* country, const void* type, std::uint32_t& result) {
    const auto ids = entries_of(manager, country, type);
    result = kNone;
    if (ids.count < 1) return true;
    if (!lists) lists.reset(new List[kLists]);
    const auto count = static_cast<std::uint32_t>(ids.count);
    const auto last = ids.data[count - 1];
    auto& list = lists[ids.owner % kLists];
    const auto now = game.load(std::memory_order_acquire);
    const Objects entries(Objects::kJournalEntries);
    if (list.count != count || list.last != last || list.owner != ids.owner || list.game != now || list.manager != manager) {
        if (counting()) built.fetch_add(1, std::memory_order_relaxed);
        list.game = now, list.manager = manager, list.owner = ids.owner, list.count = count, list.last = last;
        list.clear(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const void* entry = entries.get(ids.data[i]);
            if (!entry) continue;
            const auto wanted = kind(read<const void*>(entry, 0x18));
            if (auto& slot = list.slot(wanted); !slot.place) slot = {wanted, i + 1};  // the first of its kind
        }
    }
    const auto place = list.slot(kind(type)).place;
    if (!place) return true;
    const auto id = ids.data[place - 1];
    const void* entry = entries.get(id);
    if (!entry || read<const void*>(entry, 0x18) != type) return false;
    result = id;
    return true;
}

std::uint32_t on_find(const void* manager, const void* country, const void* type) {
    std::uint32_t result;
    if (!counting()) [[likely]] return find(manager, country, type, result) ? result : native_find(manager, country, type);
    const auto n = calls.fetch_add(1, std::memory_order_relaxed);
    const auto replacement = [&] {
        if (find(manager, country, type, result)) return;
        declined.fetch_add(1, std::memory_order_relaxed);
        result = native_find(manager, country, type);
    };
    if (Split::on()) {
        split.run(1, [&] { result = native_find(manager, country, type); }, replacement);
        return result;
    }
    replacement();
    if (shadow && n % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native_find(manager, country, type); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("journal_find MISMATCH native=%x ours=%x", expected, result);
    }
    return result;
}

void on_create(void* manager) {
    native_create(manager);
    game.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK20CJournalEntryManager15GetJournalEntryERK8CCountryPK17CJournalEntryType", &find_at});
    symbols.push_back({"__ZN20CJournalEntryManagerC2Ev", &create_at});
    hooks.push_back({&find_at, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native_find)});
    hooks.push_back({&create_at, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
}

void report() {
    log("journal_find calls=%llu built=%llu declined=%llu checked=%llu mismatched=%llu", calls.load(), built.load(), declined.load(), checked.load(), mismatched.load());
    split.report("journal_find");
}

} // namespace v3mac::journal_find
