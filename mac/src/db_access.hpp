#pragma once
// NPdxTransactions::CTransactionResource<unique_ptr<Database>>: one optional pointer per transaction
// level.
#include "read.hpp"
#include "runtime.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace v3mac::db_access {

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

// The goods of the running game, for other features. Their collect() has to call want_goods().
void want_goods(std::vector<Symbol>& symbols);
Goods goods();  // not usable() when only the game can tell
const void* database(void* resource);  // the same for any database; null when only the game can tell

} // namespace v3mac::db_access
