#pragma once
// NPdxTransactions::CTransactionResource<unique_ptr<Database>>: one optional pointer per transaction
// level.
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::db_access {

// Set for good once a database is loaded again while the game runs, which only a developer does, or
// when the game quits. What has been learnt from a database is then no longer sure.
inline std::atomic<bool> databases_change{false};

inline constexpr std::int32_t kLevels = 16;
inline constexpr std::size_t kFirstLevel = 0x50, kLevel = 0x10;

// The place of the database pointer at this level, or null when the game has to create it first.
inline void* existing(void* resource, std::int32_t level) {
    if (static_cast<std::uint32_t>(level) >= static_cast<std::uint32_t>(kLevels)) return nullptr;
    char* place = static_cast<char*>(resource) + kFirstLevel + static_cast<std::size_t>(level) * kLevel;
    return read<std::uint8_t>(place, 8) & 1 ? place : nullptr;
}

// CGoodsDatabase: an array of goods. `locked` is nonzero while the database is being changed; the
// game then reports an error.
struct Goods {
    const void* self;
    bool usable() const { return self && read<std::uint32_t>(self, 0xf30) == 0; }
    std::int32_t count() const { return read<std::int32_t>(self, 0xbc); }
    const void* operator[](std::int32_t i) const { return read<const void* const*>(self, 0xb0)[i]; }
};

// Where one resource keeps the pointer to its database, as long as no other level is open.
struct alignas(16) Entry {
    std::atomic<const void*> resource;  // null: not known. Written last, read together with the place.
    std::atomic<void*> place;
};

// Written over the start of an accessor: x0 is the resource, `slow(resource, entry)` answers the rest.
using Code = std::array<std::uint32_t, 14>;
inline Code short_accessor(const Entry* entry, const void* slow) {
    const auto low = [](const void* p) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p)); };
    const auto high = [](const void* p) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p) >> 32); };
    return {
        0x58000148,  // ldr x8, entry
        0xa9402909,  // ldp x9, x10, [x8]
        0xeb00013f,  // cmp x9, x0
        0x54000061,  // b.ne slow
        0xaa0a03e0,  // mov x0, x10
        0xd65f03c0,  // ret
        0xaa0803e1,  // slow: mov x1, x8
        0x580000b0,  // ldr x16, slow
        0xd61f0200,  // br x16
        0xd503201f,  // nop
        low(entry), high(entry), low(slow), high(slow)};
}

// Whether two functions of `count` words do the same: all words alike, but for the addresses of
// texts, and calls that lead to the same place.
inline bool same_code(const std::uint32_t* a, const std::uint32_t* b, std::size_t count) {
    const auto target = [](const std::uint32_t* at) { return at + (static_cast<std::int32_t>(*at << 6) >> 6); };
    for (std::size_t i = 0; i < count; ++i) {
        const bool call = a[i] >> 26 == 0x25 && b[i] >> 26 == 0x25;
        const bool text = (a[i] & 0x9f000000) == 0x90000000 && (b[i] & 0x9f000000) == 0x90000000 && !((a[i] ^ b[i]) & 31);
        if (call ? target(a + i) != target(b + i) : !text && a[i] != b[i]) return false;
    }
    return true;
}

// A database for other features. Their collect() has to call want_goods().
class Database {
public:
    explicit constexpr Database(std::uintptr_t resource) : resource_(resource) {}
    const void* get() {  // null when only the game can tell
        void* place = place_.load(std::memory_order_acquire);
        if (!place || multiplayer()) [[unlikely]] place = find();
        return place ? read<const void*>(place, 0) : nullptr;
    }

private:
    friend void forget();
    void* find();
    std::uintptr_t resource_;
    std::atomic<void*> place_{nullptr};
    Database* next_ = nullptr;
};

void want_goods(std::vector<Symbol>& symbols);
Goods goods();  // of the running game; not usable() when only the game can tell

} // namespace v3mac::db_access
