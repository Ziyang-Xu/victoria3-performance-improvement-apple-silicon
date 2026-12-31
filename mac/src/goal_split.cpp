#include "features.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

// Every country keeps an opinion of every other one: how much of a threat it is, whether to befriend or
// to antagonise it. The game updates them country by country on all threads. A great power knows many
// more countries than the rest, and in the end everybody waits for the thread that has one.
//
// Each opinion depends on nothing but itself. The game's own function walks the table of one country and
// takes only the place and the length of the table from it, so it is handed a piece of the table at a
// time, and any thread may take the next piece.
namespace v3mac::goal_split {
namespace {

using Update = void (*)(void* ai);
void* update_at;
Update native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, divided, pieces, goals, turned, checked, mismatched;

constexpr std::size_t kTable = 0x98, kMask = 0xa4, kReach = 0xa8;  // of the AI: a robin hood table
constexpr std::size_t kEntry = 0x100, kUsed = 4;
constexpr std::size_t kAttitude = 0xe8;
constexpr int kPiece = 6, kWorthwhile = 18;  // goals

struct Table {
    char* entries;
    std::int32_t end;  // the entry behind the last one is marked as used and ends every walk
};
Table table_of(const void* ai) {
    return {read<char*>(ai, kTable), read<std::int32_t>(ai, kMask) + read<std::uint8_t>(ai, kReach) + 1};
}
bool used(const Table& table, std::int32_t i) { return table.entries[static_cast<std::size_t>(i) * kEntry + kUsed]; }

// All the function reads from an AI. The rest is poisoned: a wrong guess would crash at once.
struct Piece {
    alignas(8) unsigned char bytes[0xb0];
    Piece(const Table& table, std::int32_t from, std::int32_t to) {
        std::memset(bytes, 0xfd, sizeof bytes);
        write(kTable, table.entries + static_cast<std::size_t>(from) * kEntry);
        write(kMask, to - from - 1);
        write(kReach, std::uint8_t{0});
    }
    template<class T> void write(std::size_t offset, T value) { std::memcpy(bytes + offset, &value, sizeof value); }
};

void in_pieces(const Table& table, const std::vector<std::int32_t>& first) {  // first entry of each piece, and the end
    parallel::loop(static_cast<int>(first.size()) - 1, parallel::Grain::single, [&](int i) {
        const auto n = static_cast<std::size_t>(i);
        Piece piece(table, first[n], first[n + 1]);
        native(&piece);
    });
}

// Everything but the lists of reasons, which are new objects every time: of those, how many there are.
struct Opinion {
    char bytes[kEntry];
    explicit Opinion(const char* entry) {
        std::memcpy(bytes, entry, kEntry);
        for (const std::size_t list : {0x50, 0x78, 0xa0}) std::memset(bytes + list, 0, 12);
    }
};
// The scores of an update depend on the attitude before it, so the game starts from the same state.
void check(void* ai, const Table& table, const std::vector<Opinion>& before) {
    std::vector<Opinion> ours;
    for (std::int32_t i = 0; i < table.end; ++i) if (used(table, i)) {
        auto* const entry = table.entries + static_cast<std::size_t>(i) * kEntry;
        const auto& old = before[ours.size()];
        ours.emplace_back(entry);
        if (read<std::int32_t>(old.bytes, kAttitude) != read<std::int32_t>(entry, kAttitude)) turned.fetch_add(1, std::memory_order_relaxed);
        for (const auto [from, size] : {std::pair{0x30, 0x20}, {0x70, 8}, {0x98, 8}, {0xe0, 0x10}}) std::memcpy(entry + from, old.bytes + from, static_cast<std::size_t>(size));
    }
    native(ai);
    std::size_t n = 0;
    for (std::int32_t i = 0; i < table.end; ++i) {
        if (!used(table, i)) continue;
        const Opinion theirs(table.entries + static_cast<std::size_t>(i) * kEntry);
        const auto& mine = ours[n++];
        checked.fetch_add(1, std::memory_order_relaxed);
        if (!std::memcmp(mine.bytes, theirs.bytes, kEntry)) continue;
        if (mismatched.fetch_add(1, std::memory_order_relaxed) >= 20) continue;
        std::size_t at = 0;
        while (mine.bytes[at] == theirs.bytes[at]) ++at;
        log("goal_split MISMATCH: entry %d of %d, byte 0x%zx: %02x, native %02x", i, table.end, at, mine.bytes[at] & 255, theirs.bytes[at] & 255);
    }
}

void on_update(void* ai) {
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    if (multiplayer()) return native(ai);
    const auto table = table_of(ai);
    if (table.end < kWorthwhile) return native(ai);
    std::vector<std::int32_t> first;
    int count = 0;
    for (std::int32_t i = 0; i < table.end; ++i) if (used(table, i) && count++ % kPiece == 0) first.push_back(i);
    if (count < kWorthwhile || !used(table, table.end)) return native(ai);
    first.push_back(table.end);
    std::vector<Opinion> before;
    if (shadow) for (std::int32_t i = 0; i < table.end; ++i) if (used(table, i)) before.emplace_back(table.entries + static_cast<std::size_t>(i) * kEntry);
    in_pieces(table, first);
    if (!counting()) return;
    divided.fetch_add(1, std::memory_order_relaxed);
    pieces.fetch_add(first.size() - 1, std::memory_order_relaxed);
    const auto turn = goals.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
    if (shadow && turn / shadow != (turn + static_cast<std::uint64_t>(count)) / shadow) check(ai, table, before);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    parallel::collect(symbols);
    symbols.push_back({"__ZN10CCountryAI29UpdateCountryGoalsAdjustmentsEv", &update_at});
    hooks.push_back({&update_at, reinterpret_cast<void*>(on_update), reinterpret_cast<void**>(&native)});
}

void report() {
    log("goal_split countries=%llu divided=%llu into pieces=%llu goals=%llu, checked=%llu (attitude changed %llu) mismatched=%llu", calls.load(), divided.load(), pieces.load(), goals.load(), checked.load(), turned.load(), mismatched.load());
}

} // namespace v3mac::goal_split
