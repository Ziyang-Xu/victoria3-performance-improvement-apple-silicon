#pragma once
#include "read.hpp"
#include "runtime.hpp"
#include <cstddef>
#include <cstdint>

namespace v3mac {

// CGameObjectDatabase<T>: the pointer behind each number (TPdxRef) and which generation it is.
class Objects {
    const std::uint8_t* entries_ = nullptr;
    std::uint32_t count_ = 0;

public:
    static constexpr std::uintptr_t kPops = 0x106c65778, kUnits = 0x106c62c00, kBuildings = 0x106c6d7b0, kJournalEntries = 0x106c64270,
                                    kStates = 0x106c85580;

    explicit Objects(std::uintptr_t database) {
        if (const void* all = *at<const void* const*>(database)) entries_ = read<const std::uint8_t*>(all, 0x20), count_ = read<std::uint32_t>(all, 0x2c);
    }
    // Only starts to load the entry.
    void fetch(std::uint32_t id) const { __builtin_prefetch(entries_ + (id & 0xffffff) * std::size_t{16}); }
    // Null if there is none; the game has a dummy for that case.
    const std::uint8_t* get(std::uint32_t id) const {
        const auto slot = id & 0xffffff;
        if (slot >= count_) return nullptr;
        const auto* entry = entries_ + slot * std::size_t{16};
        return read<std::uint32_t>(entry, 4) == (id & 0xff000000) ? read<const std::uint8_t*>(entry, 8) : nullptr;
    }
};

} // namespace v3mac
